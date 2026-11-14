// SPDX-License-Identifier: LGPL-3.0-or-later
/* Exercise the real TC956x owner and GPIO child through native frameworks. */
#define TAG "tc956x-stack-test"
#include <stdlib.h>
#include <kernel/core/of.h>
#include <string.h>
#include <stdio.h>
#include <kernel/core/device-snapshot.h>
#include <kernel/connections/gpio-regmap.h>
#include <kernel/fs/filesystem.h>
#include <kernel/mm/memory.h>
#include <kernel/mm/vma.h>
#include <kernel/task/fd.h>
#include <kernel/task/task.h>
#include <kernel/tests/selftest.h>
#include "tc956x-stack-selftest.h"
#include "../../drivers/pci/pci-internal.h"
#include "../../drivers/connections/gpio/gpio-internal.h"
#include "../../drivers/connections/gpio/gpio-cdev.h"
#include "../../drivers/net/ethernet/stmmac/tc956x/tc956x.h"

/* Firmware trees, BARs and generic/PCI tombstones have persistent backing. */
static struct tc_stack_test *tc_stack_tests;
static unsigned int tc_stack_serial;
static bool tc_stack_running;

static const char *const tc_stack_modes[] = {
	"alias", "child", "downstream", "fn0-disabled", "fn1-disabled",
	"both-disabled", "gpio-disabled", "bad-gpio", "short-bar0", "short-bar4",
	"msi-alloc-fail", "msi-retained-fail", "msi-program-fail", "msi-readback-fail",
	"msi-disable-fail", "msi-free-fail", "msi-action", "dma-detach-fail",
	"gpio-lifetime", "owner-reference", "fn1-reference", "provider-late",
	"pvm32", "pvm64", "pvm-mask-fail", "shared-devid",
	"generic-probe-fail", "generic-quiesce",
	"multi-instance",
	"msigen-dispatch", "msigen-retain", "msigen-subdomain", "msigen-anonymous",
	"msigen-wait", "msigen-mask-fail",
};

bool tc_stack_check(struct tc_stack_test *test, bool passed, const char *message)
{
	test->checks++;
	if (!passed) {
		test->failures++;
		log_error("TC956x stack %s: %s", tc_stack_modes[test->mode], message);
	}
	return passed;
}

static int tc_stack_resources(struct tc_stack_test *test, unsigned int index,
			       struct tc956x_resources *copy)
{
	device_snapshot *snapshot = device_snapshot_take();
	tc956x_function *function = NULL;
	const struct tc956x_resources *resources;
	void *window = NULL;
	uint32_t before;
	uint16_t msi;
	int r = EIO;

	if (!snapshot)
		return ENOMEM;
	tc_require(test, !tc956x_function_get_ready(test->owner[index], &function),
		   "real TC956x ready lookup takes the typed owner lease");
	resources = tc956x_function_resources(function);
	tc_require(test, resources && resources->dma_dev == pci_dma_device(test->pci[index]) &&
		   resources->dma_dev->dma_requester_id == 0x500 + index &&
		   resources->dma_dev->of.node == test->host_node &&
		   of_node_get_fdt(&resources->dma_dev->of) == test->tree &&
		   iommu_device_is_attached(resources->dma_dev) &&
		   !iommu_device_dma_direct(resources->dma_dev) && test->attached[index] == 1,
		   "common resources retain the original PCI DMA context and translated stream");
	tc_require(test, resources->sfr == regmap_lookup_by_device(test->owner[index]) &&
		   resources->sfr->mmio == test->pci[index]->resource[4].virt &&
		   resources->sfr_size == test->bar_size[index][1] && resources->mac_id == index &&
		   resources->rev_id == 7 && resources->msigen_offset == 0xf000 + index * 0x100 &&
		   resources->emac_offset == (index ? 0x48000U : 0x40000U) &&
		   resources->emac_ctl_offset == (index ? 0x1074U : 0x1070U),
		   "resource view describes each real BAR4 map and future MAC window");
	tc_require(test, test->pci[index]->irq_mode == PCI_IRQ_MSI &&
		   test->pci[index]->msi_checked && !test->pci[index]->msi_pending &&
		   resources->msigen_nvec == 1 &&
		   resources->msigen_irq == test->msi_irq[index] &&
		   pci_irq_vector(test->pci[index], 0) == (int)resources->msigen_irq &&
		   irq_get_data(resources->msigen_irq) &&
		   irq_get_data(resources->msigen_irq)->domain == test->msi_domain,
		   "single MSI fallback owns an actual native IRQ-domain mapping");
	tc_require(test, resources->msigen_domain && resources->msigen_domain->registered &&
		   !resources->msigen_domain->closing &&
		   resources->msigen_domain->map_count == TC956X_IRQ_SOURCES &&
		   resources->msigen_domain->parent_irq == resources->msigen_irq &&
		   resources->msigen_domain->parent == test->msi_domain,
		   "explicit source domain retains the checked parent MSI mapping");
	memcpy(&msi, test->config[index].bytes + TC_STACK_MSI_CAP + 2, sizeof(msi));
	if (msi & 0x100) {
		uint32_t mask, pending;
		unsigned int offset = TC_STACK_MSI_CAP + (msi & 0x80 ? 16 : 12);

		memcpy(&mask, test->config[index].bytes + offset, sizeof(mask));
		memcpy(&pending, test->config[index].bytes + offset + 4, sizeof(pending));
		tc_require(test, mask == 0xa5a50000 && pending == 0xdeadbeef &&
			   !test->config[index].pending_writes,
			   "32/64-bit PVM enables vector zero without writing pending bits");
	}
	tc_require(test, !tc956x_sfr_window(function, resources->sfr_size - 4, 4, &window) &&
		   window == resources->sfr->mmio + resources->sfr_size - 4,
		   "last complete BAR register is a bounded future resource window");
	tc_require(test, tc956x_sfr_window(function, resources->sfr_size - 3, 4, &window) &&
		   !window && tc956x_sfr_window(function, 0, 0, &window),
		   "future resource windows reject overflow and empty access");
	before = tc_stack_read(test, 0, 1, 0x100c);
	tc_require(test, !tc956x_reset_clock_set(function, false, false, true, MAC_CLOCK_TX) &&
		   tc_stack_read(test, 0, 1, 0x100c) == (before | BIT(MAC_CLOCK_TX)) &&
		   !tc956x_reset_clock_set(function, false, false, !!(before & BIT(MAC_CLOCK_TX)),
					MAC_CLOCK_TX) &&
		   tc_stack_read(test, 0, 1, 0x100c) == before,
		   "both functions use the original shared reset and clock regmap");
	tc_require(test, tc956x_reset_clock_set(function, false, false, true, 32) == EINVAL &&
		   tc_stack_read(test, 0, 1, 0x100c) == before,
		   "invalid clock bit cannot alter a shared register");
	*copy = *resources;
	r = 0;
out:
	tc956x_function_put(function);
	device_snapshot_release(snapshot);
	return r;
}

