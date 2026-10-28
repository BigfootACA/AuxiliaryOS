/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef STMMAC_RESOURCE_SELFTEST_H
#define STMMAC_RESOURCE_SELFTEST_H
#include "../../drivers/net/ethernet/stmmac/stmmac-core/stmmac-core.h"
#include <kernel/tests/selftest.h>
#include <kernel/soc/iommu.h>
#include <kernel/mm/memory.h>

#define TEST_PAGES (STMMAC_RX_RING_SIZE + STMMAC_TX_RING_SIZE + 8U)
#define TEST_MODES 21U
#define TEST_MASK ((UINT64_C(1) << 36) - 1)

struct stmmac_test {
	struct stmmac_test *next;
	void *tree;
	uint64_t fdt_space[1024];
	uint32_t registers[2048];
	device *provider_dev, *dma_dev, *mac_dev;
	iommu_provider provider;
	iommu_domain domain;
	irq_domain *interrupts;
	irq_chip chip;
	uint64_t iova[TEST_PAGES], phys[TEST_PAGES];
	unsigned int irq[3], enabled, pending, scopes;
	unsigned int mode, serial, checks, failures, maps, unmaps, attempts;
	unsigned int starts, stops, inits, resets, post_resets, teardowns, cleanups, domains,
		frees;
	unsigned int fail_unmap;
	uint64_t offset, tx_tail;
	int stop_error, start_error, irq_enable_error, post_reset_error;
	bool attached, registered, bad_io;
	stmmac_hw_ops hw;
	stmmac_platform_data platform;
	struct stmmac_desc_ops invalid_descs;
	const struct stmmac_desc_ops *base_descs;
	struct stmmac_desc_ops trace_descs;
	uint32_t published, readback, decoded_before, decoded_after;
	unsigned int published_index, decoded_index;
	struct stmmac_rx_status decoded;
	bool producer_active;
	net_packet_handler handler;
	uint8_t expected_rx[STMMAC_BUFFER_SIZE];
	size_t expected_length;
	unsigned int received, rx_bad, rx_kicks;
	dma_addr_t rx_tail;
	task *link_task, *stop_task;
	unsigned int link_ready, link_release;
};

bool stmmac_test_check(struct stmmac_test *test, bool success,
		       const char *message);
void stmmac_test_descriptor_configure(struct stmmac_test *test);
int stmmac_test_descriptor_invalid(struct stmmac_test *test,
				   struct stmmac_resources *resources);
int stmmac_test_descriptors(struct stmmac_test *test);

#define mac_require(condition, message)                             \
	do {                                                        \
		if (!stmmac_test_check(test, condition, message)) { \
			r = EIO;                                    \
			goto out;                                   \
		}                                                   \
	} while (0)
#endif
