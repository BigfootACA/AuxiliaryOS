/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef TC956X_STACK_SELFTEST_H
#define TC956X_STACK_SELFTEST_H

#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <kernel/core/driver.h>
#include <kernel/task/sync.h>
#include <kernel/core/irq.h>
#include <kernel/core/log.h>
#include <kernel/pci/tc956x.h>
#include <kernel/soc/iommu.h>
#include <kernel/soc/dma.h>

#define TC_STACK_BUS 5
#define TC_STACK_BAR0_SIZE 0x1000U
#define TC_STACK_BAR4_SIZE 0x80000U
#define TC_STACK_MSI_CAP 0x50U
#define TC_STACK_MAPS 16
#define TC_STACK_GENERIC_VENDOR 0xfffeU
#define TC_STACK_GENERIC_DEVICE 0x7410U

enum tc_stack_mode {
	TC_STACK_ALIAS,
	TC_STACK_CHILD,
	TC_STACK_DOWNSTREAM,
	TC_STACK_FN0_DISABLED,
	TC_STACK_FN1_DISABLED,
	TC_STACK_BOTH_DISABLED,
	TC_STACK_GPIO_DISABLED,
	TC_STACK_BAD_GPIO,
	TC_STACK_SHORT_BAR0,
	TC_STACK_SHORT_BAR4,
	TC_STACK_MSI_ALLOC_FAIL,
	TC_STACK_MSI_RETAIN_FAIL,
	TC_STACK_MSI_PROGRAM_FAIL,
	TC_STACK_MSI_READBACK_FAIL,
	TC_STACK_MSI_DISABLE_FAIL,
	TC_STACK_MSI_FREE_FAIL,
	TC_STACK_MSI_ACTION,
	TC_STACK_DMA_DETACH_FAIL,
	TC_STACK_GPIO_LIFETIME,
	TC_STACK_OWNER_REFERENCE,
	TC_STACK_FN1_REFERENCE,
	TC_STACK_PROVIDER_LATE,
	TC_STACK_PVM32,
	TC_STACK_PVM64,
	TC_STACK_PVM_MASK_FAIL,
	TC_STACK_SHARED_DEVID,
	TC_STACK_GENERIC_PROBE_FAIL,
	TC_STACK_GENERIC_QUIESCE,
	TC_STACK_MULTI_INSTANCE,
	TC_STACK_MSIGEN_DISPATCH,
	TC_STACK_MSIGEN_RETAIN,
	TC_STACK_MSIGEN_SUBDOMAIN,
	TC_STACK_MSIGEN_ANONYMOUS,
	TC_STACK_MSIGEN_WAIT,
	TC_STACK_MSIGEN_MASK_FAIL,
	TC_STACK_MODES,
};

struct tc_stack_msigen_irq {
	struct tc_stack_test *test;
	unsigned int irq, function, source, hits;
	bool registered, handled, sticky, stall, stalled;
};

struct tc_stack_config {
	uint8_t bytes[PCI_CFG_SPACE_SIZE];
	uint32_t masks[PCI_NUM_BARS];
	bool probing[PCI_NUM_BARS];
	unsigned int probes[PCI_NUM_BARS], writes;
	unsigned int pending_writes;
};

struct tc_stack_test {
	struct tc_stack_test *next;
	enum tc_stack_mode mode;
	unsigned int serial, checks, failures;
	uint64_t storage[1024];
	void *tree;
	int host_node, provider_node, function_node[2], gpio_node;
	device *host_dev, *provider_dev, *owner[2], *child_dev;
	device consumer;
	pci_host_bridge host;
	pci_dev *pci[2];
	struct tc_stack_config config[2];
	void *bars[2][2];
	size_t bar_size[2][2];
	uint64_t bar_phys[2][2];
	bool host_registered, provider_registered, msi_registered;
	iommu_provider provider;
	irq_domain *msi_domain;
	irq_chip msi_chip;
	unsigned int msi_irq[2], msi_allocs, msi_frees, msi_free_attempts, msi_disables;
	uint32_t msi_devid[2];
	unsigned int allocs, frees, attaches, detaches, maps, unmaps, flushes;
	unsigned int attached[2];
	int attach_error, detach_error, map_error, msi_alloc_error;
	int msi_free_error, msi_program_error, msi_disable_error;
	int msi_mask_error;
	bool msi_retained_error, msi_bad_readback, provider_probing;
	void *coherent, *stream;
	dma_addr_t coherent_dma, stream_dma;
	bool stream_mapped, action_registered;
	bool generic_registered;
	unsigned int generic_probes[2], generic_quiesces[2], generic_removes[2];
	struct tc_stack_msigen_irq msigen_source[2][TC956X_IRQ_COUNT];
	irq_domain *msigen_domain[2], *msigen_child;
	irq_chip msigen_child_chip;
	unsigned int msigen_child_irq, msi_eois[4];
};

static inline bool tc_stack_generic_mode(enum tc_stack_mode mode)
{
	return mode == TC_STACK_GENERIC_PROBE_FAIL || mode == TC_STACK_GENERIC_QUIESCE;
}

bool tc_stack_check(struct tc_stack_test *test, bool passed, const char *message);
int tc_stack_prepare(struct tc_stack_test *test);
int tc_stack_start_provider(struct tc_stack_test *test);
int tc_stack_start_host(struct tc_stack_test *test);
int tc_stack_cleanup(struct tc_stack_test *test);
int tc_stack_generic_register(struct tc_stack_test *test);
int tc_stack_generic_unregister(struct tc_stack_test *test);
int tc_stack_generic_test(struct tc_stack_test *test);
int tc_stack_msigen_test(struct tc_stack_test *test, struct tc956x_resources resources[2]);
int tc_stack_msigen_cleanup(struct tc_stack_test *test);
uint32_t tc_stack_read(struct tc_stack_test *test, unsigned int function,
		       unsigned int bar, uint32_t offset);
void tc_stack_write(struct tc_stack_test *test, unsigned int function,
		    unsigned int bar, uint32_t offset, uint32_t value);
bool tc_stack_irq(unsigned int irq, void *context);

#define tc_require(test, condition, message) do { \
	if (!tc_stack_check(test, condition, message)) { \
		r = EIO; \
		goto out; \
	} \
} while (0)

#endif
