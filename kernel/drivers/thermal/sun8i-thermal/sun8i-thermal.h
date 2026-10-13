/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_THERMAL_SUN8I_THERMAL_H
#define KERNEL_DRIVERS_THERMAL_SUN8I_THERMAL_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/core/regmap.h>
#include<kernel/sensors/thermal.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>

typedef struct sun8i_ths sun8i_ths;
typedef int(*sun8i_ths_calc)(sun8i_ths*ths,unsigned channel,uint32_t code);

typedef struct sun8i_ths_variant{
	uint8_t sensors;
	bool new_layout;
	bool has_mod_clock;
	bool has_bus_clock_reset;
	bool needs_sram;
	int offset;
	int scale;
	int ft_deviation;
	sun8i_ths_calc calc;
}sun8i_ths_variant;

struct sun8i_ths{
	device*dev;
	uint8_t*base;
	size_t length;
	const sun8i_ths_variant*variant;
	clk*bus_clock;
	clk*mod_clock;
	reset_control*reset;
	regmap*sram;
	thermal_device thermal;
	unsigned irq;
	uint32_t sram_saved;
	bool bus_clock_on;
	bool mod_clock_on;
	bool reset_deasserted;
	bool irq_registered;
	bool initialized;
	bool sram_changed;
};

extern int ths_calc_linear(sun8i_ths*ths,unsigned channel,uint32_t code);
extern int ths_calc_h5(sun8i_ths*ths,unsigned channel,uint32_t code);
extern int ths_probe(device*dev);
extern int ths_remove(device*dev);

#endif
