/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Clock topology mechanically kept in sync with Linux clk-rk3399.c. */
#ifndef KERNEL_DRIVERS_SOC_CLOCK_ROCKCHIP_RK3399_DATA_PLL_PARENTS_CORE_CLOCKS_H
#define KERNEL_DRIVERS_SOC_CLOCK_ROCKCHIP_RK3399_DATA_PLL_PARENTS_CORE_CLOCKS_H

#include "../rockchip.h"
#include "../rk3399-cru.h"

#define RK3399_PLL_CON(x)             RK2928_PLL_CON(x)
#define RK3399_CLKSEL_CON(x)          ((x)*0x4+0x100)
#define RK3399_CLKGATE_CON(x)         ((x)*0x4+0x300)
#define RK3399_SOFTRST_CON(x)         ((x)*0x4+0x400)
#define RK3399_SDMMC_CON0             0x580
#define RK3399_SDMMC_CON1             0x584
#define RK3399_SDIO_CON0              0x588
#define RK3399_SDIO_CON1              0x58c
#define RK3399_PMU_PLL_CON(x)         RK2928_PLL_CON(x)
#define RK3399_PMU_CLKSEL_CON(x)      ((x)*0x4+0x80)
#define RK3399_PMU_CLKGATE_CON(x)     ((x)*0x4+0x100)
#define RK3399_PMU_SOFTRST_CON(x)     ((x)*0x4+0x110)

#define COMPOSITE_NOGATE(_id,cname,pnames,f,mo,ms,mw,mf,ds,dw,df) { \
	.id=(_id),\
	.branch_type=branch_composite,\
	.name=(cname),\
	.parent_names=(pnames),\
	.num_parents=ARRAY_SIZE(pnames),\
	.flags=(f),\
	.muxdiv_offset=(mo),\
	.mux_shift=(ms),\
	.mux_width=(mw),\
	.mux_flags=(mf),\
	.div_offset=-1,\
	.div_shift=(ds),\
	.div_width=(dw),\
	.div_flags=(df),\
	.gate_offset=-1 \
}

#define COMPOSITE_FRAC(_id,cname,pname,f,mo,df,go,gs,gf) { \
	.id=(_id),\
	.branch_type=branch_fraction_divider,\
	.name=(cname),\
	.parent_names=(const char*[]){(pname)},\
	.num_parents=1,\
	.flags=(f),\
	.muxdiv_offset=(mo),\
	.div_offset=-1,\
	.div_shift=16,\
	.div_width=16,\
	.div_flags=(df),\
	.gate_offset=(go),\
	.gate_shift=(gs),\
	.gate_flags=(gf) \
}

#define COMPOSITE_FRACMUX_NOGATE(_id,cname,pname,f,mo,df,ch) { \
	.id=(_id),\
	.branch_type=branch_fraction_divider,\
	.name=(cname),\
	.parent_names=(const char*[]){(pname)},\
	.num_parents=1,\
	.flags=(f),\
	.muxdiv_offset=(mo),\
	.div_offset=-1,\
	.div_shift=16,\
	.div_width=16,\
	.div_flags=(df),\
	.gate_offset=-1,\
	.child=(ch) \
}

/* DDR rates are firmware-owned; expose the live mux/divider read-only. */
#define COMPOSITE_DDRCLK(_id,cname,pnames,f,mo,ms,mw,ds,dw,df) { \
	.id=(_id),\
	.branch_type=branch_composite,\
	.name=(cname),\
	.parent_names=(pnames),\
	.num_parents=ARRAY_SIZE(pnames),\
	.flags=(f),\
	.muxdiv_offset=(mo),\
	.mux_shift=(ms),\
	.mux_width=(mw),\
	.mux_flags=CLK_MUX_READ_ONLY,\
	.div_offset=-1,\
	.div_shift=(ds),\
	.div_width=(dw),\
	.div_flags=CLK_DIVIDER_READ_ONLY,\
	.gate_offset=-1 \
}