static int tc_stack_gpio_lookup(struct tc_stack_test *test, gpio_chip **out, gpio_desc **pin)
{
	device_snapshot *snapshot = device_snapshot_take();
	pci_function_child *child = NULL, *duplicate = NULL;
	struct tc956x_gpio_data *data;
	struct tc956x_child_lease denied = { 0 };
	int r = EIO;

	*out = NULL;
	*pin = NULL;
	if (!snapshot)
		return ENOMEM;
	tc_require(test, !pci_function_child_get_ready(test->owner[0], &tc956x_function_driver,
						     &tc956x_gpio_driver,
						     PCI_FUNCTION_GPIO, &child),
		   "GPIO lookup resolves the real typed function child");
	test->child_dev = pci_function_child_device(child);
	data = test->child_dev->data;
	tc_require(test, test->child_dev->parent == test->owner[0] &&
		   test->child_dev->status == DEVICE_STARTED &&
		   !of_node_get_fdt(&test->child_dev->of) && data && data->gpio &&
		   data->map == regmap_lookup_by_device(test->owner[0]) &&
		   data->tree == test->tree && data->node == test->gpio_node,
		   "GPIO uses exact runtime map data and no duplicate generic OF identity");
	tc_require(
		test,
		data->lease.function && data->lease.child == child &&
			tc956x_function_resources(data->lease.function)->sfr ==
				data->map &&
			tc956x_function_resources(data->lease.function)
					->dma_dev ==
				pci_dma_device(test->pci[0]),
		"internal child lease exposes common resources without external owner pins");
	tc_require(test,
		   tc956x_child_acquire(test->child_dev, &tc956x_gpio_driver,
					&denied) == EBUSY &&
			   !denied.function && !denied.child,
		   "external code cannot acquire a callback-only child lease");
	*out = gpio_regmap_get_chip(data->gpio);
	tc_require(test, *out && (*out)->ngpio == 37 && (*out)->dev == test->child_dev &&
		   (*out)->of_node_valid && (*out)->of_fdt == test->tree &&
		   (*out)->of_node == test->gpio_node &&
		   device_find_by_node(test->tree, test->function_node[0]) == test->owner[0],
		   "GPIO provider alias preserves one canonical PCI function identity");
	if (test->owner[1])
		tc_require(test, pci_function_child_get_ready(test->owner[1],
							&tc956x_function_driver,
							&tc956x_gpio_driver, PCI_FUNCTION_GPIO,
							&duplicate) && !duplicate,
			   "secondary function cannot expose a duplicate GPIO provider");
	*pin = gpio_to_desc(*out, 4, 0);
	tc_require(test, *pin, "native descriptor pins the GPIO helper before snapshot release");
	r = 0;
out:
	if (r) {
		gpiod_put(*pin);
		*pin = NULL;
		*out = NULL;
	}
	pci_function_child_put(duplicate);
	pci_function_child_put(child);
	device_snapshot_release(snapshot);
	return r;
}

static int tc_stack_gpio_operations(struct tc_stack_test *test, gpio_chip *chip)
{
	const unsigned int reserved[] = {2, 3, 20, 21};
	const unsigned int fixed[] = {22, 23, 24, 27, 28, 31, 34};
	gpio_desc *desc = NULL;
	uint32_t output0, output1, direction0, direction1;
	int r = EIO;

	desc = gpiod_get(&test->consumer, "reset", 0);
	tc_require(test, desc && gpiod_get_chip(desc) == chip &&
		   !gpiod_direction_output(desc, true) &&
		   (tc_stack_read(test, 0, 1, 0x1210) & 1) &&
		   !(tc_stack_read(test, 0, 1, 0x1208) & 1),
		   "actual OF consumer drives GPIO0 through the common BAR4 map");
	tc_stack_write(test, 0, 1, 0x1200, 1);
	tc_require(test, gpiod_get_value(desc) == 1 && !gpiod_direction_input(desc) &&
		   gpiod_get_direction(desc) == GPIO_DIRECTION_INPUT &&
		   (tc_stack_read(test, 0, 1, 0x1208) & 1),
		   "input samples and direction use the independent GPIO input register");
	gpiod_put(desc);
	desc = gpio_to_desc(chip, 36, 0);
	tc_require(test, desc && !gpiod_direction_output(desc, true) &&
		   (tc_stack_read(test, 0, 1, 0x1214) & BIT(4)) &&
		   !(tc_stack_read(test, 0, 1, 0x120c) & BIT(4)),
		   "second bank uses 32 GPIOs per register and four-byte stride");
	tc_stack_write(test, 0, 1, 0x1204, BIT(4));
	tc_require(test, gpiod_get_value(desc) == 1 && !gpiod_set_value(desc, false) &&
		   !(tc_stack_read(test, 0, 1, 0x1214) & BIT(4)),
		   "second bank samples input and clears the correct output bit");
	gpiod_put(desc);
	desc = NULL;
	output0 = tc_stack_read(test, 0, 1, 0x1210);
	output1 = tc_stack_read(test, 0, 1, 0x1214);
	direction0 = tc_stack_read(test, 0, 1, 0x1208);
	direction1 = tc_stack_read(test, 0, 1, 0x120c);
	for (unsigned int i = 0; i < ARRAY_SIZE(reserved); i++) {
		desc = gpio_to_desc(chip, reserved[i], 0);
		tc_require(test, desc && gpiod_request(desc, "tc956x-reserved") == EINVAL &&
			   gpiod_get_value(desc) == EINVAL &&
			   gpiod_get_direction(desc) == EINVAL &&
			   gpiod_direction_input(desc) == EINVAL &&
			   gpiod_direction_output(desc, true) == EINVAL &&
			   gpiod_set_value(desc, true) == EINVAL,
			   "reserved lines reject request and unrequested descriptor operations");
		gpiod_put(desc);
		desc = NULL;
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(fixed); i++) {
		desc = gpio_to_desc(chip, fixed[i], 0);
		tc_require(test, desc && !gpiod_request(desc, "tc956x-input") &&
			   !gpiod_direction_input(desc) &&
			   gpiod_get_direction(desc) == GPIO_DIRECTION_INPUT &&
			   gpiod_direction_output(desc, true) == EINVAL &&
			   gpiod_set_value(desc, true) == EINVAL,
			   "all fixed inputs reject output without register writes");
		gpiod_put(desc);
		desc = NULL;
	}
	tc_require(test, tc_stack_read(test, 0, 1, 0x1210) == output0 &&
		   tc_stack_read(test, 0, 1, 0x1214) == output1 &&
		   tc_stack_read(test, 0, 1, 0x1208) == direction0 &&
		   tc_stack_read(test, 0, 1, 0x120c) == direction1,
		   "reserved and fixed direction policy preserves both complete register banks");
	tc_require(test, !gpio_to_desc(chip, 37, 0) && errno == EINVAL,
		   "GPIO count excludes the first out-of-range line");
	r = 0;
out:
	gpiod_put(desc);
	return r;
}

static int tc_stack_open_chip(gpio_chip *chip, file **out)
{
	struct gpio_core_data *core = gpio_chip_core(chip);
	struct gpio_cdev *cdev = core ? core->cdev : NULL;
	char path[48];

	if (!cdev)
		return ENODEV;
	snprintf(path, sizeof(path), "/dev/gpiochip%d", cdev->index);
	return file_open(NULL, out, path, FILE_READ | FILE_WRITE);
}

static void tc_stack_close_files(void)
{
	/* This worker alone owns the table, including ioctl copyout failures. */
	for (int fd = 0; fd < FD_MAX; fd++) {
		file *pending = fd_get(fd);

		if (!pending)
			continue;
		fd_close(fd);
		file_unref(pending);
	}
}

