/* SPDX-License-Identifier: GPL-2.0 */
/* Clock topology mechanically kept in sync with Linux clk-rk3568.c. */
#include "rk3568-clock-data.h"

#undef PNAME
#define PNAME(_name) const char*const _name[]

#define RK3568_GRF_SOC_STATUS0 0x580

enum rk3568_pmu_plls {
	ppll, hpll,
};

enum rk3568_plls {
	apll, dpll, gpll, cpll, npll, vpll,
};

static struct rockchip_pll_rate_table rk3568_pll_rates[] = {
	/* _mhz, _refdiv, _fbdiv, _postdiv1, _postdiv2, _dsmpd, _frac */
	RK3036_PLL_RATE(2208000000, 1, 92, 1, 1, 1, 0),
	RK3036_PLL_RATE(2184000000, 1, 91, 1, 1, 1, 0),
	RK3036_PLL_RATE(2160000000, 1, 90, 1, 1, 1, 0),
	RK3036_PLL_RATE(2088000000, 1, 87, 1, 1, 1, 0),
	RK3036_PLL_RATE(2064000000, 1, 86, 1, 1, 1, 0),
	RK3036_PLL_RATE(2040000000, 1, 85, 1, 1, 1, 0),
	RK3036_PLL_RATE(2016000000, 1, 84, 1, 1, 1, 0),
	RK3036_PLL_RATE(1992000000, 1, 83, 1, 1, 1, 0),
	RK3036_PLL_RATE(1920000000, 1, 80, 1, 1, 1, 0),
	RK3036_PLL_RATE(1896000000, 1, 79, 1, 1, 1, 0),
	RK3036_PLL_RATE(1800000000, 1, 75, 1, 1, 1, 0),
	RK3036_PLL_RATE(1704000000, 1, 71, 1, 1, 1, 0),
	RK3036_PLL_RATE(1608000000, 1, 67, 1, 1, 1, 0),
	RK3036_PLL_RATE(1600000000, 3, 200, 1, 1, 1, 0),
	RK3036_PLL_RATE(1584000000, 1, 132, 2, 1, 1, 0),
	RK3036_PLL_RATE(1560000000, 1, 130, 2, 1, 1, 0),
	RK3036_PLL_RATE(1536000000, 1, 128, 2, 1, 1, 0),
	RK3036_PLL_RATE(1512000000, 1, 126, 2, 1, 1, 0),
	RK3036_PLL_RATE(1488000000, 1, 124, 2, 1, 1, 0),
	RK3036_PLL_RATE(1464000000, 1, 122, 2, 1, 1, 0),
	RK3036_PLL_RATE(1440000000, 1, 120, 2, 1, 1, 0),
	RK3036_PLL_RATE(1416000000, 1, 118, 2, 1, 1, 0),
	RK3036_PLL_RATE(1400000000, 3, 350, 2, 1, 1, 0),
	RK3036_PLL_RATE(1392000000, 1, 116, 2, 1, 1, 0),
	RK3036_PLL_RATE(1368000000, 1, 114, 2, 1, 1, 0),
	RK3036_PLL_RATE(1344000000, 1, 112, 2, 1, 1, 0),
	RK3036_PLL_RATE(1320000000, 1, 110, 2, 1, 1, 0),
	RK3036_PLL_RATE(1296000000, 1, 108, 2, 1, 1, 0),
	RK3036_PLL_RATE(1272000000, 1, 106, 2, 1, 1, 0),
	RK3036_PLL_RATE(1248000000, 1, 104, 2, 1, 1, 0),
	RK3036_PLL_RATE(1200000000, 1, 100, 2, 1, 1, 0),
	RK3036_PLL_RATE(1188000000, 1, 99, 2, 1, 1, 0),
	RK3036_PLL_RATE(1104000000, 1, 92, 2, 1, 1, 0),
	RK3036_PLL_RATE(1100000000, 3, 275, 2, 1, 1, 0),
	RK3036_PLL_RATE(1008000000, 1, 84, 2, 1, 1, 0),
	RK3036_PLL_RATE(1000000000, 3, 250, 2, 1, 1, 0),
	RK3036_PLL_RATE(912000000, 1, 76, 2, 1, 1, 0),
	RK3036_PLL_RATE(816000000, 1, 68, 2, 1, 1, 0),
	RK3036_PLL_RATE(800000000, 3, 200, 2, 1, 1, 0),
	RK3036_PLL_RATE(724000000, 3, 181, 2, 1, 1, 0),
	RK3036_PLL_RATE(700000000, 3, 350, 4, 1, 1, 0),
	RK3036_PLL_RATE(696000000, 1, 116, 4, 1, 1, 0),
	RK3036_PLL_RATE(600000000, 1, 100, 4, 1, 1, 0),
	RK3036_PLL_RATE(594000000, 1, 99, 4, 1, 1, 0),
	RK3036_PLL_RATE(500000000, 1, 125, 6, 1, 1, 0),
	RK3036_PLL_RATE(408000000, 1, 68, 2, 2, 1, 0),
	RK3036_PLL_RATE(312000000, 1, 78, 6, 1, 1, 0),
	RK3036_PLL_RATE(297000000, 2, 99, 4, 1, 1, 0),
	RK3036_PLL_RATE(292500000, 1, 195, 4, 4, 1, 0),
	RK3036_PLL_RATE(241500000, 2, 161, 4, 2, 1, 0),
	RK3036_PLL_RATE(216000000, 1, 72, 4, 2, 1, 0),
	RK3036_PLL_RATE(200000000, 1, 100, 3, 4, 1, 0),
	RK3036_PLL_RATE(148500000, 1, 99, 4, 4, 1, 0),
	RK3036_PLL_RATE(135000000, 2, 45, 4, 1, 1, 0),
	RK3036_PLL_RATE(132000000, 1, 66, 6, 2, 1, 0),
	RK3036_PLL_RATE(128000000, 1, 16, 3, 1, 1, 0),
	RK3036_PLL_RATE(126400000, 1, 79, 5, 3, 1, 0),
	RK3036_PLL_RATE(119000000, 3, 119, 4, 2, 1, 0),
	RK3036_PLL_RATE(115200000, 1, 24, 5, 1, 1, 0),
	RK3036_PLL_RATE(108000000, 2, 45, 5, 1, 1, 0),
	RK3036_PLL_RATE(101000000, 1, 101, 6, 4, 1, 0),
	RK3036_PLL_RATE(100000000, 1, 150, 6, 6, 1, 0),
	RK3036_PLL_RATE(96000000, 1, 96, 6, 4, 1, 0),
	RK3036_PLL_RATE(78750000, 4, 315, 6, 4, 1, 0),
	RK3036_PLL_RATE(74250000, 2, 99, 4, 4, 1, 0),
	RK3036_PLL_RATE(33300000, 4, 111, 5, 4, 1, 0),
	{ /* sentinel */ },
};