/* Secure-GRF gates cannot be controlled by the non-secure clock driver. */
#define SGRF_GATE(_id,cname,pname) FACTOR(_id,cname,pname,0,1,1)

enum rk3399_plls {
	lpll, bpll, dpll, cpll, gpll, npll, vpll,
};

enum rk3399_pmu_plls {
	ppll,
};

static struct rockchip_pll_rate_table rk3399_pll_rates[] = {
	/* _mhz, _refdiv, _fbdiv, _postdiv1, _postdiv2, _dsmpd, _frac */
	RK3036_PLL_RATE(2208000000, 1, 92, 1, 1, 1, 0),
	RK3036_PLL_RATE(2184000000, 1, 91, 1, 1, 1, 0),
	RK3036_PLL_RATE(2160000000, 1, 90, 1, 1, 1, 0),
	RK3036_PLL_RATE(2136000000, 1, 89, 1, 1, 1, 0),
	RK3036_PLL_RATE(2112000000, 1, 88, 1, 1, 1, 0),
	RK3036_PLL_RATE(2088000000, 1, 87, 1, 1, 1, 0),
	RK3036_PLL_RATE(2064000000, 1, 86, 1, 1, 1, 0),
	RK3036_PLL_RATE(2040000000, 1, 85, 1, 1, 1, 0),
	RK3036_PLL_RATE(2016000000, 1, 84, 1, 1, 1, 0),
	RK3036_PLL_RATE(1992000000, 1, 83, 1, 1, 1, 0),
	RK3036_PLL_RATE(1968000000, 1, 82, 1, 1, 1, 0),
	RK3036_PLL_RATE(1944000000, 1, 81, 1, 1, 1, 0),
	RK3036_PLL_RATE(1920000000, 1, 80, 1, 1, 1, 0),
	RK3036_PLL_RATE(1896000000, 1, 79, 1, 1, 1, 0),
	RK3036_PLL_RATE(1872000000, 1, 78, 1, 1, 1, 0),
	RK3036_PLL_RATE(1848000000, 1, 77, 1, 1, 1, 0),
	RK3036_PLL_RATE(1824000000, 1, 76, 1, 1, 1, 0),
	RK3036_PLL_RATE(1800000000, 1, 75, 1, 1, 1, 0),
	RK3036_PLL_RATE(1776000000, 1, 74, 1, 1, 1, 0),
	RK3036_PLL_RATE(1752000000, 1, 73, 1, 1, 1, 0),
	RK3036_PLL_RATE(1728000000, 1, 72, 1, 1, 1, 0),
	RK3036_PLL_RATE(1704000000, 1, 71, 1, 1, 1, 0),
	RK3036_PLL_RATE(1680000000, 1, 70, 1, 1, 1, 0),
	RK3036_PLL_RATE(1656000000, 1, 69, 1, 1, 1, 0),
	RK3036_PLL_RATE(1632000000, 1, 68, 1, 1, 1, 0),
	RK3036_PLL_RATE(1608000000, 1, 67, 1, 1, 1, 0),
	RK3036_PLL_RATE(1600000000, 3, 200, 1, 1, 1, 0),
	RK3036_PLL_RATE(1584000000, 1, 66, 1, 1, 1, 0),
	RK3036_PLL_RATE(1560000000, 1, 65, 1, 1, 1, 0),
	RK3036_PLL_RATE(1536000000, 1, 64, 1, 1, 1, 0),
	RK3036_PLL_RATE(1512000000, 1, 63, 1, 1, 1, 0),
	RK3036_PLL_RATE(1488000000, 1, 62, 1, 1, 1, 0),
	RK3036_PLL_RATE(1464000000, 1, 61, 1, 1, 1, 0),
	RK3036_PLL_RATE(1440000000, 1, 60, 1, 1, 1, 0),
	RK3036_PLL_RATE(1416000000, 1, 59, 1, 1, 1, 0),
	RK3036_PLL_RATE(1392000000, 1, 58, 1, 1, 1, 0),
	RK3036_PLL_RATE(1368000000, 1, 57, 1, 1, 1, 0),
	RK3036_PLL_RATE(1344000000, 1, 56, 1, 1, 1, 0),
	RK3036_PLL_RATE(1320000000, 1, 55, 1, 1, 1, 0),
	RK3036_PLL_RATE(1296000000, 1, 54, 1, 1, 1, 0),
	RK3036_PLL_RATE(1272000000, 1, 53, 1, 1, 1, 0),
	RK3036_PLL_RATE(1248000000, 1, 52, 1, 1, 1, 0),
	RK3036_PLL_RATE(1200000000, 1, 50, 1, 1, 1, 0),
	RK3036_PLL_RATE(1188000000, 2, 99, 1, 1, 1, 0),
	RK3036_PLL_RATE(1104000000, 1, 46, 1, 1, 1, 0),
	RK3036_PLL_RATE(1100000000, 12, 550, 1, 1, 1, 0),
	RK3036_PLL_RATE(1008000000, 1, 84, 2, 1, 1, 0),
	RK3036_PLL_RATE(1000000000, 1, 125, 3, 1, 1, 0),
	RK3036_PLL_RATE( 984000000, 1, 82, 2, 1, 1, 0),
	RK3036_PLL_RATE( 960000000, 1, 80, 2, 1, 1, 0),
	RK3036_PLL_RATE( 936000000, 1, 78, 2, 1, 1, 0),
	RK3036_PLL_RATE( 912000000, 1, 76, 2, 1, 1, 0),
	RK3036_PLL_RATE( 900000000, 4, 300, 2, 1, 1, 0),
	RK3036_PLL_RATE( 888000000, 1, 74, 2, 1, 1, 0),
	RK3036_PLL_RATE( 864000000, 1, 72, 2, 1, 1, 0),
	RK3036_PLL_RATE( 840000000, 1, 70, 2, 1, 1, 0),
	RK3036_PLL_RATE( 816000000, 1, 68, 2, 1, 1, 0),
	RK3036_PLL_RATE( 800000000, 1, 100, 3, 1, 1, 0),
	RK3036_PLL_RATE( 700000000, 6, 350, 2, 1, 1, 0),
	RK3036_PLL_RATE( 696000000, 1, 58, 2, 1, 1, 0),
	RK3036_PLL_RATE( 676000000, 3, 169, 2, 1, 1, 0),
	RK3036_PLL_RATE( 600000000, 1, 75, 3, 1, 1, 0),
	RK3036_PLL_RATE( 594000000, 1, 99, 4, 1, 1, 0),
	RK3036_PLL_RATE( 533250000, 8, 711, 4, 1, 1, 0),
	RK3036_PLL_RATE( 504000000, 1, 63, 3, 1, 1, 0),
	RK3036_PLL_RATE( 500000000, 6, 250, 2, 1, 1, 0),
	RK3036_PLL_RATE( 408000000, 1, 68, 2, 2, 1, 0),
	RK3036_PLL_RATE( 312000000, 1, 52, 2, 2, 1, 0),
	RK3036_PLL_RATE( 297000000, 1, 99, 4, 2, 1, 0),
	RK3036_PLL_RATE( 216000000, 1, 72, 4, 2, 1, 0),
	RK3036_PLL_RATE( 148500000, 1, 99, 4, 4, 1, 0),
	RK3036_PLL_RATE( 106500000, 1, 71, 4, 4, 1, 0),
	RK3036_PLL_RATE(  96000000, 1, 64, 4, 4, 1, 0),
	RK3036_PLL_RATE(  74250000, 2, 99, 4, 4, 1, 0),
	RK3036_PLL_RATE(  65000000, 1, 65, 6, 4, 1, 0),
	RK3036_PLL_RATE(  54000000, 1, 54, 6, 4, 1, 0),
	RK3036_PLL_RATE(  27000000, 1, 27, 6, 4, 1, 0),
	{ /* sentinel */ },
};