static int tc_stack_lifetime(struct tc_stack_test *test, gpio_chip *chip)
{
	struct gpiohandle_request line = {
		.lines = 1, .lineoffsets = {1}, .flags = GPIOHANDLE_REQUEST_OUTPUT, .fd = -1,
	};
	struct tc956x_gpio_data *data;
	gpio_regmap *original;
	regmap *map;
	device_snapshot *snapshot = NULL;
	pci_function_child *reference = NULL;
	gpio_desc *desc = NULL, *denied;
	mm_struct *mm = NULL;
	const uintn_t address = 0x10000000;
	file *node = NULL, *new_node = NULL;
	intn_t result = -1;
	int r = EIO;

	desc = gpiod_get(&test->consumer, "reset", 0);
	tc_require(test, desc && gpiod_get_chip(desc) == chip &&
		   !tc_stack_open_chip(chip, &node),
		   "real descriptor and actual VFS GPIO chip file pin the typed child");
	data = chip->dev->data;
	original = data->gpio;
	map = data->map;
	mm = mm_new();
	tc_require(test, mm && !mm_map_area(mm, address, PAGE_SIZE, VM_READ | VM_WRITE,
					   VM_PRIVATE | VM_ANON, NULL, 0) &&
		   !mm_write_user(mm, address, &line, sizeof(line)) &&
		   !file_ioctl(node, GPIO_GET_LINEHANDLE_IOCTL, address, mm, &result) &&
		   !mm_copy_from_user(mm, &line, address, sizeof(line)) &&
		   line.fd >= 0 && line.fd < FD_MAX,
		   "native line ioctl installs a real FD in the private worker table");
	snapshot = device_snapshot_take();
	tc_require(test, snapshot &&
		   !pci_function_child_get_ready(test->owner[0], &tc956x_function_driver,
						&tc956x_gpio_driver, PCI_FUNCTION_GPIO, &reference),
		   "real typed child lookup holds a snapshot and counted reference");
	device_snapshot_release(snapshot);
	snapshot = NULL;
	tc_require(
		test,
		driver_call_remove(test->child_dev) == EBUSY &&
			test->child_dev->remove_pending &&
			data->gpio == original && data->map == map &&
			map->registered && data->lease.function &&
			tc956x_function_resources(data->lease.function)->sfr ==
				map,
		"typed reference rejects removal and preserves exact GPIO/map handles");
	denied = gpio_to_desc(chip, 4, 0);
	tc_stack_check(test, !denied && errno == EPROBE_DEFER,
		       "busy direct child removal closes new GPIO descriptors");
	gpiod_put(denied);
	tc_require(test, tc_stack_open_chip(chip, &new_node) == EPROBE_DEFER && !new_node &&
		   file_ioctl(node, GPIO_GET_LINEHANDLE_IOCTL,
			      address, mm, &result) == EPROBE_DEFER,
		   "draining GPIO chip rejects new opens and line ioctls");
	pci_function_child_put(reference);
	reference = NULL;
	tc_require(test, pci_unregister_host_bridge(&test->host) == EBUSY &&
		   data->gpio == original && data->map == map && map->registered &&
		   test->pci[0]->msi_irq == test->msi_irq[0] &&
		   iommu_device_is_attached(pci_dma_device(test->pci[0])),
		   "real GPIO descriptor retains the same helper, common BAR, MSI and DMA domain");
	tc_require(test, !gpiod_set_value(desc, false),
		   "existing GPIO consumer can finish while new acquisitions are closed");
	gpiod_put(desc);
	desc = NULL;
	tc_require(test, pci_unregister_host_bridge(&test->host) == EBUSY && data->gpio == original,
		   "chip file and actual line FD continue rejecting checked removal");
	file_unref(node);
	node = NULL;
	tc_require(test, pci_unregister_host_bridge(&test->host) == EBUSY && data->gpio == original,
		   "actual line FD alone retains the helper for same-pointer retry");
	tc_require(test, !fd_close(line.fd), "close the retained native GPIO line FD");
	line.fd = -1;
	tc_require(test, !pci_unregister_host_bridge(&test->host),
		   "last GPIO file close permits complete checked PCI retirement");
	test->host_registered = false;
	tc_require(
		test,
		!data->gpio && !data->lease.function && !data->lease.child &&
			!regmap_lookup_by_device(test->owner[0]) &&
			!test->msi_irq[0] && !test->attached[0],
		"successful same-pointer retry releases common map, IRQ and translated domain");
	r = 0;
out:
	device_snapshot_release(snapshot);
	pci_function_child_put(reference);
	gpiod_put(desc);
	file_unref(new_node);
	file_unref(node);
	tc_stack_close_files();
	mm_unref(mm);
	return r;
}

static int tc_stack_dma(struct tc_stack_test *test)
{
	device *dma = pci_dma_device(test->pci[0]);
	regmap *map = regmap_lookup_by_device(test->owner[0]);
	unsigned int writes;
	int r = EIO;

	tc_require(test, dma->dma_mask == TC956X_DMA_MASK &&
		   dma->coherent_dma_mask == TC956X_DMA_MASK,
		   "TC956x common applies the real 36-bit endpoint DMA aperture");
	test->map_error = EIO;
	test->coherent = dma_alloc_coherent(dma, PAGE_SIZE, &test->coherent_dma);
	tc_require(test, !test->coherent && test->coherent_dma == UINT64_MAX &&
		   !dma_device_has_mappings(dma),
		   "failed native coherent map creates no DMA ownership");
	test->map_error = 0;
	test->coherent = dma_alloc_coherent(dma, PAGE_SIZE + 37, &test->coherent_dma);
	tc_require(test, test->coherent && dma_device_has_mappings(dma) &&
		   dma_is_coherent_allocation(dma, test->coherent_dma, PAGE_SIZE + 37) &&
		   iommu_iova_to_phys_device(dma, test->coherent_dma + 53) ==
			mm_virt_to_phys((uintn_t)test->coherent) + 53,
		   "actual coherent DMA allocation installs a native RAM-domain translation");
	memset(test->coherent, 0xa5, PAGE_SIZE + 37);
	tc_require(test, ((uint8_t *)test->coherent)[PAGE_SIZE + 36] == 0xa5,
		   "coherent mapping retains writable physical backing across a page boundary");
	writes = test->config[0].writes;
	tc_require(test, iommu_detach_device(dma) == EBUSY &&
		   iommu_provider_unregister(&test->provider) == EBUSY &&
		   pci_unregister_host_bridge(&test->host) == EBUSY &&
		   test->config[0].writes == writes &&
		   regmap_lookup_by_device(test->owner[0]) == map &&
		   test->pci[0]->driver && !test->pci[0]->removed,
		   "live coherent DMA rejects teardown before endpoint config writes");
	dma_free_coherent(dma, PAGE_SIZE + 37, test->coherent, test->coherent_dma);
	tc_require(test, !dma_device_has_mappings(dma) &&
		   !dma_is_coherent_allocation(dma, test->coherent_dma, 1),
		   "coherent free retires the actual native DMA ledger entry");
	test->coherent = NULL;
	test->stream = mm_mem_alloc_align(PAGE_SIZE, PAGE_SIZE);
	tc_require(test, test->stream, "allocate real streaming DMA backing pages");
	test->stream_dma = dma_map_single(dma, test->stream, PAGE_SIZE, DMA_BIDIRECTIONAL);
	tc_require(test, test->stream_dma != UINT64_MAX, "map an actual streaming DMA range");
	test->stream_mapped = true;
	tc_require(test, dma_device_has_mappings(dma) &&
		   iommu_iova_to_phys_device(dma, test->stream_dma + 17) ==
			mm_virt_to_phys((uintn_t)test->stream) + 17 &&
		   iommu_detach_device(dma) == EBUSY,
		   "streaming DMA independently retains the original endpoint domain");
	dma_unmap_single(dma, test->stream_dma, PAGE_SIZE, DMA_BIDIRECTIONAL);
	test->stream_mapped = false;
	mm_mem_free(test->stream);
	test->stream = NULL;
	tc_require(test, !dma_device_has_mappings(dma) && test->maps >= 3 &&
		   test->unmaps >= 2 && test->flushes && iommu_device_is_attached(dma) &&
		   iommu_iova_to_phys_device(dma, test->coherent_dma) == UINT64_MAX &&
		   iommu_iova_to_phys_device(dma, test->coherent_dma + PAGE_SIZE) == UINT64_MAX &&
		   iommu_iova_to_phys_device(dma, test->stream_dma) == UINT64_MAX,
		   "streaming unmap drains real translations with native IOMMU flushes");
	r = 0;
out:
	return r;
}