#define RK3568_DIV_ATCLK_CORE_MASK 0x1f
#define RK3568_DIV_ATCLK_CORE_SHIFT 0
#define RK3568_DIV_GICCLK_CORE_MASK 0x1f
#define RK3568_DIV_GICCLK_CORE_SHIFT 8
#define RK3568_DIV_PCLK_CORE_MASK 0x1f
#define RK3568_DIV_PCLK_CORE_SHIFT 0
#define RK3568_DIV_PERIPHCLK_CORE_MASK 0x1f
#define RK3568_DIV_PERIPHCLK_CORE_SHIFT 8
#define RK3568_DIV_ACLK_CORE_MASK 0x1f
#define RK3568_DIV_ACLK_CORE_SHIFT 8

#define RK3568_DIV_SCLK_CORE_MASK 0xf
#define RK3568_DIV_SCLK_CORE_SHIFT 0
#define RK3568_MUX_SCLK_CORE_MASK 0x3
#define RK3568_MUX_SCLK_CORE_SHIFT 8
#define RK3568_MUX_SCLK_CORE_NPLL_MASK 0x1
#define RK3568_MUX_SCLK_CORE_NPLL_SHIFT 15
#define RK3568_MUX_CLK_CORE_APLL_MASK 0x1
#define RK3568_MUX_CLK_CORE_APLL_SHIFT 7
#define RK3568_MUX_CLK_PVTPLL_MASK 0x1
#define RK3568_MUX_CLK_PVTPLL_SHIFT 15

#define RK3568_CLKSEL1(_sclk_core) \
{ \
	.reg = RK3568_CLKSEL_CON(2), \
	.val = HIWORD_UPDATE(_sclk_core, RK3568_MUX_SCLK_CORE_NPLL_MASK, RK3568_MUX_SCLK_CORE_NPLL_SHIFT) | \
		HIWORD_UPDATE(_sclk_core, RK3568_MUX_SCLK_CORE_MASK, RK3568_MUX_SCLK_CORE_SHIFT) | \
		HIWORD_UPDATE(1, RK3568_DIV_SCLK_CORE_MASK, RK3568_DIV_SCLK_CORE_SHIFT), \
}

