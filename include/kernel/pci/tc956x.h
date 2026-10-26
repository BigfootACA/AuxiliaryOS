/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 RISCstar Solutions Corporation. */
#ifndef KERNEL_PCI_TC956X_H
#define KERNEL_PCI_TC956X_H

#include <kernel/pci/function.h>
#include <kernel/task/sync.h>
#include <kernel/core/regmap.h>
#include <kernel/core/irq.h>

typedef struct tc956x_function tc956x_function;
struct gpio_regmap;

/* Child-owned storage starts zero, must not be copied and survives cleanup failures. */
struct tc956x_child_lease {
	tc956x_function *function;
	pci_function_child *child;
};

#define TC956X_GPIO_BASE 0x1200U
#define TC956X_SFR_MIN_SIZE 0xf16cU
#define TC956X_BRIDGE_MIN_SIZE 0x880U
#define TC956X_SLV00_SRC_ADDR 0x0000001000000000ULL
#define TC956X_DMA_MASK 0x0000000fffffffffULL
#define TC956X_IRQ_VALID_MASK UINT32_C(0x013fffff)
#define TC956X_IRQ_SOURCES 23U

/* Exact typed child data; gpio is private state owned by the GPIO driver. */
struct tc956x_gpio_data {
	regmap *map;
	void *tree;
	int node;
	struct gpio_regmap *gpio;
	struct tc956x_child_lease lease;
};

struct tc956x_resources {
	device *dma_dev;
	regmap *sfr;
	size_t sfr_size;
	uint32_t msigen_offset;
	uint32_t emac_offset;
	uint32_t emac_ctl_offset;
	unsigned int msigen_irq;
	unsigned int msigen_nvec;
	irq_domain *msigen_domain;
	uint8_t rev_id;
	uint8_t mac_id;
};

enum tc956x_irq_source {
	TC956X_IRQ_LPI = 0,
	TC956X_IRQ_PMT = 1,
	TC956X_IRQ_EVENT = 2,
	TC956X_IRQ_TX0 = 3,
	TC956X_IRQ_RX0 = 11,
	TC956X_IRQ_XPCS = 19,
	TC956X_IRQ_PHY = 20,
	TC956X_IRQ_PFMAILBOX = 21,
	TC956X_IRQ_MSIREQ = 24,
	TC956X_IRQ_COUNT = 25,
};

enum tc956x_reset_id {
	MAC_RESET_MAC = 7,
	MAC_RESET_PMA = 30,
	MAC_RESET_XPCS = 31,
};

enum tc956x_clock_id {
	MAC_CLOCK_TX = 7,
	MAC_CLOCK_RX = 14,
	MAC_CLOCK_RMII = 15,
	MAC_CLOCK_125M = 29,
	MAC_CLOCK_312_5M = 30,
	MAC_CLOCK_ALL = 31,
};

enum tc956x_common_clock_id {
	COMMON_CLOCK_PLL = 24,
	COMMON_CLOCK_SGMII = 25,
	COMMON_CLOCK_REFCLK = 26,
};

extern const pci_function_driver tc956x_function_driver;
extern const pci_function_child_driver tc956x_gpio_driver;
extern const pci_function_child_driver tc956x_mac_driver;

/* External users retain a device_snapshot through lookup and resource use. */
int tc956x_function_get_ready(device *dev, tc956x_function **out);
void tc956x_function_put(tc956x_function *function);
/* Internal leases do not pin generic owner removal. Release after quiescence. */
int tc956x_child_acquire(device *dev, const pci_function_child_driver *driver,
			 struct tc956x_child_lease *lease);
void tc956x_child_release(struct tc956x_child_lease *lease);
/* Resource helpers accept an external reference or a held internal lease. */
const struct tc956x_resources *tc956x_function_resources(const tc956x_function *function);
/* Explicit bounds for future MAC/PCS windows; no assumed BAR layout size. */
int tc956x_sfr_window(const tc956x_function *function, uint32_t offset,
		       size_t length, void **out);
int tc956x_reset_clock_set(tc956x_function *function, bool reset,
			    bool reg0, bool set, uint8_t bit);
int tc956x_irq_status(const tc956x_function *function);

#endif