static int tc_stack_owner_reference(struct tc_stack_test *test, bool secondary)
{
	device_snapshot *snapshot = device_snapshot_take();
	tc956x_function *reference = NULL;
	regmap *map = regmap_lookup_by_device(test->owner[0]);
	int r = EIO;

	tc_require(test, snapshot &&
		   !tc956x_function_get_ready(test->owner[secondary], &reference),
		   "counted common resource lease is acquired under a real device snapshot");
	device_snapshot_release(snapshot);
	snapshot = NULL;
	if (secondary) {
		tc_require(test, driver_call_remove(test->owner[0]) == EBUSY &&
			   regmap_lookup_by_device(test->owner[0]) == map &&
			   regmap_lookup_by_device(test->owner[1]) && test->attached[0] &&
			   test->attached[1],
			   "secondary lease rejects primary teardown and retains shared hardware");
	} else {
		tc_require(test, pci_unregister_host_bridge(&test->host) == EBUSY &&
			   regmap_lookup_by_device(test->owner[0]) == map &&
			   !gpiochip_find_by_device(test->child_dev) &&
			   test->child_dev->status == DEVICE_STOPPED && !test->child_dev->parent,
			   "primary lease allows GPIO drain while retaining common resources");
	}
	r = 0;
out:
	device_snapshot_release(snapshot);
	tc956x_function_put(reference);
	return r;
}

static int tc_stack_msi_failure(struct tc_stack_test *test)
{
	pci_dev *pci = test->pci[0];
	regmap *map = regmap_lookup_by_device(test->owner[0]);
	unsigned int irq = pci->msi_irq, *irqs = pci->msi_irqs;
	void *controller = pci->msi_controller;
	int r = EIO;

	tc_require(test, map && irq && irqs && controller && test->msi_irq[0] == irq,
		   "failure test starts with precise real common and MSI ownership");
	tc_require(test, !driver_call_remove(test->owner[1]) &&
		   !regmap_lookup_by_device(test->owner[1]) && !test->msi_irq[1],
		   "drain the secondary before testing exact primary MSI failure ownership");
	tc_require(test, !device_unregister(test->child_dev) &&
		   !gpiochip_find_by_device(test->child_dev),
		   "drain the GPIO child before checked primary MSI retirement");
	if (test->mode == TC_STACK_MSI_DISABLE_FAIL)
		test->msi_disable_error = EIO;
	else if (test->mode == TC_STACK_PVM_MASK_FAIL)
		test->msi_mask_error = EIO;
	else if (test->mode == TC_STACK_MSI_ACTION) {
		tc_require(test, !irq_register(irq, tc_stack_irq, test, "tc956x-stack"),
			   "install a real native IRQ action on the allocated MSI mapping");
		test->action_registered = true;
	} else {
		test->msi_free_error = EIO;
	}
	tc_require(test, driver_call_remove(test->owner[0]) ==
			(test->mode == TC_STACK_MSI_ACTION ? EBUSY : EIO) &&
		   regmap_lookup_by_device(test->owner[0]) == map && map->registered &&
		   test->pci[0]->driver && !pci->removed && test->attached[0],
		   "rejected MSI teardown preserves the common map and PCI binding");
	tc_require(test, pci->msi_pending && pci->msi_irq == irq && pci->msi_irqs == irqs &&
		   pci->msi_controller == controller && pci_irq_vector(pci, 0) < 0 &&
		   irq_get_data(irq) && irq_get_data(irq)->domain == test->msi_domain,
		   "pending checked MSI preserves exact lease and closes vector lookup");
	tc_require(test, pci_msi_controller_unregister(test->tree, test->provider_node) == EBUSY,
		   "retained checked MSI pins its actual controller registration");
	tc_require(test, driver_call_remove(test->owner[0]) ==
			(test->mode == TC_STACK_MSI_ACTION ? EBUSY : EIO) &&
		   regmap_lookup_by_device(test->owner[0]) == map &&
		   test->msi_irq[0] == irq,
		   "repeated failed cleanup retains the same common and IRQ handles");
	r = 0;
out:
	return r;
}

static bool tc_stack_expected_failure(enum tc_stack_mode mode)
{
	return mode >= TC_STACK_BAD_GPIO && mode <= TC_STACK_MSI_READBACK_FAIL;
}

static int tc_stack_policy(struct tc_stack_test *test)
{
	bool disabled0 = test->mode == TC_STACK_FN0_DISABLED ||
		test->mode == TC_STACK_BOTH_DISABLED;
	bool disabled1 = test->mode == TC_STACK_FN1_DISABLED ||
		test->mode == TC_STACK_BOTH_DISABLED;
	int r = EIO;

	for (unsigned int function = 0; function < 2; function++) {
		pci_dev *pci = test->pci[function];
		bool disabled = function ? disabled1 : disabled0;
		bool anonymous = test->mode == TC_STACK_MSIGEN_ANONYMOUS;

		tc_require(test, pci && pci->vendor == 0x1179 && pci->device == 0x0220 &&
			   pci->bus->number == TC_STACK_BUS && pci->devfn == function &&
			   pci->function_of_state == (anonymous ? PCI_FUNCTION_OF_ABSENT :
						      disabled ? PCI_FUNCTION_OF_UNAVAILABLE :
							       PCI_FUNCTION_OF_AVAILABLE) &&
			   pci->function_of_fdt == (anonymous ? NULL : test->tree) &&
			   pci->function_of_node == (anonymous ? -1 : test->function_node[function]),
			   "PCI enumeration retains enabled and disabled function OF policy");
		for (unsigned int bar = 0; bar < 2; bar++) {
			unsigned int index = bar ? 4 : 0;
			struct pci_resource *resource = &pci->resource[index];

			tc_require(test, test->config[function].probes[index] &&
				   resource->assigned &&
				   resource->size == test->bar_size[function][bar] &&
				   resource->cpu_addr == test->bar_phys[function][bar] &&
				   resource->virt &&
				   mm_virt_to_phys((uintn_t)resource->virt) == resource->cpu_addr,
				   "BAR probing and host windows map private physical RAM");
		}
		if (anonymous) {
			char id[64];

			snprintf(id, sizeof(id), "pci-function-%04x:%02x:00.%u",
				 pci->bus->domain->number, TC_STACK_BUS, function);
			test->owner[function] = device_find_by_id(id);
		} else {
			test->owner[function] = device_find_by_node(test->tree,
							 test->function_node[function]);
		}
		if (disabled)
			tc_require(test, !test->owner[function] && !pci->driver &&
				   !iommu_device_is_attached(pci_dma_device(pci)),
				   "disabled function creates no owner or translated PCI binding");
	}
	if (disabled0) {
		tc_require(test, !test->msi_allocs && !test->msi_irq[0] && !test->msi_irq[1] &&
			   tc_stack_read(test, 0, 1, 0x1004) == 0x04000000 &&
			   tc_stack_read(test, 0, 1, 0x1008) == 0x00040003,
			   "disabled primary cannot initialize common hardware for the secondary");
		if (!disabled1)
			tc_require(test, test->owner[1] &&
				   test->owner[1]->status != DEVICE_STARTED &&
				   !regmap_lookup_by_device(test->owner[1]),
				   "enabled secondary defers until primary owns shared hardware");
	}
	r = 0;
out:
	return r;
}