#define RK3568_CLKSEL2(_aclk_core) \
{ \
	.reg = RK3568_CLKSEL_CON(5), \
	.val = HIWORD_UPDATE(_aclk_core, RK3568_DIV_ACLK_CORE_MASK, RK3568_DIV_ACLK_CORE_SHIFT), \
}

#define RK3568_CLKSEL3(_atclk_core, _gic_core) \
{ \
	.reg = RK3568_CLKSEL_CON(3), \
	.val = HIWORD_UPDATE(_atclk_core, RK3568_DIV_ATCLK_CORE_MASK, RK3568_DIV_ATCLK_CORE_SHIFT) | \
	HIWORD_UPDATE(_gic_core, RK3568_DIV_GICCLK_CORE_MASK, RK3568_DIV_GICCLK_CORE_SHIFT), \
}

#define RK3568_CLKSEL4(_pclk_core, _periph_core) \
{ \
	.reg = RK3568_CLKSEL_CON(4), \
	.val = HIWORD_UPDATE(_pclk_core, RK3568_DIV_PCLK_CORE_MASK, \
			RK3568_DIV_PCLK_CORE_SHIFT) | \
	HIWORD_UPDATE(_periph_core, RK3568_DIV_PERIPHCLK_CORE_MASK, \
			RK3568_DIV_PERIPHCLK_CORE_SHIFT), \
}

#define RK3568_CPUCLK_RATE(_prate, _sclk, _acore, _atcore, _gicclk, _pclk, _periph) \
{ \
	.prate = _prate##U, \
	.divs = { \
		RK3568_CLKSEL1(_sclk), \
		RK3568_CLKSEL2(_acore), \
		RK3568_CLKSEL3(_atcore, _gicclk), \
		RK3568_CLKSEL4(_pclk, _periph), \
	}, \
}

static struct rockchip_cpuclk_rate_table rk3568_cpuclk_rates[] __initdata = {
	RK3568_CPUCLK_RATE(1800000000, 0, 1, 7, 7, 7, 7),
	RK3568_CPUCLK_RATE(1704000000, 0, 1, 7, 7, 7, 7),
	RK3568_CPUCLK_RATE(1608000000, 0, 1, 5, 5, 5, 5),
	RK3568_CPUCLK_RATE(1584000000, 0, 1, 5, 5, 5, 5),
	RK3568_CPUCLK_RATE(1560000000, 0, 1, 5, 5, 5, 5),
	RK3568_CPUCLK_RATE(1536000000, 0, 1, 5, 5, 5, 5),
	RK3568_CPUCLK_RATE(1512000000, 0, 1, 5, 5, 5, 5),
	RK3568_CPUCLK_RATE(1488000000, 0, 1, 5, 5, 5, 5),
	RK3568_CPUCLK_RATE(1464000000, 0, 1, 5, 5, 5, 5),
	RK3568_CPUCLK_RATE(1440000000, 0, 1, 5, 5, 5, 5),
	RK3568_CPUCLK_RATE(1416000000, 0, 1, 5, 5, 5, 5),
	RK3568_CPUCLK_RATE(1392000000, 0, 1, 5, 5, 5, 5),
	RK3568_CPUCLK_RATE(1368000000, 0, 1, 5, 5, 5, 5),
	RK3568_CPUCLK_RATE(1344000000, 0, 1, 5, 5, 5, 5),
	RK3568_CPUCLK_RATE(1320000000, 0, 1, 5, 5, 5, 5),
	RK3568_CPUCLK_RATE(1296000000, 0, 1, 5, 5, 5, 5),
	RK3568_CPUCLK_RATE(1272000000, 0, 1, 5, 5, 5, 5),
	RK3568_CPUCLK_RATE(1248000000, 0, 1, 5, 5, 5, 5),
	RK3568_CPUCLK_RATE(1224000000, 0, 1, 5, 5, 5, 5),
	RK3568_CPUCLK_RATE(1200000000, 0, 1, 3, 3, 3, 3),
	RK3568_CPUCLK_RATE(1104000000, 0, 1, 3, 3, 3, 3),
	RK3568_CPUCLK_RATE(1008000000, 0, 1, 3, 3, 3, 3),
	RK3568_CPUCLK_RATE(912000000, 0, 1, 3, 3, 3, 3),
	RK3568_CPUCLK_RATE(816000000, 0, 1, 3, 3, 3, 3),
	RK3568_CPUCLK_RATE(696000000, 0, 1, 3, 3, 3, 3),
	RK3568_CPUCLK_RATE(600000000, 0, 1, 3, 3, 3, 3),
	RK3568_CPUCLK_RATE(408000000, 0, 1, 3, 3, 3, 3),
	RK3568_CPUCLK_RATE(312000000, 0, 1, 3, 3, 3, 3),
	RK3568_CPUCLK_RATE(216000000, 0, 1, 3, 3, 3, 3),
	RK3568_CPUCLK_RATE(96000000, 0, 1, 3, 3, 3, 3),
};

