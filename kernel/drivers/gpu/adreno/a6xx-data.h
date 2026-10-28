/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_GPU_ADRENO_A6XX_DATA_H
#define KERNEL_DRIVERS_GPU_ADRENO_A6XX_DATA_H

/* Linux a6xx_catalog.c, with clock gating and preemption disabled. */
#define P(r,n) (BIT(31)|((n)<<18)|(r))
#define R(r,n) (((n)<<18)|(r))
static const uint32_t a630_protect[]={
	R(0x00000U,0x04ffU),R(0x00501U,0x0005U),R(0x0050bU,0x02f4U),
	P(0x0050eU,0U),P(0x00510U,0U),P(0x00534U,0U),P(0x00800U,0x0082U),
	P(0x008a0U,8U),P(0x008abU,0x24U),R(0x008deU,0xaeU),P(0x00900U,0x4dU),
	P(0x0098dU,0x272U),P(0x00e00U,1U),P(0x00e03U,0xcU),P(0x03c00U,0xc3U),
	R(0x03cc4U,0x1fffU),P(0x08630U,0x1cfU),P(0x08e00U,0U),P(0x08e08U,0U),
	P(0x08e50U,0x1fU),P(0x09624U,0x1dbU),P(0x09e70U,1U),P(0x09e78U,0x187U),
	P(0x0a630U,0x1cfU),P(0x0ae02U,0U),P(0x0ae50U,0x32fU),P(0x0b604U,0U),
	P(0x0be02U,1U),P(0x0be20U,0x17dfU),P(0x0f000U,0xbffU),R(0x0fc00U,0x1fffU),P(0x11c00U,0U),
};
#undef P
#undef R
/* Linux a6xx_gpu.c, followed by Mesa A630 static non-context state. */
static const adreno_reg a630_init[]={
	{0xf803U,0U},{0x842U,1U},{0xc01U,1U},{0x8601U,1U},{0x8e05U,1U},
	{0x9e01U,1U},{0xbe05U,1U},{0xa601U,1U},{0x9601U,1U},{0xe00U,1U},
	{0xae01U,1U},{0xb601U,1U},{0xf810U,1U},{0xaeU,0U},
	{0x10U,3U},{0x302aU,9U},{0x50bU,UINT32_MAX},{0xe18U,0x804U},{0xe17U,4U},
	{0x8c2U,0x010000c0U},{0x8c1U,0x8040362cU},{0x8c3U,128U},
	{0x9e00U,0x00180000U},{0x98dU,1U},{0x500U,1U},{0x8d0U,0U},
	{0x1fU,BIT(30)|0x1fffffU},{0xe19U,0x81U},
	{0x23b0eU,0xff000000U},{0x1f841U,BIT(5)},{0x1f840U,1U},
	{0x84fU,BIT(0)|BIT(1)|BIT(3)},
	{0x9804U,0x1fU},{0x9805U,1U},{0xa0f8U,1U},{0xb600U,0x00108000U},
	{0x8600U,0x880U},{0xae03U,0x1430U},{0xae00U,0U},{0xbe04U,0x80000U},
	{0x9600U,0U},{0xe12U,0x10000001U},{0x8e01U,1U},{0x8e04U,0x04100000U},
};
/* Downstream gpucc-sdm845.c v2 rate_max tables, with ARC level offset removed. */
static const adreno_freq_level a630_gx_levels[]={
	{180000U,48U},{257000U,64U},{342000U,128U},{414000U,192U},
	{520000U,256U},{596000U,320U},{675000U,384U},{710000U,416U},
};
static const adreno_freq_level a630_cx_levels[]={{200000U,48U},{500000U,128U}};
static const adreno_legacy_opp a630_gx_opp={
	.compatible="qcom,gfxcc-sdm845-v2",.property="qcom,gpu_cc_gx_gfx3d_clk_src-opp-handle",
	.levels=a630_gx_levels,.count=ARRAY_SIZE(a630_gx_levels),
};
static const adreno_legacy_opp a630_cx_opp={
	.compatible="qcom,gpucc-sdm845-v2",.property="qcom,gpu_cc_gmu_clk_src-opp-handle",
	.levels=a630_cx_levels,.count=ARRAY_SIZE(a630_cx_levels),
};
#endif