static int tc_stack_multi_instance(struct tc_stack_test *test, gpio_chip *first)
{
	struct tc_stack_test *peer = zalloc(sizeof(*peer));
	struct tc956x_resources resources[2];
	struct tc956x_gpio_data *data[2] = {0};
	struct gpiohandle_request line[2] = {
		{.lines = 1, .lineoffsets = {1}, .flags = GPIOHANDLE_REQUEST_OUTPUT, .fd = -1},
		{.lines = 1, .lineoffsets = {1}, .flags = GPIOHANDLE_REQUEST_OUTPUT, .fd = -1},
	};
	struct gpiohandle_data values = {.values = {1}};
	struct tc_stack_test *fixtures[2] = {test, peer};
	gpio_chip *chips[2] = {first, NULL};
	struct gpio_desc *desc[2] = {0}, *pin = NULL, *extra = NULL;
	struct pci_function_child *references[2] = {0};
	device_snapshot *snapshot = NULL;
	struct file *nodes[2] = {0}, *line_file = NULL, *new_node = NULL;
	mm_struct *mm = NULL;
	const uintn_t address = 0x10000000;
	intn_t result = -1;
	int r = EIO, cleanup;

	if (!peer)
		return ENOMEM;
	peer->mode = TC_STACK_CHILD;
	peer->serial = ++tc_stack_serial;
	peer->next = tc_stack_tests;
	tc_stack_tests = peer;
	desc[0] = gpiod_get(&test->consumer, "reset", 0);
	tc_require(test, desc[0] && gpiod_get_chip(desc[0]) == first,
		   "retain the first real GPIO provider while starting a second instance");
	tc_require(test, !tc_stack_prepare(peer) && !tc_stack_start_provider(peer) &&
		   !tc_stack_start_host(peer),
		   "enumerate a second live TC956x host with its real RAM providers");
	(void)pci_function_probe_pending(&tc956x_function_driver);
	(void)pci_function_probe_pending(&tc956x_function_driver);
	tc_require(test, !tc_stack_policy(peer) &&
		   !tc_stack_resources(peer, 0, &resources[0]) &&
		   !tc_stack_resources(peer, 1, &resources[1]) &&
		   !tc_stack_gpio_lookup(peer, &chips[1], &pin) &&
		   !tc_stack_gpio_operations(peer, chips[1]),
		   "second real common owner and GPIO child start while the first remains live");
	tc_require(test, test->host.domain.number != peer->host.domain.number &&
		   test->tree != peer->tree && chips[0] != chips[1] &&
		   chips[0]->label && chips[1]->label && strcmp(chips[0]->label, chips[1]->label) &&
		   chips[0]->dev == test->child_dev && chips[1]->dev == peer->child_dev,
		   "two real TC956x instances publish separate chips and unique provider labels");
	for (unsigned int i = 0; i < 2; i++) {
		if (!desc[i])
			desc[i] = gpiod_get(&fixtures[i]->consumer, "reset", 0);
		tc_require(test, desc[i] && gpiod_get_chip(desc[i]) == chips[i] &&
			   chips[i]->dev == fixtures[i]->child_dev && chips[i]->of_node_valid &&
			   chips[i]->of_fdt == fixtures[i]->tree &&
			   chips[i]->of_node == fixtures[i]->gpio_node,
			   "each private FDT consumer resolves its actual GPIO provider");
		data[i] = chips[i]->dev->data;
	}
	gpiod_put(pin);
	pin = NULL;
	tc_require(test, data[0]->gpio && data[1]->gpio && data[0]->gpio != data[1]->gpio &&
		   data[0]->map != data[1]->map &&
		   !gpiod_direction_output(desc[0], true) &&
		   !gpiod_direction_output(desc[1], false) &&
		   (tc_stack_read(test, 0, 1, 0x1210) & 1) &&
		   !(tc_stack_read(peer, 0, 1, 0x1210) & 1),
		   "independent descriptors drive only their original common BAR4 mappings");
	mm = mm_new();
	tc_require(test, mm && !mm_map_area(mm, address, PAGE_SIZE, VM_READ | VM_WRITE,
					   VM_PRIVATE | VM_ANON, NULL, 0),
		   "create real user ioctl memory for both live GPIO chips");
	for (unsigned int i = 0; i < 2; i++)
		tc_require(test, !tc_stack_open_chip(chips[i], &nodes[i]) &&
			   !mm_write_user(mm, address, &line[i], sizeof(line[i])) &&
			   !file_ioctl(nodes[i], GPIO_GET_LINEHANDLE_IOCTL, address, mm, &result) &&
			   !mm_copy_from_user(mm, &line[i], address, sizeof(line[i])) &&
			   line[i].fd >= 0 && line[i].fd < FD_MAX,
			   "each native GPIO chip installs an actual line FD in the worker table");
	tc_require(test, line[0].fd != line[1].fd,
		   "separate providers retain separate real line file descriptors");
	snapshot = device_snapshot_take();
	tc_require(test, snapshot, "hold a device snapshot for both typed GPIO lookups");
	for (unsigned int i = 0; i < 2; i++)
		tc_require(test, !pci_function_child_get_ready(fixtures[i]->owner[0],
							     &tc956x_function_driver,
							     &tc956x_gpio_driver,
							     PCI_FUNCTION_GPIO, &references[i]) &&
			   pci_function_child_device(references[i]) == fixtures[i]->child_dev,
			   "typed GPIO references preserve each original PCI parent identity");
	device_snapshot_release(snapshot);
	snapshot = NULL;
	tc_require(test, pci_unregister_host_bridge(&test->host) == EBUSY &&
		   data[0]->gpio && data[1]->gpio && data[0]->map->registered &&
		   data[1]->map->registered && peer->child_dev->status == DEVICE_STARTED &&
		   !peer->child_dev->remove_pending,
		   "removing one instance closes its own child without draining the other");
	pci_function_child_put(references[0]);
	references[0] = NULL;
	tc_require(test, pci_unregister_host_bridge(&test->host) == EBUSY &&
		   data[0]->gpio && data[1]->gpio &&
		   !gpiod_set_value(desc[0], false) && !gpiod_set_value(desc[1], true),
		   "existing descriptors on both chips continue while only the first drains");
	gpiod_put(desc[0]);
	desc[0] = NULL;
	tc_require(test, pci_unregister_host_bridge(&test->host) == EBUSY,
		   "first chip open and first line FD independently retain its resources");
	file_unref(nodes[0]);
	nodes[0] = NULL;
	tc_require(test, pci_unregister_host_bridge(&test->host) == EBUSY && data[0]->gpio,
		   "first line FD alone blocks first-instance removal");
	tc_require(test, !fd_close(line[0].fd), "close only the first instance's actual line FD");
	line[0].fd = -1;
	tc_require(test, !pci_unregister_host_bridge(&test->host),
		   "first instance completes checked removal while second consumers remain live");
	test->host_registered = false;
	tc_require(test, !data[0]->gpio && !regmap_lookup_by_device(test->owner[0]) &&
		   test->pci[0]->removed && !test->msi_irq[0] && !test->attached[0] &&
		   data[1]->gpio && regmap_lookup_by_device(peer->owner[0]) == data[1]->map &&
		   peer->host_registered && !peer->pci[0]->removed && peer->msi_irq[0] &&
		   iommu_device_is_attached(pci_dma_device(peer->pci[0])),
		   "first retirement preserves the second GPIO, common map, IRQ and DMA domain");
	line_file = fd_get(line[1].fd);
	tc_require(test, line_file && !mm_write_user(mm, address, &values, sizeof(values)) &&
		   !file_ioctl(line_file, GPIOHANDLE_SET_LINE_VALUES_IOCTL, address, mm, &result) &&
		   (tc_stack_read(peer, 0, 1, 0x1210) & BIT(1)),
		   "second actual line FD drives GPIO after first retirement");
	file_unref(line_file);
	line_file = NULL;
	extra = gpio_to_desc(chips[1], 4, 0);
	tc_require(test, extra && !gpiod_direction_output(extra, true) &&
		   !tc_stack_open_chip(chips[1], &new_node) &&
		   !tc_stack_resources(peer, 0, &resources[0]),
		   "second instance still accepts new GPIO consumers, opens and common leases");
	gpiod_put(extra);
	extra = NULL;
	file_unref(new_node);
	new_node = NULL;
	pci_function_child_put(references[1]);
	references[1] = NULL;
	tc_require(test, pci_unregister_host_bridge(&peer->host) == EBUSY && data[1]->gpio,
		   "second instance independently retains its descriptor, chip open and line FD");
	gpiod_put(desc[1]);
	desc[1] = NULL;
	file_unref(nodes[1]);
	nodes[1] = NULL;
	tc_require(test, pci_unregister_host_bridge(&peer->host) == EBUSY && data[1]->gpio,
		   "second line FD alone retains the second instance for checked retry");
	tc_require(test, !fd_close(line[1].fd), "close the second instance's actual line FD");
	line[1].fd = -1;
	tc_require(test, !pci_unregister_host_bridge(&peer->host),
		   "second instance completes its independent checked removal");
	peer->host_registered = false;
	tc_require(test, !data[1]->gpio && !regmap_lookup_by_device(peer->owner[0]) &&
		   !peer->msi_irq[0] && !peer->attached[0],
		   "both real common GPIO instances retire with no cross-instance resources");
	r = 0;
out:
	device_snapshot_release(snapshot);
	pci_function_child_put(references[0]);
	pci_function_child_put(references[1]);
	gpiod_put(pin);
	gpiod_put(extra);
	gpiod_put(desc[0]);
	gpiod_put(desc[1]);
	file_unref(line_file);
	file_unref(new_node);
	file_unref(nodes[0]);
	file_unref(nodes[1]);
	tc_stack_close_files();
	mm_unref(mm);
	cleanup = tc_stack_cleanup(peer);
	tc_stack_check(test, !cleanup && !peer->host_registered &&
		       !peer->provider_registered && !peer->msi_registered &&
		       peer->allocs == peer->frees && peer->msi_allocs == peer->msi_frees,
		       "second complete fixture cleanup balances real providers, domains and IRQs");
	test->checks += peer->checks;
	test->failures += peer->failures;
	return cleanup ? cleanup : r;
}