static const struct rockchip_cpuclk_reg_data rk3568_cpuclk_data = {
	.core_reg[0] = RK3568_CLKSEL_CON(0),
	.div_core_shift[0] = 0,
	.div_core_mask[0] = 0x1f,
	.core_reg[1] = RK3568_CLKSEL_CON(0),
	.div_core_shift[1] = 8,
	.div_core_mask[1] = 0x1f,
	.core_reg[2] = RK3568_CLKSEL_CON(1),
	.div_core_shift[2] = 0,
	.div_core_mask[2] = 0x1f,
	.core_reg[3] = RK3568_CLKSEL_CON(1),
	.div_core_shift[3] = 8,
	.div_core_mask[3] = 0x1f,
	.num_cores = 4,
	.mux_core_alt = 1,
	.mux_core_main = 0,
	.mux_core_shift = 6,
	.mux_core_mask = 0x1,
};

PNAME(mux_pll_p)={"xin24m"};
PNAME(mux_usb480m_p)={"xin24m","usb480m_phy","clk_rtc_32k"};
PNAME(mux_usb480m_phy_p)={"clk_usbphy0_480m","clk_usbphy1_480m"};
PNAME(mux_armclk_p)={"apll","gpll"};
PNAME(clk_i2s0_8ch_tx_p)={"clk_i2s0_8ch_tx_src","clk_i2s0_8ch_tx_frac","i2s0_mclkin","xin_osc0_half"};
PNAME(clk_i2s0_8ch_rx_p)={"clk_i2s0_8ch_rx_src","clk_i2s0_8ch_rx_frac","i2s0_mclkin","xin_osc0_half"};
PNAME(clk_i2s1_8ch_tx_p)={"clk_i2s1_8ch_tx_src","clk_i2s1_8ch_tx_frac","i2s1_mclkin","xin_osc0_half"};
PNAME(clk_i2s1_8ch_rx_p)={"clk_i2s1_8ch_rx_src","clk_i2s1_8ch_rx_frac","i2s1_mclkin","xin_osc0_half"};
PNAME(clk_i2s2_2ch_p)={"clk_i2s2_2ch_src","clk_i2s2_2ch_frac","i2s2_mclkin","xin_osc0_half "};
PNAME(clk_i2s3_2ch_tx_p)={"clk_i2s3_2ch_tx_src","clk_i2s3_2ch_tx_frac","i2s3_mclkin","xin_osc0_half"};
PNAME(clk_i2s3_2ch_rx_p)={"clk_i2s3_2ch_rx_src","clk_i2s3_2ch_rx_frac","i2s3_mclkin","xin_osc0_half"};
PNAME(mclk_spdif_8ch_p)={"mclk_spdif_8ch_src","mclk_spdif_8ch_frac"};
PNAME(sclk_audpwm_p)={"sclk_audpwm_src","sclk_audpwm_frac"};
PNAME(sclk_uart1_p)={"clk_uart1_src","clk_uart1_frac","xin24m"};
PNAME(sclk_uart2_p)={"clk_uart2_src","clk_uart2_frac","xin24m"};
PNAME(sclk_uart3_p)={"clk_uart3_src","clk_uart3_frac","xin24m"};
PNAME(sclk_uart4_p)={"clk_uart4_src","clk_uart4_frac","xin24m"};
PNAME(sclk_uart5_p)={"clk_uart5_src","clk_uart5_frac","xin24m"};
PNAME(sclk_uart6_p)={"clk_uart6_src","clk_uart6_frac","xin24m"};
PNAME(sclk_uart7_p)={"clk_uart7_src","clk_uart7_frac","xin24m"};
PNAME(sclk_uart8_p)={"clk_uart8_src","clk_uart8_frac","xin24m"};
PNAME(sclk_uart9_p)={"clk_uart9_src","clk_uart9_frac","xin24m"};
PNAME(sclk_uart0_p)={"sclk_uart0_div","sclk_uart0_frac","xin24m"};
PNAME(clk_rtc32k_pmu_p)={"clk_32k_pvtm","xin32k","clk_rtc32k_frac"};
PNAME(mpll_gpll_cpll_npll_p)={"mpll","gpll","cpll","npll"};
PNAME(gpll_cpll_npll_p)={"gpll","cpll","npll"};
PNAME(npll_gpll_p)={"npll","gpll"};
PNAME(cpll_gpll_p)={"cpll","gpll"};
PNAME(gpll_cpll_p)={"gpll","cpll"};
PNAME(gpll_cpll_npll_vpll_p)={"gpll","cpll","npll","vpll"};
PNAME(apll_gpll_npll_p)={"apll","gpll","npll"};
PNAME(sclk_core_pre_p)={"sclk_core_src","npll"};
PNAME(gpll150_gpll100_gpll75_xin24m_p)={"gpll_150m","gpll_100m","gpll_75m","xin24m"};
PNAME(clk_gpu_pre_mux_p)={"clk_gpu_src","gpu_pvtpll_out"};
PNAME(clk_npu_pre_ndft_p)={"clk_npu_src","dummy"};
PNAME(clk_npu_p)={"clk_npu_pre_ndft","npu_pvtpll_out"};
PNAME(dpll_gpll_cpll_p)={"dpll","gpll","cpll"};
PNAME(clk_ddr1x_p)={"clk_ddrphy1x_src","dpll"};
PNAME(gpll200_gpll150_gpll100_xin24m_p)={"gpll_200m","gpll_150m","gpll_100m","xin24m"};
PNAME(gpll100_gpll75_gpll50_p)={"gpll_100m","gpll_75m","cpll_50m"};
PNAME(i2s0_mclkout_tx_p)={"clk_i2s0_8ch_tx","xin_osc0_half"};
PNAME(i2s0_mclkout_rx_p)={"clk_i2s0_8ch_rx","xin_osc0_half"};
PNAME(i2s1_mclkout_tx_p)={"clk_i2s1_8ch_tx","xin_osc0_half"};
PNAME(i2s1_mclkout_rx_p)={"clk_i2s1_8ch_rx","xin_osc0_half"};
PNAME(i2s2_mclkout_p)={"clk_i2s2_2ch","xin_osc0_half"};
PNAME(i2s3_mclkout_tx_p)={"clk_i2s3_2ch_tx","xin_osc0_half"};
PNAME(i2s3_mclkout_rx_p)={"clk_i2s3_2ch_rx","xin_osc0_half"};
PNAME(mclk_pdm_p)={"gpll_300m","cpll_250m","gpll_200m","gpll_100m"};
PNAME(clk_i2c_p)={"gpll_200m","gpll_100m","xin24m","cpll_100m"};
PNAME(gpll200_gpll150_gpll100_p)={"gpll_200m","gpll_150m","gpll_100m"};
PNAME(gpll300_gpll200_gpll100_p)={"gpll_300m","gpll_200m","gpll_100m"};
PNAME(clk_nandc_p)={"gpll_200m","gpll_150m","cpll_100m","xin24m"};
PNAME(sclk_sfc_p)={"xin24m","cpll_50m","gpll_75m","gpll_100m","cpll_125m","gpll_150m"};
PNAME(gpll200_gpll150_cpll125_p)={"gpll_200m","gpll_150m","cpll_125m"};
PNAME(cclk_emmc_p)={"xin24m","gpll_200m","gpll_150m","cpll_100m","cpll_50m","clk_osc0_div_375k"};
PNAME(aclk_pipe_p)={"gpll_400m","gpll_300m","gpll_200m","xin24m"};
PNAME(gpll200_cpll125_p)={"gpll_200m","cpll_125m"};
PNAME(gpll300_gpll200_gpll100_xin24m_p)={"gpll_300m","gpll_200m","gpll_100m","xin24m"};
PNAME(clk_sdmmc_p)={"xin24m","gpll_400m","gpll_300m","cpll_100m","cpll_50m","clk_osc0_div_750k"};
PNAME(cpll125_cpll50_cpll25_xin24m_p)={"cpll_125m","cpll_50m","cpll_25m","xin24m"};
PNAME(clk_gmac_ptp_p)={"cpll_62p5","gpll_100m","cpll_50m","xin24m"};
PNAME(cpll333_gpll300_gpll200_p)={"cpll_333m","gpll_300m","gpll_200m"};
PNAME(cpll_gpll_hpll_p)={"cpll","gpll","hpll"};
PNAME(gpll_usb480m_xin24m_p)={"gpll","usb480m","xin24m","xin24m"};
PNAME(gpll300_cpll250_gpll100_xin24m_p)={"gpll_300m","cpll_250m","gpll_100m","xin24m"};
PNAME(cpll_gpll_hpll_vpll_p)={"cpll","gpll","hpll","vpll"};
PNAME(hpll_vpll_gpll_cpll_p)={"hpll","vpll","gpll","cpll"};
PNAME(gpll400_cpll333_gpll200_p)={"gpll_400m","cpll_333m","gpll_200m"};
PNAME(gpll100_gpll75_cpll50_xin24m_p)={"gpll_100m","gpll_75m","cpll_50m","xin24m"};
PNAME(xin24m_gpll100_cpll100_p)={"xin24m","gpll_100m","cpll_100m"};
PNAME(gpll_cpll_usb480m_p)={"gpll","cpll","usb480m"};
PNAME(gpll100_xin24m_cpll100_p)={"gpll_100m","xin24m","cpll_100m"};
PNAME(gpll200_xin24m_cpll100_p)={"gpll_200m","xin24m","cpll_100m"};
PNAME(xin24m_32k_p)={"xin24m","clk_rtc_32k"};
PNAME(cpll500_gpll400_gpll300_xin24m_p)={"cpll_500m","gpll_400m","gpll_300m","xin24m"};
PNAME(gpll400_gpll300_gpll200_xin24m_p)={"gpll_400m","gpll_300m","gpll_200m","xin24m"};
PNAME(xin24m_cpll100_p)={"xin24m","cpll_100m"};
PNAME(ppll_usb480m_cpll_gpll_p)={"ppll","usb480m","cpll","gpll"};
PNAME(clk_usbphy0_ref_p)={"clk_ref24m","xin_osc0_usbphy0_g"};
PNAME(clk_usbphy1_ref_p)={"clk_ref24m","xin_osc0_usbphy1_g"};
PNAME(clk_mipidsiphy0_ref_p)={"clk_ref24m","xin_osc0_mipidsiphy0_g"};
PNAME(clk_mipidsiphy1_ref_p)={"clk_ref24m","xin_osc0_mipidsiphy1_g"};
PNAME(clk_wifi_p)={"clk_wifi_osc0","clk_wifi_div"};
PNAME(clk_pciephy0_ref_p)={"clk_pciephy0_osc0","clk_pciephy0_div"};
PNAME(clk_pciephy1_ref_p)={"clk_pciephy1_osc0","clk_pciephy1_div"};
PNAME(clk_pciephy2_ref_p)={"clk_pciephy2_osc0","clk_pciephy2_div"};
PNAME(mux_gmac0_p)={"clk_mac0_2top","gmac0_clkin"};
PNAME(mux_gmac0_rgmii_speed_p)={"clk_gmac0","clk_gmac0","clk_gmac0_tx_div50","clk_gmac0_tx_div5"};
PNAME(mux_gmac0_rmii_speed_p)={"clk_gmac0_rx_div20","clk_gmac0_rx_div2"};
PNAME(mux_gmac0_rx_tx_p)={"clk_gmac0_rgmii_speed","clk_gmac0_rmii_speed","clk_gmac0_xpcs_mii"};
PNAME(mux_gmac1_p)={"clk_mac1_2top","gmac1_clkin"};
PNAME(mux_gmac1_rgmii_speed_p)={"clk_gmac1","clk_gmac1","clk_gmac1_tx_div50","clk_gmac1_tx_div5"};
PNAME(mux_gmac1_rmii_speed_p)={"clk_gmac1_rx_div20","clk_gmac1_rx_div2"};
PNAME(mux_gmac1_rx_tx_p)={"clk_gmac1_rgmii_speed","clk_gmac1_rmii_speed","clk_gmac1_xpcs_mii"};
PNAME(clk_hdmi_ref_p)={"hpll","hpll_ph0"};
PNAME(clk_pdpmu_p)={"ppll","gpll"};
PNAME(clk_mac_2top_p)={"cpll_125m","cpll_50m","cpll_25m","ppll"};
PNAME(clk_pwm0_p)={"xin24m","clk_pdpmu"};
PNAME(aclk_rkvdec_pre_p)={"gpll","cpll"};
PNAME(clk_rkvdec_core_p)={"gpll","cpll","dummy_npll","dummy_vpll"};

