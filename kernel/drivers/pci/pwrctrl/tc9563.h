/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PCI_PWRCTRL_TC9563_H
#define PCI_PWRCTRL_TC9563_H

#include <assert.h>
#include <kernel/core/fdt.h>
#include <kernel/core/of.h>
#include <kernel/core/driver.h>
#include <kernel/pci/pwrctrl.h>
#include <kernel/connections/gpio.h>
#include <kernel/connections/i2c.h>
#include <kernel/power/regulator.h>
#include <kernel/task/sync.h>

enum tc9563_port {
	TC9563_USP, TC9563_DSP1, TC9563_DSP2, TC9563_DSP3, TC9563_ETH,
	TC9563_PORTS,
};

#define TC9563_SUPPLIES 6U
#define TC9563_CFG_L0S 1U
#define TC9563_CFG_L1 2U
#define TC9563_CFG_AMP 4U
#define TC9563_CFG_NFTS 8U
#define TC9563_CFG_DFE 16U

struct tc9563_cfg {
	uint32_t present, l0s, l1, amp;
	uint8_t nfts[2];
	bool no_dfe, disabled;
};

struct tc9563_plan {
	fdt tree;
	int target, control, adapter, reset_node;
	int nodes[TC9563_PORTS], supply_nodes[TC9563_SUPPLIES];
	struct tc9563_cfg cfg[TC9563_PORTS];
	uint32_t rc_index;
	int reset_provider;
	unsigned int reset_args_count;
	uint32_t reset_args[OF_MAX_PHANDLE_ARGS];
	uint16_t address;
	unsigned int port_mask, function_mask, available_functions;
	bool legacy, owns_supplies, has_reset, axi_half;
};

struct tc9563_control {
	device *dev;
	struct tc9563_plan plan;
	pci_pwrctrl_provider *provider;
	regulator *supplies[TC9563_SUPPLIES];
	gpio_desc *reset;
	i2c_remote_connection *remote;
	i2c_device direct;
	mutex lock;
	bool votes[TC9563_SUPPLIES];
	bool initialized, resources, attempted, powered;
	bool reset_requested, reset_direction, reset_asserted;
};

int tc9563_parse(const of_node *target, struct tc9563_plan *plan);
void tc9563_encode_write(uint8_t message[7], uint32_t address, uint32_t value);
int tc9563_write(struct tc9563_control *control, uint32_t address, uint32_t value);
int tc9563_read(struct tc9563_control *control, uint32_t address, uint32_t *value);
extern const pci_pwrctrl_driver tc9563_pwrctrl_driver;

#endif
