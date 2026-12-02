// SPDX-License-Identifier: LGPL-3.0-or-later
/* Explicit TC956x state, coherent mapping and software interrupt diagnostic. */
#define TAG "tc956x-hw"
#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <kernel/core/cmdline.h>
#include <kernel/core/device-snapshot.h>
#include <kernel/pci/tc956x.h>
#include <kernel/mm/memory.h>
#include <kernel/mm/mmio.h>
#include <kernel/soc/dma.h>
#include <kernel/soc/iommu.h>
#include <kernel/tests/selftest.h>
#include <kernel/time/timer.h>
#include <kernel/task/task.h>
#include <platform.h>
#include "../../drivers/soc/iommu/iommu-core.h"

struct tc_hw_fixture {
	device_snapshot *snapshot;
	pci_function_owner *pci_owner;
	tc956x_function *function;
	pci_dev *pci, *cursor;

	device *owner, *dma_dev;
	iommu_attachment **attachments;
	size_t attachment_count;
	void *cpu;
	dma_addr_t dma;
	unsigned int checks, profiles, targets;
	int profile_error;
	bool allocated, free_called, unknown_mapping;
	uint8_t *msigen;
	unsigned int source_irq, interrupts;
	int interrupt_error;
	bool source_action, source_dirty, hard_irq;
};

static struct tc_hw_fixture tc_hw;
static mutex tc_hw_lock = mutex_initiator("tc956x-hw");
static char tc_hw_selectors[CMDLINE_VALUE_MAX];

REGISTER_CMDLINE(tc956x_hw_selection) {
	.key = "driver_selftest=", .type = cmd_cb_str,
	.target.ptr = tc_hw_selectors, .val_len = sizeof(tc_hw_selectors),
};

static int tc_hw_check(bool condition, const char *message)
{
	tc_hw.checks++;
	if (condition)
		return 0;
	log_error("%s", message);
	return EIO;
}

static bool tc_hw_explicit(void)
{
	const char *token, *end;
	static const char name[] = "tc956x-hw";
	static const char *const wildcards[] = {"all", "yes", "1", "true"};
	bool selected = false;

	for (token = tc_hw_selectors; *token; token = end) {
		while (*token == ',')
			token++;
		if (!*token)
			break;
		end = strchr(token, ',');
		if (!end)
			end = token + strlen(token);
		for (unsigned int i = 0; i < ARRAY_SIZE(wildcards); i++)
			if ((size_t)(end - token) == strlen(wildcards[i]) &&
			    !memcmp(token, wildcards[i], strlen(wildcards[i])))
				return false;
		if ((size_t)(end - token) == sizeof(name) - 1 &&
		    !memcmp(token, name, sizeof(name) - 1))
			selected = true;
	}
	return selected;
}

static bool tc_hw_unmapped(void)
{
	if (!tc_hw.allocated)
		return !tc_hw.unknown_mapping;
	if (dma_device_has_mappings(tc_hw.dma_dev))
		return false;
	return iommu_device_is_attached(tc_hw.dma_dev) &&
		!iommu_device_dma_direct(tc_hw.dma_dev) &&
		!dma_is_coherent_allocation(tc_hw.dma_dev, tc_hw.dma, PAGE_SIZE) &&
		iommu_iova_to_phys_device(tc_hw.dma_dev, tc_hw.dma) == UINT64_MAX &&
		iommu_iova_to_phys_device(tc_hw.dma_dev, tc_hw.dma + PAGE_SIZE - 1) == UINT64_MAX;
}

static bool tc_hw_source_irq(unsigned int irq, void *context)
{
	struct tc_hw_fixture *test = context;
	unsigned int polls = 256;

	if (irq != test->source_irq)
		return false;
	mmio_write32(test->msigen + 0x54, 1);
	while (polls && (mmio_read32(test->msigen + 0x14) & BIT(TC956X_IRQ_MSIREQ)))
		polls--;
	if ((mmio_read32(test->msigen + 0x54) & 1) || !polls) {
		__atomic_store_n(&test->interrupt_error, EIO, __ATOMIC_RELEASE);
		irq_disable(irq);
	}
	__atomic_store_n(&test->hard_irq, !irq_enabled(), __ATOMIC_RELEASE);
	__atomic_add_fetch(&test->interrupts, 1, __ATOMIC_RELEASE);
	return true;
}