struct rockchip_pll_clock rk3568_pmu_pll_clks[RK3568_PMU_PLL_COUNT] __initdata = {
	[ppll]=PLL(pll_rk3328,PLL_PPLL,"ppll",mux_pll_p,0,RK3568_PMU_PLL_CON(0),RK3568_PMU_MODE_CON0,0,4,0,rk3568_pll_rates),
	[hpll]=PLL(pll_rk3328,PLL_HPLL,"hpll",mux_pll_p,0,RK3568_PMU_PLL_CON(16),RK3568_PMU_MODE_CON0,2,7,0,rk3568_pll_rates),
};

struct rockchip_pll_clock rk3568_pll_clks[RK3568_PLL_COUNT] __initdata = {
	[apll]=PLL(pll_rk3328,PLL_APLL,"apll",mux_pll_p,0,RK3568_PLL_CON(0),RK3568_MODE_CON0,0,0,0,rk3568_pll_rates),
	[dpll]=PLL(pll_rk3328,PLL_DPLL,"dpll",mux_pll_p,0,RK3568_PLL_CON(8),RK3568_MODE_CON0,2,1,0,NULL),
	[cpll]=PLL(pll_rk3328,PLL_CPLL,"cpll",mux_pll_p,0,RK3568_PLL_CON(24),RK3568_MODE_CON0,4,2,0,rk3568_pll_rates),
	[gpll]=PLL(pll_rk3328,PLL_GPLL,"gpll",mux_pll_p,0,RK3568_PLL_CON(16),RK3568_MODE_CON0,6,3,0,rk3568_pll_rates),
	[npll]=PLL(pll_rk3328,PLL_NPLL,"npll",mux_pll_p,0,RK3568_PLL_CON(32),RK3568_MODE_CON0,10,5,0,rk3568_pll_rates),
	[vpll]=PLL(pll_rk3328,PLL_VPLL,"vpll",mux_pll_p,0,RK3568_PLL_CON(40),RK3568_MODE_CON0,12,6,0,rk3568_pll_rates),
};