/* CRU parents */
PNAME(mux_pll_p)={"xin24m","xin32k"};
PNAME(mux_armclkl_p)={"clk_core_l_lpll_src","clk_core_l_bpll_src","clk_core_l_dpll_src","clk_core_l_gpll_src"};
PNAME(mux_armclkb_p)={"clk_core_b_lpll_src","clk_core_b_bpll_src","clk_core_b_dpll_src","clk_core_b_gpll_src"};
PNAME(mux_ddrclk_p)={"clk_ddrc_lpll_src","clk_ddrc_bpll_src","clk_ddrc_dpll_src","clk_ddrc_gpll_src"};
PNAME(mux_aclk_cci_p)={"cpll_aclk_cci_src","gpll_aclk_cci_src","npll_aclk_cci_src","vpll_aclk_cci_src"};
PNAME(mux_cci_trace_p)={"cpll_cci_trace","gpll_cci_trace"};
PNAME(mux_cs_p)={"cpll_cs","gpll_cs","npll_cs"};
PNAME(mux_aclk_perihp_p)={"cpll_aclk_perihp_src","gpll_aclk_perihp_src"};
PNAME(mux_pll_src_cpll_gpll_p)={"cpll","gpll"};
PNAME(mux_pll_src_cpll_gpll_npll_p)={"cpll","gpll","npll"};
PNAME(mux_pll_src_cpll_gpll_ppll_p)={"cpll","gpll","ppll"};
PNAME(mux_pll_src_cpll_gpll_upll_p)={"cpll","gpll","upll"};
PNAME(mux_pll_src_npll_cpll_gpll_p)={"npll","cpll","gpll"};
PNAME(mux_pll_src_cpll_gpll_npll_ppll_p)={"cpll","gpll","npll","ppll"};
PNAME(mux_pll_src_cpll_gpll_npll_24m_p)={"cpll","gpll","npll","xin24m"};
PNAME(mux_pll_src_cpll_gpll_npll_usbphy480m_p)={"cpll","gpll","npll","clk_usbphy_480m"};
PNAME(mux_pll_src_ppll_cpll_gpll_npll_p)={"ppll","cpll","gpll","npll","upll"};
PNAME(mux_pll_src_cpll_gpll_npll_upll_24m_p)={"cpll","gpll","npll","upll","xin24m"};
PNAME(mux_pll_src_cpll_gpll_npll_ppll_upll_24m_p)={"cpll","gpll","npll","ppll","upll","xin24m"};
PNAME(mux_pll_src_vpll_cpll_gpll_p)={"vpll","cpll","gpll"};
PNAME(mux_pll_src_vpll_cpll_gpll_npll_p)={"vpll","cpll","gpll","npll"};
PNAME(mux_pll_src_vpll_cpll_gpll_24m_p)={"vpll","cpll","gpll","xin24m"};
PNAME(mux_dclk_vop0_p)={"dclk_vop0_div","dclk_vop0_frac"};
PNAME(mux_dclk_vop1_p)={"dclk_vop1_div","dclk_vop1_frac"};
PNAME(mux_clk_cif_p)={"clk_cifout_src","xin24m"};
PNAME(mux_pll_src_24m_usbphy480m_p)={"xin24m","clk_usbphy_480m"};
PNAME(mux_pll_src_24m_pciephy_p)={"xin24m","clk_pciephy_ref100m"};
PNAME(mux_pll_src_24m_32k_cpll_gpll_p)={"xin24m","xin32k","cpll","gpll"};
PNAME(mux_pciecore_cru_phy_p)={"clk_pcie_core_cru","clk_pcie_core_phy"};
PNAME(mux_aclk_emmc_p)={"cpll_aclk_emmc_src","gpll_aclk_emmc_src"};
PNAME(mux_aclk_perilp0_p)={"cpll_aclk_perilp0_src","gpll_aclk_perilp0_src"};
PNAME(mux_fclk_cm0s_p)={"cpll_fclk_cm0s_src","gpll_fclk_cm0s_src"};
PNAME(mux_hclk_perilp1_p)={"cpll_hclk_perilp1_src","gpll_hclk_perilp1_src"};
PNAME(mux_clk_testout1_p)={"clk_testout1_pll_src","xin24m"};
PNAME(mux_clk_testout2_p)={"clk_testout2_pll_src","xin24m"};
PNAME(mux_usbphy_480m_p)={"clk_usbphy0_480m_src","clk_usbphy1_480m_src"};
PNAME(mux_aclk_gmac_p)={"cpll_aclk_gmac_src","gpll_aclk_gmac_src"};
PNAME(mux_rmii_p)={"clk_gmac","clkin_gmac"};
PNAME(mux_spdif_p)={"clk_spdif_div","clk_spdif_frac","clkin_i2s","xin12m"};
PNAME(mux_i2s0_p)={"clk_i2s0_div","clk_i2s0_frac","clkin_i2s","xin12m"};
PNAME(mux_i2s1_p)={"clk_i2s1_div","clk_i2s1_frac","clkin_i2s","xin12m"};
PNAME(mux_i2s2_p)={"clk_i2s2_div","clk_i2s2_frac","clkin_i2s","xin12m"};
PNAME(mux_i2sch_p)={"clk_i2s0","clk_i2s1","clk_i2s2"};
PNAME(mux_i2sout_p)={"clk_i2sout_src","xin12m"};
PNAME(mux_uart0_p)={"clk_uart0_div","clk_uart0_frac","xin24m"};
PNAME(mux_uart1_p)={"clk_uart1_div","clk_uart1_frac","xin24m"};
PNAME(mux_uart2_p)={"clk_uart2_div","clk_uart2_frac","xin24m"};
PNAME(mux_uart3_p)={"clk_uart3_div","clk_uart3_frac","xin24m"};

