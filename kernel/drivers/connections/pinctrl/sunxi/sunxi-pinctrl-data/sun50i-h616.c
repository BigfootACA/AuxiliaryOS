/* SPDX-License-Identifier: GPL-2.0-only */
/* Allwinner sun50i H616 pin controller data. */
#include"../sunxi-pinctrl/sunxi-pinctrl.h"

extern const uint8_t _binary_sun50i_h616_dtb_start[];
extern const uint8_t _binary_sun50i_h616_dtb_end[];

static sunxi_pinctrl_dt_storage sun50i_h616_dt_storage;

static bool sun50i_h616_dt_loaded;

static int sun50i_h616_dt_init(sunxi_soc_data*soc){
	const void*blob=_binary_sun50i_h616_dtb_start;
	size_t size=(size_t)(_binary_sun50i_h616_dtb_end-_binary_sun50i_h616_dtb_start);
	int r;
	if(sun50i_h616_dt_loaded)return 0;
	r=sunxi_pinctrl_dt_load(blob,size,soc,&sun50i_h616_dt_storage,"sunxi-pinctrl-dt");
	if(!r)sun50i_h616_dt_loaded=true;
	return r;
}

sunxi_soc_data sun50i_h616_data={
	.prepare=sun50i_h616_dt_init,
};

static const sunxi_mux_entry sun50i_h616_r_mux[]={
	{0U,0U,"gpio_in"},
	{0U,1U,"gpio_out"},
	{0U,2U,"s_rsb"},
	{0U,3U,"s_i2c"},
	{1U,0U,"gpio_in"},
	{1U,1U,"gpio_out"},
	{1U,2U,"s_rsb"},
	{1U,3U,"s_i2c"},
};

static const char*const sun50i_h616_r_functions[]={
	"gpio_in",
	"gpio_out",
	"s_rsb",
	"s_i2c",
};

static const uint32_t sun50i_h616_r_valid[]={
	0x00000003U,
};

#define SUNXI_SOC_COMMON(_prefix,_base) \
	.mux=_prefix##_mux, \
	.mux_count=ARRAY_SIZE(_prefix##_mux), \
	.functions=_prefix##_functions, \
	.function_count=ARRAY_SIZE(_prefix##_functions), \
	.valid=_prefix##_valid, \
	.banks=ARRAY_SIZE(_prefix##_valid), \
	.base_bank=(_base)

const sunxi_soc_data sun50i_h616_r_data={
	SUNXI_SOC_COMMON(sun50i_h616_r,11),
};
#undef SUNXI_SOC_COMMON