struct rockchip_clk_branch rk3568_i2s0_8ch_tx_fracmux __initdata =
	MUX(CLK_I2S0_8CH_TX,"clk_i2s0_8ch_tx",clk_i2s0_8ch_tx_p,CLK_SET_RATE_PARENT,RK3568_CLKSEL_CON(11),10,2,MFLAGS);

struct rockchip_clk_branch rk3568_i2s0_8ch_rx_fracmux __initdata =
	MUX(CLK_I2S0_8CH_RX,"clk_i2s0_8ch_rx",clk_i2s0_8ch_rx_p,CLK_SET_RATE_PARENT,RK3568_CLKSEL_CON(13),10,2,MFLAGS);

struct rockchip_clk_branch rk3568_i2s1_8ch_tx_fracmux __initdata =
	MUX(CLK_I2S1_8CH_TX,"clk_i2s1_8ch_tx",clk_i2s1_8ch_tx_p,CLK_SET_RATE_PARENT,RK3568_CLKSEL_CON(15),10,2,MFLAGS);

struct rockchip_clk_branch rk3568_i2s1_8ch_rx_fracmux __initdata =
	MUX(CLK_I2S1_8CH_RX,"clk_i2s1_8ch_rx",clk_i2s1_8ch_rx_p,CLK_SET_RATE_PARENT,RK3568_CLKSEL_CON(17),10,2,MFLAGS);