/* PMU CRU parents */
PNAME(mux_ppll_24m_p)={"ppll","xin24m"};
PNAME(mux_24m_ppll_p)={"xin24m","ppll"};
PNAME(mux_fclk_cm0s_pmu_ppll_p)={"fclk_cm0s_pmu_ppll_src","xin24m"};
PNAME(mux_wifi_pmu_p)={"clk_wifi_div","clk_wifi_frac"};
PNAME(mux_uart4_pmu_p)={"clk_uart4_div","clk_uart4_frac","xin24m"};
PNAME(mux_clk_testout2_2io_p)={"clk_testout2","clk_32k_suspend_pmu"};

static struct rockchip_pll_clock rk3399_pll_clks[] __initdata = {
	[lpll]=PLL(pll_rk3399,PLL_APLLL,"lpll",mux_pll_p,0,RK3399_PLL_CON(0),RK3399_PLL_CON(3),8,31,0,rk3399_pll_rates),
	[bpll]=PLL(pll_rk3399,PLL_APLLB,"bpll",mux_pll_p,0,RK3399_PLL_CON(8),RK3399_PLL_CON(11),8,31,0,rk3399_pll_rates),
	[dpll]=PLL(pll_rk3399,PLL_DPLL,"dpll",mux_pll_p,0,RK3399_PLL_CON(16),RK3399_PLL_CON(19),8,31,0,NULL),
	[cpll]=PLL(pll_rk3399,PLL_CPLL,"cpll",mux_pll_p,0,RK3399_PLL_CON(24),RK3399_PLL_CON(27),8,31,ROCKCHIP_PLL_SYNC_RATE,rk3399_pll_rates),
	[gpll]=PLL(pll_rk3399,PLL_GPLL,"gpll",mux_pll_p,0,RK3399_PLL_CON(32),RK3399_PLL_CON(35),8,31,ROCKCHIP_PLL_SYNC_RATE,rk3399_pll_rates),
	[npll]=PLL(pll_rk3399,PLL_NPLL,"npll",mux_pll_p,0,RK3399_PLL_CON(40),RK3399_PLL_CON(43),8,31,ROCKCHIP_PLL_SYNC_RATE,rk3399_pll_rates),
	[vpll]=PLL(pll_rk3399,PLL_VPLL,"vpll",mux_pll_p,0,RK3399_PLL_CON(48),RK3399_PLL_CON(51),8,31,ROCKCHIP_PLL_SYNC_RATE,rk3399_pll_rates),
};