static int tc_hw_source_idle(void)
{
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when !(mmio_read32(tc_hw.msigen + 0x68) & 1) && !(mmio_read32(tc_hw.msigen + 0x08) & 1)",__FILE__,__LINE__);
		do {
			if (!(mmio_read32(tc_hw.msigen + 0x68) & 1) &&
			    !(mmio_read32(tc_hw.msigen + 0x08) & 1))
				return 0;
			task_msleep(1);
		} while (((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
}

static int tc_hw_source_cleanup(void)
{
	int r;

	if (!tc_hw.source_dirty)
		return 0;
	if (mmio_read32(tc_hw.msigen + 0x68) & 1)
		return ETIMEDOUT;
	mmio_write32(tc_hw.msigen + 0x54, 1);
	if (mmio_read32(tc_hw.msigen + 0x54) & 1)
		return EIO;
	irq_disable(tc_hw.source_irq);
	if (mmio_read32(tc_hw.msigen) & BIT(TC956X_IRQ_MSIREQ))
		return EIO;
	if (tc_hw.source_action) {
		r = irq_unregister_handler(tc_hw.source_irq, tc_hw_source_irq, &tc_hw);
		if (r)
			return r;
		tc_hw.source_action = false;
	}
	mmio_write32(tc_hw.msigen + 0x0c, 1);
	r = tc_hw_source_idle();
	if (!r)
		tc_hw.source_dirty = false;
	return r;
}

static int tc_hw_cleanup(void)
{
	int r;

	if (!tc_hw.function)
		return 0;
	r = tc_hw_source_cleanup();
	if (r)
		return r;
	if (tc_hw.unknown_mapping) {
		r = dma_cleanup_failed_coherent(tc_hw.dma_dev);
		if (r)
			return r;
		if (dma_device_has_mappings(tc_hw.dma_dev))
			return EIO;
		tc_hw.unknown_mapping = false;
	}
	if (tc_hw.allocated && !tc_hw.free_called) {
		if (!dma_is_coherent_allocation(tc_hw.dma_dev, tc_hw.dma, PAGE_SIZE))
			return EIO;
		r = dma_free_coherent_checked(tc_hw.dma_dev, PAGE_SIZE, tc_hw.cpu, tc_hw.dma);
		if (r) {
			log_error("%s: checked free %d; retain CPU %p DMA %#llx and leases",
				  tc_hw.pci->name, r, tc_hw.cpu, (unsigned long long)tc_hw.dma);
			return r;
		}
		tc_hw.free_called = true;
	}
	if (!tc_hw_unmapped()) {
		log_error("%s: retain CPU identity %p DMA %#llx and typed/snapshot leases",
			  tc_hw.pci->name, tc_hw.cpu, (unsigned long long)tc_hw.dma);
		return EIO;
	}
	iommu_attachment_snapshot_put(tc_hw.attachments, tc_hw.attachment_count);
	tc_hw.attachments = NULL;
	tc_hw.attachment_count = 0;
	tc956x_function_put(tc_hw.function);
	pci_function_put(tc_hw.pci_owner);
	tc_hw.function = NULL;
	tc_hw.pci_owner = NULL;
	tc_hw.owner = NULL;
	tc_hw.dma_dev = NULL;
	tc_hw.cpu = NULL;
	tc_hw.dma = UINT64_MAX;
	tc_hw.allocated = false;
	tc_hw.free_called = false;
	return 0;
}

static int tc_hw_iommu(void)
{
	const driver *arm = driver_find_by_id("arm-smmu");
	int r;

	r = iommu_attachment_snapshot_get(tc_hw.dma_dev, &tc_hw.attachments,
					   &tc_hw.attachment_count);
	if (r)
		return r;
	r = tc_hw_check(arm && tc_hw.attachment_count,
			"physical TC0 retains a nonempty native ARM SMMU attachment snapshot");
	if (r)
		return r;
	for (size_t i = 0; i < tc_hw.attachment_count; i++) {
		iommu_attachment *attachment = tc_hw.attachments[i];
		iommu_provider *provider = attachment->provider;
		iommu_domain *domain = attachment->domain;
		device *dev = provider ? provider->dev : NULL;
		of_match *match = NULL;
		const driver *matched = dev ?
			driver_find_by_node(fdt_address, dev->of.node, &match) : NULL;

		r = tc_hw_check(attachment->consumer == tc_hw.dma_dev &&
				!attachment->detaching && !attachment->rollback_failed &&
				provider && provider->registered && dev &&
				dev->status == DEVICE_STARTED && dev->driver == arm &&
				of_node_get_fdt(&dev->of) == fdt_address &&
				of_is_enabled(&dev->of) &&
				matched == arm && match && match->compatible &&
				(!strcmp(match->compatible, "arm,mmu-500") ||
				 (!strncmp(match->compatible, "qcom,", 5) &&
				  strstr(match->compatible, "smmu"))) &&
				domain && domain->provider == provider && !domain->dma_direct &&
				domain->aperture_start <= domain->aperture_end &&
				attachment->spec_count && attachment->specs,
				"attachment owns the physical ARM/QCOM provider and domain");
		if (r)
			return r;
		for (unsigned int spec = 0; spec < attachment->spec_count; spec++) {
			iommu_fwspec *entry = &attachment->specs[spec];

			r = tc_hw_check(entry->args_count &&
					entry->args_count <= OF_MAX_PHANDLE_ARGS,
					"physical attachment has a nonempty native stream spec");
			if (r)
				return r;
			log_debug("%s: IOMMU %s %s spec %u SID %#x mask %#x domain %p",
				 tc_hw.pci->name, dev->id, match->compatible, spec, entry->args[0],
				 entry->args_count > 1 ? entry->args[1] : 0, domain);
		}
		log_debug("%s: domain aperture %#llx-%#llx specs %u",
			 tc_hw.pci->name, (unsigned long long)domain->aperture_start,
			 (unsigned long long)domain->aperture_end, attachment->spec_count);
	}
	return 0;
}

static int tc_hw_tamap(void)
{
	struct pci_resource *bar = &tc_hw.pci->resource[0];
	uint8_t *base = bar->virt;
	uint32_t values[5];
	int r;

	r = tc_hw_check(bar->assigned && (bar->flags & PCI_RESOURCE_MEM) &&
			!(bar->flags & PCI_RESOURCE_IO) && base && !((uintptr_t)base & 3) &&
			bar->size >= TC956X_BRIDGE_MIN_SIZE,
			"TAMAP readback uses the bounded actual PCI BAR0 mapping");
	if (r)
		return r;
	for (unsigned int entry = 0; entry < 4; entry++) {
		for (unsigned int word = 0; word < ARRAY_SIZE(values); word++)
			values[word] = mmio_read32(base + 0x800 + entry * 0x20 + word * 4);
		r = tc_hw_check(values[0] == (entry ? 0 : (35U << 1) | 1U) &&
				values[1] == (entry ? 0 : TC956X_SLV00_SRC_ADDR >> 32) &&
				!values[2] && !values[3] && !values[4],
				"physical TAMAP matches common translation and unused entries");
		if (r)
			return r;
		log_debug("%s: TAMAP%u src %08x:%08x target %08x:%08x param %#x",
			 tc_hw.pci->name, entry, values[1], values[0],
			 values[3], values[2], values[4]);
	}
	return 0;
}

static int tc_hw_state(const struct tc956x_resources *resources)
{
	pci_dev *pci = tc_hw.pci;
	irq_data *irq;
	uint32_t ncid, clock0, reset0, clock1, reset1, mask = 0, pending = 0;
	uint16_t command, control;
	uint16_t message;
	uint32_t address_low, address_high = 0;
	unsigned int pvm;
	bool sources_ready;
	int cap, r;

	r = tc_hw_check(resources && resources->mac_id == 0 &&
			resources->sfr && resources->sfr->registered &&
			resources->dma_dev && resources->dma_dev != tc_hw.owner &&
			resources->dma_dev == pci_dma_device(pci) &&
			resources->dma_dev == pci_function_dma_device(tc_hw.pci_owner) &&
			resources->dma_dev->dma_requester_valid &&
			resources->dma_dev->dma_requester_id ==
				(((uint32_t)pci->bus->number << 8) | pci->devfn),
			"READY TC0 retains its distinct original PCI DMA requester");
	if (r)
		return r;
	sources_ready = resources->msigen_domain && resources->msigen_domain->registered &&
		!resources->msigen_domain->closing &&
		(resources->msigen_domain->flags & IRQ_DOMAIN_CASCADE) &&
		resources->msigen_domain->parent_irq == resources->msigen_irq &&
		resources->msigen_domain->map_count == TC956X_IRQ_SOURCES;
	for (unsigned int source = 0; sources_ready && source < TC956X_IRQ_COUNT; source++) {
		if (!(TC956X_IRQ_VALID_MASK & BIT(source))) {
			sources_ready = irq_find_mapping(resources->msigen_domain, source) == IRQ_SPURIOUS;
			continue;
		}
		irq_data *data = irq_get_data(irq_find_mapping(resources->msigen_domain, source));

		sources_ready = data && data->domain == resources->msigen_domain &&
			data->hwirq == source && !data->parent_data;
	}
	r = tc_hw_check(sources_ready, "physical source domain retains all23 valid source mappings");
	if (r)
		return r;
	tc_hw.dma_dev = resources->dma_dev;
	r = tc_hw_check(iommu_device_is_attached(tc_hw.dma_dev) &&
			!iommu_device_dma_direct(tc_hw.dma_dev) &&
			tc_hw.dma_dev->dma_mask == TC956X_DMA_MASK &&
			tc_hw.dma_dev->coherent_dma_mask == TC956X_DMA_MASK &&
			!dma_device_has_mappings(tc_hw.dma_dev),
			"physical TC0 has a translated domain, 36-bit masks and zero DMA baseline");
	if (r)
		return r;
	r = tc_hw_iommu();
	if (r)
		return r;
	r = pci_read_config_word(pci, PCI_COMMAND, &command);
	cap = pci_find_capability(pci, PCI_CAP_ID_MSI);
	if (r || cap <= 0)
		return r ? r : EIO;
	r = pci_read_config_word(pci, (unsigned int)cap + 2, &control);
	if (r)
		return r;
	r = pci_read_config_dword(pci, (unsigned int)cap + 4, &address_low);
	if (!r && (control & BIT(7)))
		r = pci_read_config_dword(pci, (unsigned int)cap + 8, &address_high);
	if (!r)
		r = pci_read_config_word(pci, (unsigned int)cap + (control & BIT(7) ? 12 : 8),
					 &message);
	if (r)
		return r;
	irq = irq_get_data(resources->msigen_irq);
	r = tc_hw_check((command & (PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER)) ==
			(PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER) &&
			pci->msi_checked && !pci->msi_pending && pci->irq_mode == PCI_IRQ_MSI &&
			pci->msi_cap == (unsigned int)cap && pci->msi_vectors == 1 &&
			resources->msigen_nvec == 1 && resources->msigen_irq == pci->msi_irq &&
			pci_irq_vector(pci, 0) == (int)resources->msigen_irq &&
			(control & 1) && !(control & (7U << 4)) && !(message & 31) && irq && irq->domain &&
			(irq->domain->flags & IRQ_DOMAIN_MSI),
			"physical command, enabled single MSI and native IRQ lease agree");
	if (r)
		return r;
	pvm = (unsigned int)cap + (control & BIT(7) ? 16 : 12);
	if (control & BIT(8)) {
		r = pci_read_config_dword(pci, pvm, &mask);
		if (!r)
			r = pci_read_config_dword(pci, pvm + 4, &pending);
		if (r)
			return r;
		r = tc_hw_check(!(mask & 1), "physical MSI PVM vector zero is unmasked");
		if (r)
			return r;
	}
	r = regmap_read(resources->sfr, 0, &ncid);
	if (!r)
		r = regmap_read(resources->sfr, 0x1004, &clock0);
	if (!r)
		r = regmap_read(resources->sfr, 0x1008, &reset0);
	if (!r)
		r = regmap_read(resources->sfr, 0x100c, &clock1);
	if (!r)
		r = regmap_read(resources->sfr, 0x1010, &reset1);
	if (r)
		return r;
	r = tc_hw_check((ncid & 0xff) == resources->rev_id &&
			(clock0 & BIT(18)) && !(reset0 & BIT(18)),
			"physical NCID and MSIGEN clock/reset match the READY common owner");
	if (r)
		return r;
	log_debug("%s: RID %#x cmd %#x MSI %#x ctl %#x PVM %#x pending %#x IRQ %u",
		 pci->name, tc_hw.dma_dev->dma_requester_id, command, cap, control,
		 mask, pending, resources->msigen_irq);
	log_debug("%s: NCID %#x CLK0 %#x RST0 %#x CLK1 %#x RST1 %#x",
		 pci->name, ncid, clock0, reset0, clock1, reset1);
	log_debug("%s: MSI address %08x:%08x data %#x", pci->name,
		 address_high, address_low, message);
	return tc_hw_tamap();
}

static int tc_hw_dma(void)
{
	const unsigned int offsets[] = {0, PAGE_SIZE / 2, PAGE_SIZE - 1};
	uintn_t physical;
	uint8_t *bytes;
	int r;

	tc_hw.dma = UINT64_MAX;
	tc_hw.cpu = dma_alloc_coherent(tc_hw.dma_dev, PAGE_SIZE, &tc_hw.dma);
	if (!tc_hw.cpu) {
		tc_hw.unknown_mapping = dma_device_has_mappings(tc_hw.dma_dev);
		if (tc_hw.unknown_mapping)
			log_error("allocation failed with native ownership; retain leases");
		return tc_hw.unknown_mapping ? EIO : ENOMEM;
	}
	tc_hw.allocated = true;
	physical = mm_virt_to_phys((uintn_t)tc_hw.cpu);
	r = tc_hw_check(tc_hw.dma != UINT64_MAX && physical != UINTN_MAX &&
			tc_hw.dma <= TC956X_DMA_MASK - (PAGE_SIZE - 1) &&
			tc_hw.dma == physical && dma_device_has_mappings(tc_hw.dma_dev) &&
			dma_is_coherent_allocation(tc_hw.dma_dev, tc_hw.dma, PAGE_SIZE),
			"positive PAGE_SIZE coherent allocation has real 36-bit DMA ownership");
	if (r)
		return r;
	for (unsigned int i = 0; i < ARRAY_SIZE(offsets); i++) {
		r = tc_hw_check(iommu_iova_to_phys_device(tc_hw.dma_dev, tc_hw.dma + offsets[i]) ==
				(uint64_t)physical + offsets[i],
				"native IOMMU translation matches the coherent physical page");
		if (r)
			return r;
	}
	bytes = tc_hw.cpu;
	for (size_t i = 0; i < PAGE_SIZE; i++)
		bytes[i] = (uint8_t)(i ^ (i >> 8) ^ 0xa5);
	mem_barrier();
	for (size_t i = 0; i < PAGE_SIZE; i++)
		if (bytes[i] != (uint8_t)(i ^ (i >> 8) ^ 0xa5))
			return tc_hw_check(false, "coherent CPU page pattern mismatch");
	r = tc_hw_check(true, "complete coherent CPU page pattern matches");
	log_debug("%s: coherent CPU %p DMA %#llx physical %#llx bytes %u",
		 tc_hw.pci->name, tc_hw.cpu, (unsigned long long)tc_hw.dma,
		 (unsigned long long)physical, (unsigned int)PAGE_SIZE);
	return r;
}

static int tc_hw_interrupts(const struct tc956x_resources *resources)
{
	void *window;
	int r;

	r = tc956x_sfr_window(tc_hw.function, resources->msigen_offset, 0x6c, &window);
	if (r)
		return r;
	tc_hw.msigen = window;
	tc_hw.interrupts = 0;
	tc_hw.interrupt_error = 0;
	tc_hw.hard_irq = false;
	r = tc_hw_check(!tc956x_irq_status(tc_hw.function) && irq_enabled() &&
			!mmio_read32(tc_hw.msigen) && !(mmio_read32(tc_hw.msigen + 0x54) & 1),
			"physical software IRQ starts with all outputs quiet and no pending request");
	if (r)
		return r;
	r = tc_hw_source_idle();
	if (r)
		return r;
	tc_hw.source_irq = irq_find_mapping(resources->msigen_domain, TC956X_IRQ_MSIREQ);
	r = irq_register(tc_hw.source_irq, tc_hw_source_irq, &tc_hw, "tc956x-software-test");
	if (r)
		return r;
	tc_hw.source_action = tc_hw.source_dirty = true;
	irq_enable(tc_hw.source_irq);
	r = tc_hw_check(!tc956x_irq_status(tc_hw.function) &&
			mmio_read32(tc_hw.msigen) == BIT(TC956X_IRQ_MSIREQ),
			"only real software source24 is enabled");
	if (r)
		return r;
	for (unsigned int expected = 1; expected <= 3; expected++) {

		mmio_write32(tc_hw.msigen + 0x54, 1);
		if (mmio_read32(tc_hw.msigen + 0x54) & 1)
			return EIO;
		mmio_write32(tc_hw.msigen + 0x50, 1);
		while (__atomic_load_n(&tc_hw.interrupts, __ATOMIC_ACQUIRE) < expected &&
		       !tc956x_irq_status(tc_hw.function))
			task_msleep(1);
		r = tc_hw_check(__atomic_load_n(&tc_hw.interrupts, __ATOMIC_ACQUIRE) == expected &&
				__atomic_load_n(&tc_hw.hard_irq, __ATOMIC_ACQUIRE) &&
				!__atomic_load_n(&tc_hw.interrupt_error, __ATOMIC_ACQUIRE) &&
				!tc956x_irq_status(tc_hw.function),
				"real PCI MSI reaches source24 in hard IRQ context exactly once");
		if (r)
			return r;
		r = tc_hw_source_idle();
		if (r)
			return r;
	}
	r = tc_hw_source_cleanup();
	if (r)
		return r;
	r = tc_hw_check(!mmio_read32(tc_hw.msigen) &&
			!(mmio_read32(tc_hw.msigen + 0x54) & 1),
			"software source action retires and restores the quiet physical baseline");
	log_debug("%s: physical software source24: %u interrupts, hard IRQ %u, status %d",
		 tc_hw.pci->name, tc_hw.interrupts, __atomic_load_n(&tc_hw.hard_irq, __ATOMIC_ACQUIRE), r);
	return r;
}

static int tc_hw_run(void)
{
	const struct tc956x_resources *resources;
	unsigned int profiles, checks;
	int r, cleanup;

	if (!tc_hw_explicit())
		return ENODEV;
	r = mutex_trylock(&tc_hw_lock);
	if (r)
		return r;
	if (tc_hw.function) {
		r = tc_hw_cleanup();
		if (r)
			goto out;
		if (tc_hw.profile_error) {
			r = tc_hw.profile_error;
			goto done;
		}
		tc_hw.profiles++;
	}
	if (!tc_hw.snapshot) {
		tc_hw.snapshot = device_snapshot_take();
		if (!tc_hw.snapshot) {
			r = errno ? errno : ENOMEM;
			goto out;
		}
	}
	while ((tc_hw.cursor = pci_get_device(0x1179, 0x0220, tc_hw.cursor))) {
		pci_dev *pci = tc_hw.cursor;

		if (PCI_FUNC(pci->devfn) || pci->function_of_state != PCI_FUNCTION_OF_AVAILABLE ||
		    pci->function_of_fdt != fdt_address || !fdt_address)
			continue;
		tc_hw.targets++;
		tc_hw.pci = pci;
		tc_hw.owner = device_find_by_node(fdt_address, pci->function_of_node);
		if (!tc_hw.owner) {
			r = EPROBE_DEFER;
			goto done;
		}
		r = pci_function_get_ready(tc_hw.owner, &tc956x_function_driver,
					   PCI_FUNCTION_OWNER, &tc_hw.pci_owner);
		if (r)
			goto done;
		r = tc956x_function_get_ready(tc_hw.owner, &tc_hw.function);
		if (r) {
			pci_function_put(tc_hw.pci_owner);
			tc_hw.pci_owner = NULL;
			goto done;
		}
		resources = tc956x_function_resources(tc_hw.function);
		r = tc_hw_check(pci_function_pci_device(tc_hw.pci_owner) == pci,
				"physical owner lookup resolves the original native PCI function");
		if (!r)
			r = tc_hw_state(resources);
		if (!r)
			r = tc_hw_dma();
		if (!r)
			r = tc_hw_interrupts(resources);
		tc_hw.profile_error = r;
		cleanup = tc_hw_cleanup();
		if (cleanup) {
			r = cleanup;
			goto out;
		}
		if (r)
			goto done;
		tc_hw.profiles++;
	}
	r = tc_hw.targets && tc_hw.profiles ? 0 : ENODEV;
	if (!tc_hw.targets)
		log_debug("no physical available TC0 profile (ENOENT)");
done:
	if (tc_hw.targets && r == ENODEV)
		r = EIO;
	profiles = tc_hw.profiles;
	checks = tc_hw.checks;
	device_snapshot_release(tc_hw.snapshot);
	memzero(&tc_hw, sizeof(tc_hw));
	log_debug("physical TC0 diagnostic: %u profiles, %u checks, status %d",
		 profiles, checks, r);
out:
	mutex_unlock(&tc_hw_lock);
	return r;
}

REGISTER_DRIVER_SELFTEST(tc956x_hw, "tc956x-hw", "Physical TC956x common and DMA mappings",
			 tc_hw_run, SELFTEST_ALLOW_ENODEV);
