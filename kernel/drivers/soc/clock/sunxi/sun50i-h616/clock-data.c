/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"h616-clock-data.h"

static const sunxi_ccu_rate_switch h616_rate_switches[]={
	{
		.clock_id=CLK_PLL_CPUX,
		.mux_id=CLK_CPUX,
		.safe_parent=4,
	},
	{
		.clock_id=CLK_PLL_GPU,
		.mux_id=CLK_GPU0,
		.safe_parent=1,
	},
};

void h616_init_clock_data(sunxi_ccu_soc*soc){
	if(!soc)return;
	soc->clocks=h616_core_clocks;
	soc->clock_overrides=h616_peripheral_clocks;
	soc->clock_count=CLK_NUMBER;
	soc->rate_switches=h616_rate_switches;
	soc->rate_switch_count=ARRAY_SIZE(h616_rate_switches);
}