static struct rockchip_pll_clock rk3399_pmu_pll_clks[] __initdata = {
	[ppll]=PLL(pll_rk3399,PLL_PPLL,"ppll",mux_pll_p,0,RK3399_PMU_PLL_CON(0),RK3399_PMU_PLL_CON(3),8,31,ROCKCHIP_PLL_SYNC_RATE,rk3399_pll_rates),
};

#define MFLAGS CLK_MUX_HIWORD_MASK
#define DFLAGS CLK_DIVIDER_HIWORD_MASK
#define GFLAGS (CLK_GATE_HIWORD_MASK | CLK_GATE_SET_TO_DISABLE)

static struct rockchip_clk_branch rk3399_spdif_fracmux __initdata =
	MUX(0, "clk_spdif_mux", mux_spdif_p, CLK_SET_RATE_PARENT,
			RK3399_CLKSEL_CON(32), 13, 2, MFLAGS);

static struct rockchip_clk_branch rk3399_i2s0_fracmux __initdata =
	MUX(0, "clk_i2s0_mux", mux_i2s0_p, CLK_SET_RATE_PARENT,
			RK3399_CLKSEL_CON(28), 8, 2, MFLAGS);

static struct rockchip_clk_branch rk3399_i2s1_fracmux __initdata =
	MUX(0, "clk_i2s1_mux", mux_i2s1_p, CLK_SET_RATE_PARENT,
			RK3399_CLKSEL_CON(29), 8, 2, MFLAGS);