struct rockchip_clk_branch rk3568_i2s2_2ch_fracmux __initdata =
	MUX(CLK_I2S2_2CH,"clk_i2s2_2ch",clk_i2s2_2ch_p,CLK_SET_RATE_PARENT,RK3568_CLKSEL_CON(19),10,2,MFLAGS);

struct rockchip_clk_branch rk3568_i2s3_2ch_tx_fracmux __initdata =
	MUX(CLK_I2S3_2CH_TX,"clk_i2s3_2ch_tx",clk_i2s3_2ch_tx_p,CLK_SET_RATE_PARENT,RK3568_CLKSEL_CON(21),10,2,MFLAGS);

struct rockchip_clk_branch rk3568_i2s3_2ch_rx_fracmux __initdata =
	MUX(CLK_I2S3_2CH_RX,"clk_i2s3_2ch_rx",clk_i2s3_2ch_rx_p,CLK_SET_RATE_PARENT,RK3568_CLKSEL_CON(83),10,2,MFLAGS);

struct rockchip_clk_branch rk3568_spdif_8ch_fracmux __initdata =
	MUX(MCLK_SPDIF_8CH,"mclk_spdif_8ch",mclk_spdif_8ch_p,CLK_SET_RATE_PARENT,RK3568_CLKSEL_CON(23),15,1,MFLAGS);

struct rockchip_clk_branch rk3568_audpwm_fracmux __initdata =
	MUX(SCLK_AUDPWM,"sclk_audpwm",sclk_audpwm_p,CLK_SET_RATE_PARENT,RK3568_CLKSEL_CON(25),15,1,MFLAGS);

struct rockchip_clk_branch rk3568_uart1_fracmux __initdata =
	MUX(0,"sclk_uart1_mux",sclk_uart1_p,CLK_SET_RATE_PARENT,RK3568_CLKSEL_CON(52),12,2,MFLAGS);

