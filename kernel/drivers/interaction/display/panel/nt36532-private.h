/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef DISPLAY_PANEL_NT36532_PRIVATE_H
#define DISPLAY_PANEL_NT36532_PRIVATE_H

#include <kernel/connections/gpio.h>
#include <kernel/interaction/display/display.h>
#include <kernel/power/regulator.h>

typedef struct nt36532 nt36532;

typedef struct nt36532_desc {
	const char *name;
	uint8_t esd_threshold;
	int (*vendor_init)(nt36532 *ctx);
	bool framerate_regs_swapped;
} nt36532_desc;

struct nt36532 {
	device *dev;
	const nt36532_desc *desc;
	display_panel panel;
	display_mipi_dsi_device dsi[2];
	display_dsc_config dsc;
	uint8_t pps[128];
	regulator *vddi;
	gpio_desc *reset_gpio;
	bool reset_requested;
	bool vddi_enabled;
};

extern const display_panel_ops nt36532_panel_ops;
extern const nt36532_desc nt36532_boe_desc;

#endif
