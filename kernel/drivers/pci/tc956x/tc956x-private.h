/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 RISCstar Solutions Corporation. */
#ifndef TC956X_PRIVATE_H
#define TC956X_PRIVATE_H

#include <kernel/pci/tc956x.h>
#include <kernel/core/spinlock.h>

#define TC956X_BAR_BRIDGE 0
#define TC956X_BAR_SFR 4
#define TC956X_NCID 0x0000
#define TC956X_NMODESTS 0x0004
#define TC956X_NBUSCTRL 0x1014
#define TC956X_CLKCTRL0 0x1004
#define TC956X_RSTCTRL0 0x1008
#define TC956X_CLKCTRL1 0x100c
#define TC956X_RSTCTRL1 0x1010
/*
 * Reset and clock control as the chip leaves power-on reset, read from it
 * before any write: the MCU clocked but held in reset, MSIGEN gated and in
 * reset. A secondary bus reset does not reach these registers.
 */
#define TC956X_CLKCTRL0_POWER_ON 0x00003201U
#define TC956X_RSTCTRL0_POWER_ON 0xc0050091U
#define TC956X_CLKCTRL1_POWER_ON 0x00000000U
#define TC956X_RSTCTRL1_POWER_ON 0xc0000080U
#define TC956X_TAMAP 0x800
#define TC956X_TAMAP_COUNT 4
#define TC956X_TAMAP_STRIDE 0x20
#define TC956X_TAMAP_SIZE 35
#define TC956X_ATR_IMPL BIT(0)
#define TC956X_MSIGEN(id) (0xf000U + (id) * 0x100U)
#define TC956X_MSI_OUT_EN 0x00
#define TC956X_MSI_MASK_SET 0x08
#define TC956X_EMAC(id) ((id) ? 0x48000U : 0x40000U)
#define TC956X_EMAC_CTL(id) ((id) ? 0x1074U : 0x1070U)
#define TC956X_RESET_MSIGEN 18
#define TC956X_CLOCK_MSIGEN 18

struct tc956x_chip;

struct tc956x_msigen {
	spinlock lock;
	irq_chip chip;
	irq_domain *domain;
	uint8_t *base;
	unsigned int parent_irq;
	unsigned int irq[TC956X_IRQ_COUNT];
	uint32_t mapped;
	int error;
	bool action, closing;
};

enum tc956x_function_state {
	TC956X_INITIALIZING,
	TC956X_READY,
	TC956X_DRAINING,
	TC956X_REMOVED,
	TC956X_RETIRED,
};

struct tc956x_function {
	pci_function_owner *owner;
	pci_dev *pci;
	device *dev;
	struct tc956x_chip *chip;
	struct tc956x_resources resources;
	struct tc956x_msigen msigen;
	uint8_t *sfr_base;
	pci_function_child *gpio_child;
	pci_function_child *mac_child;
	uint64_t old_dma_mask, old_coherent_mask;
	unsigned int users;
	unsigned int child_users;
	unsigned int msigen_cleanup_step;
	uint16_t old_command;
	enum tc956x_function_state state;
	bool command_owned;
	bool dma_mask_owned;
	bool msi_owned;
	bool msigen_owned;
	bool internal_lease;
	struct tc956x_function *next;
};

struct tc956x_chip {
	pci_bus *bus;
	unsigned int slot;
	struct tc956x_function *functions[2];
	uint8_t *bridge;
	regmap *reset_clock;
	unsigned int init_step, shutdown_step;
	bool common_dirty, tamap_dirty, msigen_live;
	bool draining, retired;
	struct tc956x_chip *next;
};

struct tc956x_device_data {
	struct tc956x_function *function;
};

int tc956x_msigen_initialize(struct tc956x_function *function);
int tc956x_msigen_remove(struct tc956x_function *function);

#endif