static struct rockchip_clk_branch rk3399_i2s2_fracmux __initdata =
	MUX(0, "clk_i2s2_mux", mux_i2s2_p, CLK_SET_RATE_PARENT,
			RK3399_CLKSEL_CON(30), 8, 2, MFLAGS);

static struct rockchip_clk_branch rk3399_uart0_fracmux __initdata =
	MUX(SCLK_UART0, "clk_uart0", mux_uart0_p, CLK_SET_RATE_PARENT,
			RK3399_CLKSEL_CON(33), 8, 2, MFLAGS);

static struct rockchip_clk_branch rk3399_uart1_fracmux __initdata =
	MUX(SCLK_UART1, "clk_uart1", mux_uart1_p, CLK_SET_RATE_PARENT,
			RK3399_CLKSEL_CON(34), 8, 2, MFLAGS);

static struct rockchip_clk_branch rk3399_uart2_fracmux __initdata =
	MUX(SCLK_UART2, "clk_uart2", mux_uart2_p, CLK_SET_RATE_PARENT,
			RK3399_CLKSEL_CON(35), 8, 2, MFLAGS);

static struct rockchip_clk_branch rk3399_uart3_fracmux __initdata =
	MUX(SCLK_UART3, "clk_uart3", mux_uart3_p, CLK_SET_RATE_PARENT,
			RK3399_CLKSEL_CON(36), 8, 2, MFLAGS);

static struct rockchip_clk_branch rk3399_uart4_pmu_fracmux __initdata =
	MUX(SCLK_UART4_PMU, "clk_uart4_pmu", mux_uart4_pmu_p, CLK_SET_RATE_PARENT,
			RK3399_PMU_CLKSEL_CON(5), 8, 2, MFLAGS);

