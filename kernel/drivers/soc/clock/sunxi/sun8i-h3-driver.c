/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "sun8i-h3.h"

static int h3_ccu_init(sunxi_ccu_data*d){
	uint32_t value=mmio_read32((void*)(d->base+0x008));
	value&=~(UINT32_C(0xf)<<16);
	mmio_write32((void*)(d->base+0x008),value);
	return 0;
}

static const sunxi_ccu_rate_switch h3_rate_switches[]={
	{
		.clock_id=CLK_PLL_CPUX,
		.mux_id=CLK_CPUX,
		.safe_parent=1,
	},
};

static const sunxi_ccu_soc h3_soc={
	.clocks=h3_clocks,
	.clock_count=CLK_NUMBER_H3,
	.resets=h3_resets,
	.reset_count=RST_NUMBER_H3,
	.external_names={"hosc","losc"},
	.external_count=2,
	.reg_size=0x400,
	.rate_switches=h3_rate_switches,
	.rate_switch_count=ARRAY_SIZE(h3_rate_switches),
	.init=h3_ccu_init,
};

static const sunxi_ccu_soc h5_soc={
	.clocks=h3_clocks,
	.clock_overrides=h5_clock_overrides,
	.clock_count=CLK_NUMBER_H5,
	.clock_exported=h5_clock_exported,
	.resets=h3_resets,
	.reset_count=RST_NUMBER_H5,
	.external_names={"hosc","losc"},
	.external_count=2,
	.reg_size=0x400,
	.rate_switches=h3_rate_switches,
	.rate_switch_count=ARRAY_SIZE(h3_rate_switches),
	.init=h3_ccu_init,
};

static int h3_ccu_probe(device*dev){
	const sunxi_ccu_soc*soc=dev&&dev->of.match?dev->of.match->data:NULL;
	if(soc)return sunxi_ccu_probe(dev,soc);
	return ENODEV;
}

static const of_match h3_ccu_matches[]={
	{"allwinner,sun8i-h3-ccu",&h3_soc},
	{"allwinner,sun50i-h5-ccu",&h5_soc},
	{NULL,NULL},
};

static driver h3_ccu_driver={
	.id="sun8i-h3-ccu",
	.name="Allwinner H3/H5 CCU",
	.type=DRIVER_CLOCK,
	.data_size=sizeof(sunxi_ccu_data),
	.probe=h3_ccu_probe,
	.remove=sunxi_ccu_remove,
	.of=(of_match*)h3_ccu_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(h3_ccu_driver);