struct tc_reset_fixture {
	struct tc956x_mac mac;
	device dev;
	const gpio_ops *original;
	gpio_ops ops;
	unsigned int requests, frees, writes;
	bool request_error, direction_error, stop;
};

static struct tc_reset_fixture *tc_reset_active;

static int tc_reset_request(gpio_chip *chip, unsigned int offset)
{
	struct tc_reset_fixture *f = tc_reset_active;

	f->requests++;
	return f->request_error ? EIO : f->original->request(chip, offset);
}

static void tc_reset_free(gpio_chip *chip, unsigned int offset)
{
	struct tc_reset_fixture *f = tc_reset_active;

	f->frees++;
	if (f->original->free)
		f->original->free(chip, offset);
}

static int tc_reset_output(gpio_chip *chip, unsigned int offset, bool value)
{
	struct tc_reset_fixture *f = tc_reset_active;

	f->writes++;
	return f->direction_error ? EIO : f->original->direction_output(chip, offset, value);
}

static int tc_reset_set(gpio_chip *chip, unsigned int offset, bool value)
{
	struct tc_reset_fixture *f = tc_reset_active;

	f->writes++;
	return f->original->set(chip, offset, value);
}

static int tc_reset_model(void *context)
{
	struct tc_reset_fixture *f = context;
	uint8_t *pcs = f->mac.port + TC956X_XPCS;

	while (!__atomic_load_n(&f->stop, __ATOMIC_ACQUIRE)) {
		uint32_t value = mmio_read32(pcs);

		if (value & BIT(15))
			mmio_write32(pcs, value & ~BIT(15));
		task_yield();
	}
	return 0;
}

static int tc_stack_mac_reset_one(struct tc_stack_test *test, gpio_chip *chip,
				  of_node firmware)
{
	struct tc_reset_fixture *f = zalloc(sizeof(*f));
	device_snapshot *snapshot = NULL;
	tc956x_function *function = NULL;
	gpio_desc *peer = NULL;
	task *model = NULL;
	void *window = NULL;
	unsigned int before, maximum;
	int r = EIO, cleanup, code;

	if (!f)
		return ENOMEM;
	f->mac.priv.plat = &f->mac.plat;
	f->mac.plat.private = &f->mac;
	f->mac.priv.dev = &f->dev;
	f->dev.status = DEVICE_STARTED;
	f->mac.firmware = firmware;
	f->mac.interface = PHY_INTERFACE_MODE_SGMII;
	f->mac.sgmii_plus = true;
	snapshot = device_snapshot_take();
	tc_require(test, snapshot && !tc956x_function_get_ready(test->owner[0], &function),
		   "reset setup test pins the real RAM common owner");
	f->mac.lease.function = function;
	f->mac.res = tc956x_function_resources(function);
	r = tc956x_sfr_window(function, f->mac.res->emac_offset,
			      TC956X_PORT_SIZE, &window);
	tc_require(test, !r, "bound the real setup MMIO window");
	f->mac.port = window;
	mmio_write32(f->mac.port + TC956X_PMA + 0x168, BIT(0));
	f->original = chip->ops;
	f->ops = *chip->ops;
	f->ops.request = tc_reset_request;
	f->ops.free = tc_reset_free;
	f->ops.direction_output = tc_reset_output;
	f->ops.set = tc_reset_set;
	tc_reset_active = f;
	chip->ops = &f->ops;
	model = task_create_kernel_ex("tc956x-reset-model", tc_reset_model, f,
				      TASK_PRIORITY_DEFAULT, false);
	tc_require(test, model, "create RAM PCS reset-completion model");
	cleanup = task_start(model);
	if (cleanup) {
		task_free(model);
		model = NULL;
		r = cleanup;
		goto out;
	}
	peer = gpiod_get(&test->consumer, "reset", 0);
	tc_require(test, peer && !gpiod_request(peer, "reset-owner"), "preclaim PHY reset line");
	before = f->requests;
	tc_require(test, tc956x_setup(&f->mac.priv) == EBUSY && !f->writes &&
		   f->requests == before, "real MAC setup cannot drive a preclaimed reset line");
	tc_require(test, !tc956x_teardown(&f->mac.priv) &&
		   gpiod_request(peer, "reset-owner") == EALREADY,
		   "failed setup cleanup preserves the original GPIO owner's request");
	gpiod_free(peer);
	f->request_error = true;
	before = f->requests;
	tc_require(test, tc956x_setup(&f->mac.priv) == EIO && !f->writes &&
		   f->requests == before + 1, "provider request failure precedes every GPIO write");
	tc_require(test, !tc956x_teardown(&f->mac.priv), "clean a failed GPIO request setup");
	f->request_error = false;
	tc_require(test, !gpiod_request(peer, "reset-owner"),
		   "request failure leaves no line reservation");
	gpiod_free(peer);
	tc_require(test, !tc956x_setup(&f->mac.priv) && f->writes == 2 &&
		   gpiod_request(peer, "reset-owner") == EBUSY,
		   "real MAC setup completes PCS setup and exclusively pulses PHY reset");
	maximum = f->mac.res->sfr->config.max_register;
	f->mac.res->sfr->config.max_register = 0;
	cleanup = tc956x_teardown(&f->mac.priv);
	f->mac.res->sfr->config.max_register = maximum;
	tc_require(test, cleanup && !f->mac.phy_reset &&
		   !gpiod_request(peer, "reset-owner"),
		   "failed port teardown reports the error and releases the reset line");
	gpiod_free(peer);
	before = f->frees;
	tc_require(test, !tc956x_teardown(&f->mac.priv) && f->frees == before &&
		   !gpiod_request(peer, "reset-owner"),
		   "successful teardown retry leaves no stale reset request");
	gpiod_free(peer);
	f->direction_error = true;
	tc_require(test, tc956x_setup(&f->mac.priv) == EIO &&
		   gpiod_request(peer, "reset-owner") == EBUSY,
		   "late setup failure retains its acquired GPIO until teardown");
	tc_require(test, !tc956x_teardown(&f->mac.priv) && !gpiod_request(peer, "reset-owner"),
		   "failed setup cleanup releases its successful GPIO request");
	r = 0;
out:
	if (model) {
		__atomic_store_n(&f->stop, true, __ATOMIC_RELEASE);
		cleanup = task_join(model, &code);
		model = NULL;
		if (!r)
			r = cleanup;
		if (!r && code)
			r = code;
	}
	cleanup = tc956x_teardown(&f->mac.priv);
	if (!r)
		r = cleanup;
	gpiod_put(peer);
	if (f->original)
		chip->ops = f->original;
	tc_reset_active = NULL;
	tc956x_function_put(function);
	if (snapshot)
		device_snapshot_release(snapshot);
	free(f);
	return r;
}