static struct rockchip_clk_branch rk3399_dclk_vop0_fracmux __initdata =
	MUX(DCLK_VOP0, "dclk_vop0", mux_dclk_vop0_p, CLK_SET_RATE_PARENT,
			RK3399_CLKSEL_CON(49), 11, 1, MFLAGS);

static struct rockchip_clk_branch rk3399_dclk_vop1_fracmux __initdata =
	MUX(DCLK_VOP1, "dclk_vop1", mux_dclk_vop1_p, CLK_SET_RATE_PARENT,
			RK3399_CLKSEL_CON(50), 11, 1, MFLAGS);

static struct rockchip_clk_branch rk3399_pmuclk_wifi_fracmux __initdata =
	MUX(SCLK_WIFI_PMU, "clk_wifi_pmu", mux_wifi_pmu_p, CLK_SET_RATE_PARENT,
			RK3399_PMU_CLKSEL_CON(1), 14, 1, MFLAGS);

static const struct rockchip_cpuclk_reg_data rk3399_cpuclkl_data = {
	.core_reg[0] = RK3399_CLKSEL_CON(0),
	.div_core_shift[0] = 0,
	.div_core_mask[0] = 0x1f,
	.num_cores = 1,
	.mux_core_alt = 3,
	.mux_core_main = 0,
	.mux_core_shift = 6,
	.mux_core_mask = 0x3,
};

static const struct rockchip_cpuclk_reg_data rk3399_cpuclkb_data = {
	.core_reg[0] = RK3399_CLKSEL_CON(2),
	.div_core_shift[0] = 0,
	.div_core_mask[0] = 0x1f,
	.num_cores = 1,
	.mux_core_alt = 3,
	.mux_core_main = 1,
	.mux_core_shift = 6,
	.mux_core_mask = 0x3,
};

#define RK3399_DIV_ACLKM_MASK 0x1f
#define RK3399_DIV_ACLKM_SHIFT 8
#define RK3399_DIV_ATCLK_MASK 0x1f
#define RK3399_DIV_ATCLK_SHIFT 0
#define RK3399_DIV_PCLK_DBG_MASK 0x1f
#define RK3399_DIV_PCLK_DBG_SHIFT 8

#define RK3399_CLKSEL0(_offs, _aclkm) \
	{ \
		.reg = RK3399_CLKSEL_CON(0 + _offs), \
		.val = HIWORD_UPDATE(_aclkm, RK3399_DIV_ACLKM_MASK, \
				RK3399_DIV_ACLKM_SHIFT), \
	}
#define RK3399_CLKSEL1(_offs, _atclk, _pdbg) \
	{ \
		.reg = RK3399_CLKSEL_CON(1 + _offs), \
		.val = HIWORD_UPDATE(_atclk, RK3399_DIV_ATCLK_MASK, \
				RK3399_DIV_ATCLK_SHIFT) | \
		HIWORD_UPDATE(_pdbg, RK3399_DIV_PCLK_DBG_MASK, \
				RK3399_DIV_PCLK_DBG_SHIFT), \
	}

/* cluster_l: aclkm in clksel0, rest in clksel1 */
#define RK3399_CPUCLKL_RATE(_prate, _aclkm, _atclk, _pdbg) \
	{ \
		.prate = _prate##U, \
		.divs = { \
			RK3399_CLKSEL0(0, _aclkm), \
			RK3399_CLKSEL1(0, _atclk, _pdbg), \
		}, \
	}

/* cluster_b: aclkm in clksel2, rest in clksel3 */
#define RK3399_CPUCLKB_RATE(_prate, _aclkm, _atclk, _pdbg) \
	{ \
		.prate = _prate##U, \
		.divs = { \
			RK3399_CLKSEL0(2, _aclkm), \
			RK3399_CLKSEL1(2, _atclk, _pdbg), \
		}, \
	}