struct rockchip_clk_branch rk3568_uart2_fracmux __initdata =
	MUX(0,"sclk_uart2_mux",sclk_uart2_p,CLK_SET_RATE_PARENT,RK3568_CLKSEL_CON(54),12,2,MFLAGS);

struct rockchip_clk_branch rk3568_uart3_fracmux __initdata =
	MUX(0,"sclk_uart3_mux",sclk_uart3_p,CLK_SET_RATE_PARENT,RK3568_CLKSEL_CON(56),12,2,MFLAGS);

struct rockchip_clk_branch rk3568_uart4_fracmux __initdata =
	MUX(0,"sclk_uart4_mux",sclk_uart4_p,CLK_SET_RATE_PARENT,RK3568_CLKSEL_CON(58),12,2,MFLAGS);

struct rockchip_clk_branch rk3568_uart5_fracmux __initdata =
	MUX(0,"sclk_uart5_mux",sclk_uart5_p,CLK_SET_RATE_PARENT,RK3568_CLKSEL_CON(60),12,2,MFLAGS);

struct rockchip_clk_branch rk3568_uart6_fracmux __initdata =
	MUX(0,"sclk_uart6_mux",sclk_uart6_p,CLK_SET_RATE_PARENT,RK3568_CLKSEL_CON(62),12,2,MFLAGS);

struct rockchip_clk_branch rk3568_uart7_fracmux __initdata =
	MUX(0,"sclk_uart7_mux",sclk_uart7_p,CLK_SET_RATE_PARENT,RK3568_CLKSEL_CON(64),12,2,MFLAGS);

struct rockchip_clk_branch rk3568_uart8_fracmux __initdata =
	MUX(0,"sclk_uart8_mux",sclk_uart8_p,CLK_SET_RATE_PARENT,RK3568_CLKSEL_CON(66),12,2,MFLAGS);

struct rockchip_clk_branch rk3568_uart9_fracmux __initdata =
	MUX(0,"sclk_uart9_mux",sclk_uart9_p,CLK_SET_RATE_PARENT,RK3568_CLKSEL_CON(68),12,2,MFLAGS);

struct rockchip_clk_branch rk3568_uart0_fracmux __initdata =
	MUX(0,"sclk_uart0_mux",sclk_uart0_p,CLK_SET_RATE_PARENT,RK3568_PMU_CLKSEL_CON(4),10,2,MFLAGS);

struct rockchip_clk_branch rk3568_rtc32k_pmu_fracmux __initdata =
	MUX(CLK_RTC_32K,"clk_rtc_32k",clk_rtc32k_pmu_p,CLK_SET_RATE_PARENT|CLK_SET_RATE_NO_REPARENT,RK3568_PMU_CLKSEL_CON(0),6,2,MFLAGS);

struct rockchip_clk_branch rk3568_clk_branches[RK3568_SOURCE_BRANCH_COUNT] __initdata = {
	/* Clock-Architecture Diagram 1 */
	/* SRC_CLK */
	COMPOSITE_NOMUX(0,"gpll_400m","gpll",CLK_IGNORE_UNUSED,RK3568_CLKSEL_CON(75),0,5,DFLAGS,RK3568_CLKGATE_CON(35),0,GFLAGS),
	COMPOSITE_NOMUX(0,"gpll_300m","gpll",CLK_IGNORE_UNUSED,RK3568_CLKSEL_CON(75),8,5,DFLAGS,RK3568_CLKGATE_CON(35),1,GFLAGS),
	COMPOSITE_NOMUX(0,"gpll_200m","gpll",CLK_IGNORE_UNUSED,RK3568_CLKSEL_CON(76),0,5,DFLAGS,RK3568_CLKGATE_CON(35),2,GFLAGS),
	COMPOSITE_NOMUX(0,"gpll_150m","gpll",CLK_IGNORE_UNUSED,RK3568_CLKSEL_CON(76),8,5,DFLAGS,RK3568_CLKGATE_CON(35),3,GFLAGS),
};

const rk_cpu_clock_desc rk3568_cpu_clocks[RK3568_CPU_CLOCK_COUNT]={
	{
		.id=ARMCLK,
		.name="armclk",
		.parent_names=mux_armclk_p,
		.num_parents=ARRAY_SIZE(mux_armclk_p),
		.reg_data=&rk3568_cpuclk_data,
		.rates=rk3568_cpuclk_rates,
		.rate_count=ARRAY_SIZE(rk3568_cpuclk_rates),
	},
};