static int tc_stack_mac_reset(struct tc_stack_test *test, gpio_chip *chip)
{
	of_node firmware[2] = {
		test->consumer.of,
		{.fdt = &test->tree,
		 .node = of_path_offset(test->tree, "/consumer-legacy")},
	};

	for (unsigned int i = 0; i < ARRAYLEN(firmware); i++) {
		int r = tc_stack_mac_reset_one(test, chip, firmware[i]);

		if (r)
			return r;
	}
	return 0;
}

static int tc_stack_run(struct tc_stack_test *test)
{
	struct tc956x_resources resources[2];
	gpio_chip *chip = NULL;
	gpio_desc *pin = NULL;
	unsigned int initial_frees;
	int r = EIO, cleanup;

	tc_require(test, !tc_stack_prepare(test),
		   "prepare private FDT, RAM BARs and generic devices");
	if (tc_stack_generic_mode(test->mode)) {
		tc_require(test, !tc_stack_generic_register(test),
			   "register a real PCI driver for the separate synthetic ID");
		if (test->mode == TC_STACK_GENERIC_PROBE_FAIL)
			test->msi_free_error = EIO;
	}
	if (test->mode == TC_STACK_MSI_ALLOC_FAIL || test->mode == TC_STACK_MSI_RETAIN_FAIL) {
		test->msi_alloc_error = EIO;
		if (test->mode == TC_STACK_MSI_RETAIN_FAIL) {
			test->msi_retained_error = true;
			test->msi_free_error = EIO;
		}
	}
	if (test->mode == TC_STACK_MSI_PROGRAM_FAIL)
		test->msi_program_error = EIO;
	if (test->mode == TC_STACK_MSI_READBACK_FAIL)
		test->msi_bad_readback = true;
	if (test->mode != TC_STACK_PROVIDER_LATE)
		tc_require(test, !tc_stack_start_provider(test),
			   "probe generic RAM IOMMU and MSI provider");
	tc_require(test, !tc_stack_start_host(test), "probe host and enumerate both PCI functions");
	if (test->mode == TC_STACK_PROVIDER_LATE) {
		tc_require(test, !test->pci[0]->driver && !test->pci[1]->driver && !test->allocs &&
			   !test->msi_allocs, "missing provider leaves both endpoints unbound");
		tc_require(test, !tc_stack_start_provider(test),
			   "late provider reaches STARTED through probe");
		pci_retry_deferred_devices();
	}
	tc_require(test, test->provider_probing && test->provider_dev->status == DEVICE_STARTED,
		   "provider state transitions are produced by the native driver core");
	if (tc_stack_generic_mode(test->mode)) {
		r = tc_stack_generic_test(test);
		goto out;
	}
	(void)pci_function_probe_pending(&tc956x_function_driver);
	(void)pci_function_probe_pending(&tc956x_function_driver);
	tc_require(test, !tc_stack_policy(test), "validate function enable policy and resources");
	if (test->mode == TC_STACK_FN0_DISABLED || test->mode == TC_STACK_BOTH_DISABLED) {
		r = 0;
		goto out;
	}
	tc_require(test, test->owner[0], "primary PCI function owns its canonical generic device");
	if (tc_stack_expected_failure(test->mode)) {
		tc_require(test, test->owner[0]->status != DEVICE_STARTED &&
			   !gpiochip_find_by_device(test->owner[0]),
			   "invalid resources or failed MSI cannot publish a ready common owner");
		if (test->mode == TC_STACK_MSI_RETAIN_FAIL) {
			unsigned int irq = test->pci[0]->msi_irq;
			unsigned int *irqs = test->pci[0]->msi_irqs;
			regmap *map = regmap_lookup_by_device(test->owner[0]);

			tc_require(test, test->owner[0]->remove_pending && map &&
				   test->pci[0]->msi_checked && test->pci[0]->msi_pending && irq &&
				   test->msi_irq[0] == irq && irq_get_data(irq) &&
				   driver_call_remove(test->owner[0]) == EIO &&
				   regmap_lookup_by_device(test->owner[0]) == map &&
				   test->pci[0]->msi_irqs == irqs && test->pci[0]->msi_irq == irq,
				   "retained alloc error preserves common/IRQ ownership for retry");
		} else {
			tc_require(test, !regmap_lookup_by_device(test->owner[0]) &&
				   !test->msi_irq[0] && !test->pci[0]->irq_mode &&
				   test->msi_allocs == test->msi_frees,
				   "failed common init rolls back its map and allocated MSI");
			if (test->bar_size[0][0] >= 0x880)
				tc_require(test, !(tc_stack_read(test, 0, 0, 0x800) & 1) &&
					   !(tc_stack_read(test, 0, 1, 0x1004) & BIT(18)) &&
					   (tc_stack_read(test, 0, 1, 0x1008) & BIT(18)),
					   "common rollback disables TAMAP and MSIGEN clock/reset");
		}
		r = 0;
		goto out;
	}
	tc_require(test, test->owner[0]->status == DEVICE_STARTED &&
		   !tc_stack_resources(test, 0, &resources[0]),
		   "primary common resources are ready through the native typed owner");
	if (test->mode != TC_STACK_FN1_DISABLED)
		tc_require(test, test->owner[1] && test->owner[1]->status == DEVICE_STARTED &&
			   !tc_stack_resources(test, 1, &resources[1]) &&
			   resources[0].sfr != resources[1].sfr,
			   "secondary owns distinct BAR4 and shares primary common hardware");
	if (test->mode == TC_STACK_SHARED_DEVID) {
		uint16_t message[2];

		for (unsigned int index = 0; index < 2; index++)
			memcpy(&message[index], test->config[index].bytes + TC_STACK_MSI_CAP + 12,
			       sizeof(message[index]));
		tc_require(test, test->msi_devid[0] == 0x1401 && test->msi_devid[1] == 0x1401 &&
			   test->msi_irq[0] != test->msi_irq[1] && message[0] != message[1] &&
			   test->pci[0]->msi_irqs != test->pci[1]->msi_irqs &&
			   test->pci[0]->msi_cap == TC_STACK_MSI_CAP &&
			   test->pci[1]->msi_cap == TC_STACK_MSI_CAP,
			   "shared DeviceID retains distinct messages, IRQs and PCI leases");
	}
	tc_require(test, tc_stack_read(test, 0, 0, 0x800) == 0x47 &&
		   tc_stack_read(test, 0, 0, 0x804) == 0x10 &&
		   !tc_stack_read(test, 0, 0, 0x808) && !tc_stack_read(test, 0, 0, 0x80c) &&
		   !tc_stack_read(test, 0, 0, 0x820) && !tc_stack_read(test, 0, 0, 0x840) &&
		   !tc_stack_read(test, 0, 0, 0x860) &&
		   (tc_stack_read(test, 0, 1, 0x1004) & BIT(18)) &&
		   !(tc_stack_read(test, 0, 1, 0x1008) & BIT(18)),
		   "actual common code programs TAMAP and enables MSIGEN reset and clock state");
	if (test->mode == TC_STACK_DOWNSTREAM || test->mode == TC_STACK_GPIO_DISABLED ||
	    test->mode == TC_STACK_MSIGEN_ANONYMOUS) {
		device_snapshot *snapshot = device_snapshot_take();
		pci_function_child *child = NULL;

		if (!snapshot) {
			r = ENOMEM;
			goto out;
		}
		cleanup = pci_function_child_get_ready(test->owner[0], &tc956x_function_driver,
						       &tc956x_gpio_driver,
						       PCI_FUNCTION_GPIO, &child);
		tc_stack_check(test, cleanup && !child,
			       "absent or disabled GPIO node does not invent a provider");
		pci_function_child_put(child);
		device_snapshot_release(snapshot);
	} else {
		tc_require(test, !tc_stack_gpio_lookup(test, &chip, &pin) &&
			   !tc_stack_gpio_operations(test, chip),
			   "typed GPIO child satisfies binding aliases and line policy");
		gpiod_put(pin);
		pin = NULL;
	}
	if (test->mode >= TC_STACK_MSIGEN_DISPATCH || test->mode == TC_STACK_DOWNSTREAM)
		tc_require(test, !tc_stack_msigen_test(test, resources),
			   "native MSIGEN source dispatch and retained cascade lifetimes");
	else if (test->mode == TC_STACK_MULTI_INSTANCE)
		tc_require(test, !tc_stack_multi_instance(test, chip),
			   "two live instances preserve independent GPIO and cleanup");
	else if (test->mode == TC_STACK_GPIO_LIFETIME)
		tc_require(test, !tc_stack_lifetime(test, chip),
			   "drain GPIO consumers before common resources");
	else if (test->mode == TC_STACK_OWNER_REFERENCE || test->mode == TC_STACK_FN1_REFERENCE)
		tc_require(test, !tc_stack_owner_reference(test,
						      test->mode == TC_STACK_FN1_REFERENCE),
			   "counted common users retain the dependency chain");
	else if ((test->mode >= TC_STACK_MSI_DISABLE_FAIL && test->mode <= TC_STACK_MSI_ACTION) ||
		 test->mode == TC_STACK_PVM_MASK_FAIL)
		tc_require(test, !tc_stack_msi_failure(test),
			   "checked MSI failure retains native resources");
	else if (test->mode == TC_STACK_DMA_DETACH_FAIL) {
		tc_require(test, !tc_stack_dma(test),
			   "native coherent and streaming DMA ownership");
		initial_frees = test->frees;
		test->detach_error = EIO;
		tc_require(test, pci_unregister_host_bridge(&test->host) == EIO &&
			   test->host_registered && test->pci[0]->driver && test->pci[1]->driver &&
			   !test->pci[0]->removed && !test->pci[1]->removed &&
			   test->frees == initial_frees && test->attached[0] && test->attached[1],
			   "detach failure retains PCI bindings and domains for retry");
	}
	if (test->mode == TC_STACK_ALIAS)
		tc_require(test, !tc_stack_mac_reset(test, chip),
			   "actual MAC setup GPIO ownership and unwind");
	r = 0;
out:
	gpiod_put(pin);
	tc_stack_close_files();
	cleanup = tc_stack_cleanup(test);
	if (cleanup) {
		tc_stack_check(test, false, "cleanup failed; retain fixture and stop later modes");
		return cleanup;
	}
	tc_stack_check(test, !test->host_registered && !test->provider_registered &&
		       !test->msi_registered && !test->msi_domain &&
		       !test->msi_irq[0] && !test->msi_irq[1] &&
		       !test->attached[0] && !test->attached[1] &&
		       test->allocs == test->frees && test->msi_allocs == test->msi_frees,
		       "successful checked teardown balances actual domain and MSI allocations");
	if (test->owner[0])
		tc_stack_check(test, !regmap_lookup_by_device(test->owner[0]),
			       "retired primary has no registered common map");
	if (test->owner[1])
		tc_stack_check(test, !regmap_lookup_by_device(test->owner[1]),
			       "retired secondary has no registered function map");
	for (unsigned int function = 0; function < 2; function++)
		if (test->msigen_domain[function])
			tc_stack_check(test, !test->msigen_domain[function]->registered &&
				       !test->msigen_domain[function]->map_count,
				       "all source mappings and cascade parent pins retire after retry");
	for (unsigned int index = 0; index < 2; index++) {
		uint16_t msi;

		memcpy(&msi, test->config[index].bytes + TC_STACK_MSI_CAP + 2, sizeof(msi));
		if (msi & 0x100) {
			uint32_t mask, pending;
			unsigned int offset = TC_STACK_MSI_CAP + (msi & 0x80 ? 16 : 12);

			memcpy(&mask, test->config[index].bytes + offset, sizeof(mask));
			memcpy(&pending, test->config[index].bytes + offset + 4, sizeof(pending));
			tc_stack_check(test, mask == 0xa5a50001 && pending == 0xdeadbeef &&
				       !test->config[index].pending_writes,
				       "PVM cleanup masks vector zero and preserves pending bits");
		}
	}
	return r ? r : test->failures ? EIO : 0;
}