static struct rockchip_cpuclk_rate_table rk3399_cpuclkl_rates[] __initdata = {
	RK3399_CPUCLKL_RATE(1800000000, 1, 8, 8),
	RK3399_CPUCLKL_RATE(1704000000, 1, 8, 8),
	RK3399_CPUCLKL_RATE(1608000000, 1, 7, 7),
	RK3399_CPUCLKL_RATE(1512000000, 1, 7, 7),
	RK3399_CPUCLKL_RATE(1488000000, 1, 6, 6),
	RK3399_CPUCLKL_RATE(1416000000, 1, 6, 6),
	RK3399_CPUCLKL_RATE(1200000000, 1, 5, 5),
	RK3399_CPUCLKL_RATE(1008000000, 1, 5, 5),
	RK3399_CPUCLKL_RATE( 816000000, 1, 4, 4),
	RK3399_CPUCLKL_RATE( 696000000, 1, 3, 3),
	RK3399_CPUCLKL_RATE( 600000000, 1, 3, 3),
	RK3399_CPUCLKL_RATE( 408000000, 1, 2, 2),
	RK3399_CPUCLKL_RATE( 312000000, 1, 1, 1),
	RK3399_CPUCLKL_RATE( 216000000, 1, 1, 1),
	RK3399_CPUCLKL_RATE(  96000000, 1, 1, 1),
};

static struct rockchip_cpuclk_rate_table rk3399_cpuclkb_rates[] __initdata = {
	RK3399_CPUCLKB_RATE(2208000000, 1, 11, 11),
	RK3399_CPUCLKB_RATE(2184000000, 1, 11, 11),
	RK3399_CPUCLKB_RATE(2088000000, 1, 10, 10),
	RK3399_CPUCLKB_RATE(2040000000, 1, 10, 10),
	RK3399_CPUCLKB_RATE(2016000000, 1, 9, 9),
	RK3399_CPUCLKB_RATE(1992000000, 1, 9, 9),
	RK3399_CPUCLKB_RATE(1896000000, 1, 9, 9),
	RK3399_CPUCLKB_RATE(1800000000, 1, 8, 8),
	RK3399_CPUCLKB_RATE(1704000000, 1, 8, 8),
	RK3399_CPUCLKB_RATE(1608000000, 1, 7, 7),
	RK3399_CPUCLKB_RATE(1512000000, 1, 7, 7),
	RK3399_CPUCLKB_RATE(1488000000, 1, 6, 6),
	RK3399_CPUCLKB_RATE(1416000000, 1, 6, 6),
	RK3399_CPUCLKB_RATE(1200000000, 1, 5, 5),
	RK3399_CPUCLKB_RATE(1008000000, 1, 5, 5),
	RK3399_CPUCLKB_RATE( 816000000, 1, 4, 4),
	RK3399_CPUCLKB_RATE( 696000000, 1, 3, 3),
	RK3399_CPUCLKB_RATE( 600000000, 1, 3, 3),
	RK3399_CPUCLKB_RATE( 408000000, 1, 2, 2),
	RK3399_CPUCLKB_RATE( 312000000, 1, 1, 1),
	RK3399_CPUCLKB_RATE( 216000000, 1, 1, 1),
	RK3399_CPUCLKB_RATE(  96000000, 1, 1, 1),
};

static struct rockchip_clk_branch rk3399_clk_branches[] __initdata = {
	/*
	* CRU Clock-Architecture
	*/

	/* usbphy */
	GATE(SCLK_USB2PHY0_REF, "clk_usb2phy0_ref", "xin24m", CLK_IGNORE_UNUSED,
			RK3399_CLKGATE_CON(6), 5, GFLAGS),
	GATE(SCLK_USB2PHY1_REF, "clk_usb2phy1_ref", "xin24m", CLK_IGNORE_UNUSED,
			RK3399_CLKGATE_CON(6), 6, GFLAGS),
};

#endif
