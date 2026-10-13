/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include"sun8i-thermal.h"

static const sun8i_ths_variant sun8i_a83t={
	.sensors=3,
	.offset=191668,
	.scale=705,
	.calc=ths_calc_linear,
};

static const sun8i_ths_variant sun8i_h3={
	.sensors=1,
	.has_mod_clock=true,
	.has_bus_clock_reset=true,
	.offset=217000,
	.scale=1211,
	.calc=ths_calc_linear,
};

static const sun8i_ths_variant sun8i_r40={
	.sensors=2,
	.has_mod_clock=true,
	.has_bus_clock_reset=true,
	.offset=251086,
	.scale=1130,
	.calc=ths_calc_linear,
};

static const sun8i_ths_variant sun50i_a64={
	.sensors=3,
	.has_mod_clock=true,
	.has_bus_clock_reset=true,
	.offset=260890,
	.scale=1170,
	.calc=ths_calc_linear,
};

static const sun8i_ths_variant sun50i_a100={
	.sensors=3,
	.new_layout=true,
	.has_bus_clock_reset=true,
	.offset=187744,
	.scale=672,
	.ft_deviation=8000,
	.calc=ths_calc_linear,
};

static const sun8i_ths_variant sun50i_h5={
	.sensors=2,
	.has_mod_clock=true,
	.has_bus_clock_reset=true,
	.calc=ths_calc_h5,
};

static const sun8i_ths_variant sun50i_h6={
	.sensors=2,
	.new_layout=true,
	.has_bus_clock_reset=true,
	.offset=187744,
	.scale=672,
	.ft_deviation=7000,
	.calc=ths_calc_linear,
};

static const sun8i_ths_variant sun20i_d1={
	.sensors=1,
	.new_layout=true,
	.has_bus_clock_reset=true,
	.offset=188552,
	.scale=673,
	.calc=ths_calc_linear,
};

static const sun8i_ths_variant sun50i_h616={
	.sensors=4,
	.new_layout=true,
	.has_bus_clock_reset=true,
	.needs_sram=true,
	.offset=263655,
	.scale=810,
	.ft_deviation=8000,
	.calc=ths_calc_linear,
};

static const of_match ths_matches[]={
	{"allwinner,sun8i-a83t-ths",&sun8i_a83t},
	{"allwinner,sun8i-h3-ths",&sun8i_h3},
	{"allwinner,sun8i-r40-ths",&sun8i_r40},
	{"allwinner,sun50i-a64-ths",&sun50i_a64},
	{"allwinner,sun50i-a100-ths",&sun50i_a100},
	{"allwinner,sun50i-h5-ths",&sun50i_h5},
	{"allwinner,sun50i-h6-ths",&sun50i_h6},
	{"allwinner,sun20i-d1-ths",&sun20i_d1},
	{"allwinner,sun50i-h616-ths",&sun50i_h616},
	{NULL,NULL},
};

static driver ths_driver={
	.id="sun8i-ths",
	.name="Allwinner thermal sensor",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(sun8i_ths),
	.probe=ths_probe,
	.remove=ths_remove,
	.of=(of_match*)ths_matches,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(ths_driver);