static int tc_stack_worker(void *context)
{
	task *current = task_current();
	unsigned int checks = 0, failures = 0, modes = 0;
	int r;

	(void)context;
	if (!current || current->files)
		return EINVAL;
	current->files = fdtable_new();
	if (!current->files)
		return ENOMEM;
	r = pci_function_driver_register(&tc956x_function_driver);
	if (r && r != EEXIST)
		return r;
	for (unsigned int mode = 0; mode < TC_STACK_MODES; mode++) {
		struct tc_stack_test *test = zalloc(sizeof(*test));

		if (!test)
			return ENOMEM;
		test->mode = mode;
		test->serial = ++tc_stack_serial;
		test->next = tc_stack_tests;
		tc_stack_tests = test;
		r = tc_stack_run(test);
		if (mode >= TC_STACK_MSIGEN_DISPATCH)
			log_debug("TC956x source RAM mode %u: %u checks, %u failures, result %d",
				 mode, test->checks, test->failures, r);
		checks += test->checks;
		failures += test->failures;
		modes++;
		if (r) {
			failures++;
			break;
		}
	}
	log_info("TC956x common GPIO native RAM self test done: %u modes, %u checks, %u failures",
		 modes, checks, failures);
	return failures ? EIO : 0;
}

static int tc_stack_selftest(void)
{
	task *worker;
	int r, code = -1;

	if (tc_stack_running)
		return EBUSY;
	tc_stack_running = true;
	worker = task_create_kernel_ex("tc956x-stack-test", tc_stack_worker, NULL,
				       TASK_PRIORITY_DEFAULT, false);
	if (!worker) {
		tc_stack_running = false;
		return ENOMEM;
	}
	r = task_start(worker);
	if (r) {
		task_free(worker);
		tc_stack_running = false;
		return r;
	}
	r = task_join(worker, &code);
	tc_stack_running = false;
	return r ? r : code;
}

REGISTER_DRIVER_SELFTEST(tc956x_stack, "tc956x-stack", "TC956x common GPIO native RAM self test",
			 tc_stack_selftest, SELFTEST_DEFAULT);
