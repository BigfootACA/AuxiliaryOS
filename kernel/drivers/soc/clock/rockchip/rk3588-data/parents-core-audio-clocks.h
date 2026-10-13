/* Parent selections plus fixed, core, DSU and audio clock domains. */
#ifndef KERNEL_DRIVERS_SOC_CLOCK_ROCKCHIP_RK3588_DATA_PARENTS_CORE_AUDIO_CLOCKS_H
#define KERNEL_DRIVERS_SOC_CLOCK_ROCKCHIP_RK3588_DATA_PARENTS_CORE_AUDIO_CLOCKS_H

#include"pll-cpu-base-parents.h"

PNAME(mux_100m_50m_24m_p)={"clk_100m_src","clk_50m_src","xin24m"};
PNAME(mux_150m_50m_24m_p)={"clk_150m_src","clk_50m_src","xin24m"};
PNAME(mux_150m_100m_24m_p)={"clk_150m_src","clk_100m_src","xin24m"};
PNAME(mux_200m_150m_24m_p)={"clk_200m_src","clk_150m_src","xin24m"};
PNAME(mux_150m_100m_50m_24m_p)={"clk_150m_src","clk_100m_src","clk_50m_src","xin24m"};
PNAME(mux_200m_100m_50m_24m_p)={"clk_200m_src","clk_100m_src","clk_50m_src","xin24m"};
PNAME(mux_300m_200m_100m_24m_p)={"clk_300m_src","clk_200m_src","clk_100m_src","xin24m"};
PNAME(mux_700m_400m_200m_24m_p)={"clk_700m_src","clk_400m_src","clk_200m_src","xin24m"};
PNAME(mux_500m_250m_100m_24m_p)={"clk_500m_src","clk_250m_src","clk_100m_src","xin24m"};
PNAME(mux_500m_300m_100m_24m_p)={"clk_500m_src","clk_300m_src","clk_100m_src","xin24m"};
PNAME(mux_400m_200m_100m_24m_p)={"clk_400m_src","clk_200m_src","clk_100m_src","xin24m"};
PNAME(clk_i2s2_2ch_p)={"clk_i2s2_2ch_src","clk_i2s2_2ch_frac","i2s2_mclkin","xin12m"};
PNAME(i2s2_2ch_mclkout_p)={"mclk_i2s2_2ch","xin12m"};
PNAME(clk_i2s3_2ch_p)={"clk_i2s3_2ch_src","clk_i2s3_2ch_frac","i2s3_mclkin","xin12m"};
PNAME(i2s3_2ch_mclkout_p)={"mclk_i2s3_2ch","xin12m"};
PNAME(clk_i2s0_8ch_tx_p)={"clk_i2s0_8ch_tx_src","clk_i2s0_8ch_tx_frac","i2s0_mclkin","xin12m"};
PNAME(clk_i2s0_8ch_rx_p)={"clk_i2s0_8ch_rx_src","clk_i2s0_8ch_rx_frac","i2s0_mclkin","xin12m"};
PNAME(i2s0_8ch_mclkout_p)={"mclk_i2s0_8ch_tx","mclk_i2s0_8ch_rx","xin12m"};
PNAME(clk_i2s1_8ch_tx_p)={"clk_i2s1_8ch_tx_src","clk_i2s1_8ch_tx_frac","i2s1_mclkin","xin12m"};
PNAME(clk_i2s1_8ch_rx_p)={"clk_i2s1_8ch_rx_src","clk_i2s1_8ch_rx_frac","i2s1_mclkin","xin12m"};
PNAME(i2s1_8ch_mclkout_p)={"mclk_i2s1_8ch_tx","mclk_i2s1_8ch_rx","xin12m"};
PNAME(clk_i2s4_8ch_tx_p)={"clk_i2s4_8ch_tx_src","clk_i2s4_8ch_tx_frac","i2s4_mclkin","xin12m"};
PNAME(clk_i2s5_8ch_tx_p)={"clk_i2s5_8ch_tx_src","clk_i2s5_8ch_tx_frac","i2s5_mclkin","xin12m"};
PNAME(clk_i2s6_8ch_tx_p)={"clk_i2s6_8ch_tx_src","clk_i2s6_8ch_tx_frac","i2s6_mclkin","xin12m"};
PNAME(clk_i2s6_8ch_rx_p)={"clk_i2s6_8ch_rx_src","clk_i2s6_8ch_rx_frac","i2s6_mclkin","xin12m"};
PNAME(i2s6_8ch_mclkout_p)={"mclk_i2s6_8ch_tx","mclk_i2s6_8ch_rx","xin12m"};
PNAME(clk_i2s7_8ch_rx_p)={"clk_i2s7_8ch_rx_src","clk_i2s7_8ch_rx_frac","i2s7_mclkin","xin12m"};
PNAME(clk_i2s8_8ch_tx_p)={"clk_i2s8_8ch_tx_src","clk_i2s8_8ch_tx_frac","i2s8_mclkin","xin12m"};
PNAME(clk_i2s9_8ch_rx_p)={"clk_i2s9_8ch_rx_src","clk_i2s9_8ch_rx_frac","i2s9_mclkin","xin12m"};
PNAME(clk_i2s10_8ch_rx_p)={"clk_i2s10_8ch_rx_src","clk_i2s10_8ch_rx_frac","i2s10_mclkin","xin12m"};
PNAME(clk_spdif0_p)={"clk_spdif0_src","clk_spdif0_frac","xin12m"};
PNAME(clk_spdif1_p)={"clk_spdif1_src","clk_spdif1_frac","xin12m"};
PNAME(clk_spdif2_dp0_p)={"clk_spdif2_dp0_src","clk_spdif2_dp0_frac","xin12m"};
PNAME(clk_spdif3_p)={"clk_spdif3_src","clk_spdif3_frac","xin12m"};
PNAME(clk_spdif4_p)={"clk_spdif4_src","clk_spdif4_frac","xin12m"};
PNAME(clk_spdif5_dp1_p)={"clk_spdif5_dp1_src","clk_spdif5_dp1_frac","xin12m"};
PNAME(clk_uart0_p)={"clk_uart0_src","clk_uart0_frac","xin24m"};
PNAME(clk_uart1_p)={"clk_uart1_src","clk_uart1_frac","xin24m"};
PNAME(clk_uart2_p)={"clk_uart2_src","clk_uart2_frac","xin24m"};
PNAME(clk_uart3_p)={"clk_uart3_src","clk_uart3_frac","xin24m"};
PNAME(clk_uart4_p)={"clk_uart4_src","clk_uart4_frac","xin24m"};
PNAME(clk_uart5_p)={"clk_uart5_src","clk_uart5_frac","xin24m"};
PNAME(clk_uart6_p)={"clk_uart6_src","clk_uart6_frac","xin24m"};
PNAME(clk_uart7_p)={"clk_uart7_src","clk_uart7_frac","xin24m"};
PNAME(clk_uart8_p)={"clk_uart8_src","clk_uart8_frac","xin24m"};
PNAME(clk_uart9_p)={"clk_uart9_src","clk_uart9_frac","xin24m"};
PNAME(clk_gmac0_ptp_ref_p)={"cpll","clk_gmac0_ptpref_io"};
PNAME(clk_gmac1_ptp_ref_p)={"cpll","clk_gmac1_ptpref_io"};
PNAME(clk_hdmirx_aud_p)={"clk_hdmirx_aud_src","clk_hdmirx_aud_frac"};
PNAME(aclk_hdcp1_root_p)={"gpll","cpll","clk_hdmitrx_refsrc"};
PNAME(aclk_vop_sub_src_p)={"aclk_vop_root","aclk_vop_div2_src"};
PNAME(dclk_vop0_p)={"dclk_vop0_src","clk_hdmiphy_pixel0","clk_hdmiphy_pixel1"};
PNAME(dclk_vop1_p)={"dclk_vop1_src","clk_hdmiphy_pixel0","clk_hdmiphy_pixel1"};
PNAME(dclk_vop2_p)={"dclk_vop2_src","clk_hdmiphy_pixel0","clk_hdmiphy_pixel1"};
PNAME(pmu_200m_100m_p)={"clk_pmu1_200m_src","clk_pmu1_100m_src"};
PNAME(pmu_300m_24m_p)={"clk_300m_src","xin24m"};
PNAME(pmu_400m_24m_p)={"clk_400m_src","xin24m"};
PNAME(pmu_100m_50m_24m_src_p)={"clk_pmu1_100m_src","clk_pmu1_50m_src","xin24m"};
PNAME(pmu_24m_32k_100m_src_p)={"xin24m","xin32k","clk_pmu1_100m_src"};
PNAME(hclk_pmu1_root_p)={"clk_pmu1_200m_src","clk_pmu1_100m_src","clk_pmu1_50m_src","xin24m"};
PNAME(hclk_pmu_cm0_root_p)={"clk_pmu1_400m_src","clk_pmu1_200m_src","clk_pmu1_100m_src","xin24m"};
PNAME(mclk_pdm0_p)={"clk_pmu1_300m_src","clk_pmu1_200m_src"};
PNAME(mux_24m_ppll_spll_p)={"xin24m","ppll","spll"};
PNAME(mux_24m_ppll_p)={"xin24m","ppll"};
PNAME(clk_ref_pipe_phy0_p)={"clk_ref_pipe_phy0_osc_src","clk_ref_pipe_phy0_pll_src"};
PNAME(clk_ref_pipe_phy1_p)={"clk_ref_pipe_phy1_osc_src","clk_ref_pipe_phy1_pll_src"};
PNAME(clk_ref_pipe_phy2_p)={"clk_ref_pipe_phy2_osc_src","clk_ref_pipe_phy2_pll_src"};

#define MFLAGS CLK_MUX_HIWORD_MASK
#define DFLAGS CLK_DIVIDER_HIWORD_MASK
#define GFLAGS (CLK_GATE_HIWORD_MASK | CLK_GATE_SET_TO_DISABLE)

static struct rockchip_clk_branch rk3588_i2s0_8ch_tx_fracmux __initdata =
	MUX(CLK_I2S0_8CH_TX, "clk_i2s0_8ch_tx", clk_i2s0_8ch_tx_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(26), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_i2s0_8ch_rx_fracmux __initdata =
	MUX(CLK_I2S0_8CH_RX, "clk_i2s0_8ch_rx", clk_i2s0_8ch_rx_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(28), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_i2s1_8ch_tx_fracmux __initdata =
	MUX(CLK_I2S1_8CH_TX, "clk_i2s1_8ch_tx", clk_i2s1_8ch_tx_p, CLK_SET_RATE_PARENT,
			RK3588_PMU_CLKSEL_CON(7), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_i2s1_8ch_rx_fracmux __initdata =
	MUX(CLK_I2S1_8CH_RX, "clk_i2s1_8ch_rx", clk_i2s1_8ch_rx_p, CLK_SET_RATE_PARENT,
			RK3588_PMU_CLKSEL_CON(9), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_i2s2_2ch_fracmux __initdata =
	MUX(CLK_I2S2_2CH, "clk_i2s2_2ch", clk_i2s2_2ch_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(30), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_i2s3_2ch_fracmux __initdata =
	MUX(CLK_I2S3_2CH, "clk_i2s3_2ch", clk_i2s3_2ch_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(32), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_i2s4_8ch_tx_fracmux __initdata =
	MUX(CLK_I2S4_8CH_TX, "clk_i2s4_8ch_tx", clk_i2s4_8ch_tx_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(120), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_i2s5_8ch_tx_fracmux __initdata =
	MUX(CLK_I2S5_8CH_TX, "clk_i2s5_8ch_tx", clk_i2s5_8ch_tx_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(142), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_i2s6_8ch_tx_fracmux __initdata =
	MUX(CLK_I2S6_8CH_TX, "clk_i2s6_8ch_tx", clk_i2s6_8ch_tx_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(146), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_i2s6_8ch_rx_fracmux __initdata =
	MUX(CLK_I2S6_8CH_RX, "clk_i2s6_8ch_rx", clk_i2s6_8ch_rx_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(148), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_i2s7_8ch_rx_fracmux __initdata =
	MUX(CLK_I2S7_8CH_RX, "clk_i2s7_8ch_rx", clk_i2s7_8ch_rx_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(131), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_i2s8_8ch_tx_fracmux __initdata =
	MUX(CLK_I2S8_8CH_TX, "clk_i2s8_8ch_tx", clk_i2s8_8ch_tx_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(122), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_i2s9_8ch_rx_fracmux __initdata =
	MUX(CLK_I2S9_8CH_RX, "clk_i2s9_8ch_rx", clk_i2s9_8ch_rx_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(155), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_i2s10_8ch_rx_fracmux __initdata =
	MUX(CLK_I2S10_8CH_RX, "clk_i2s10_8ch_rx", clk_i2s10_8ch_rx_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(157), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_spdif0_fracmux __initdata =
	MUX(CLK_SPDIF0, "clk_spdif0", clk_spdif0_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(34), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_spdif1_fracmux __initdata =
	MUX(CLK_SPDIF1, "clk_spdif1", clk_spdif1_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(36), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_spdif2_dp0_fracmux __initdata =
	MUX(CLK_SPDIF2_DP0, "clk_spdif2_dp0", clk_spdif2_dp0_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(124), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_spdif3_fracmux __initdata =
	MUX(CLK_SPDIF3, "clk_spdif3", clk_spdif3_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(150), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_spdif4_fracmux __initdata =
	MUX(CLK_SPDIF4, "clk_spdif4", clk_spdif4_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(152), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_spdif5_dp1_fracmux __initdata =
	MUX(CLK_SPDIF5_DP1, "clk_spdif5_dp1", clk_spdif5_dp1_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(126), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_uart0_fracmux __initdata =
	MUX(CLK_UART0, "clk_uart0", clk_uart0_p, CLK_SET_RATE_PARENT,
			RK3588_PMU_CLKSEL_CON(5), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_uart1_fracmux __initdata =
	MUX(CLK_UART1, "clk_uart1", clk_uart1_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(43), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_uart2_fracmux __initdata =
	MUX(CLK_UART2, "clk_uart2", clk_uart2_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(45), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_uart3_fracmux __initdata =
	MUX(CLK_UART3, "clk_uart3", clk_uart3_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(47), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_uart4_fracmux __initdata =
	MUX(CLK_UART4, "clk_uart4", clk_uart4_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(49), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_uart5_fracmux __initdata =
	MUX(CLK_UART5, "clk_uart5", clk_uart5_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(51), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_uart6_fracmux __initdata =
	MUX(CLK_UART6, "clk_uart6", clk_uart6_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(53), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_uart7_fracmux __initdata =
	MUX(CLK_UART7, "clk_uart7", clk_uart7_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(55), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_uart8_fracmux __initdata =
	MUX(CLK_UART8, "clk_uart8", clk_uart8_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(57), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_uart9_fracmux __initdata =
	MUX(CLK_UART9, "clk_uart9", clk_uart9_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(59), 0, 2, MFLAGS);

static struct rockchip_clk_branch rk3588_hdmirx_aud_fracmux __initdata =
	MUX(CLK_HDMIRX_AUD_P_MUX, "clk_hdmirx_aud_mux", clk_hdmirx_aud_p, CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(140), 0, 1, MFLAGS);

static struct rockchip_pll_clock rk3588_pll_clks[] __initdata = {
	[b0pll] = PLL(pll_rk3588_core, PLL_B0PLL, "b0pll", mux_pll_p,
		CLK_IGNORE_UNUSED, RK3588_B0_PLL_CON(0),
		RK3588_B0_PLL_MODE_CON0, 0, 15, 0, rk3588_pll_rates),
	[b1pll] = PLL(pll_rk3588_core, PLL_B1PLL, "b1pll", mux_pll_p,
		CLK_IGNORE_UNUSED, RK3588_B1_PLL_CON(8),
		RK3588_B1_PLL_MODE_CON0, 0, 15, 0, rk3588_pll_rates),
	[lpll] = PLL(pll_rk3588_core, PLL_LPLL, "lpll", mux_pll_p,
		CLK_IGNORE_UNUSED, RK3588_LPLL_CON(16),
		RK3588_LPLL_MODE_CON0, 0, 15, 0, rk3588_pll_rates),
	[v0pll] = PLL(pll_rk3588, PLL_V0PLL, "v0pll", mux_pll_p,
		0, RK3588_PLL_CON(88),
		RK3588_MODE_CON0, 4, 15, 0, rk3588_pll_rates),
	[aupll] = PLL(pll_rk3588, PLL_AUPLL, "aupll", mux_pll_p,
		0, RK3588_PLL_CON(96),
		RK3588_MODE_CON0, 6, 15, 0, rk3588_pll_rates),
	[cpll] = PLL(pll_rk3588, PLL_CPLL, "cpll", mux_pll_p,
		CLK_IGNORE_UNUSED, RK3588_PLL_CON(104),
		RK3588_MODE_CON0, 8, 15, 0, rk3588_pll_rates),
	[gpll] = PLL(pll_rk3588, PLL_GPLL, "gpll", mux_pll_p,
		CLK_IGNORE_UNUSED, RK3588_PLL_CON(112),
		RK3588_MODE_CON0, 2, 15, 0, rk3588_pll_rates),
	[npll] = PLL(pll_rk3588, PLL_NPLL, "npll", mux_pll_p,
		0, RK3588_PLL_CON(120),
		RK3588_MODE_CON0, 0, 15, 0, rk3588_pll_rates),
	[ppll] = PLL(pll_rk3588_core, PLL_PPLL, "ppll", mux_pll_p,
		CLK_IGNORE_UNUSED, RK3588_PMU_PLL_CON(128),
		RK3588_MODE_CON0, 10, 15, 0, rk3588_pll_rates),
};

static struct rockchip_clk_branch rk3588_core_audio_branches[] __initdata = {
	/*
	* CRU Clock-Architecture
	*/
	/* fixed */
	FACTOR(0, "xin12m", "xin24m", 0, 1, 2),

	/* top */
	COMPOSITE(CLK_50M_SRC, "clk_50m_src", gpll_cpll_p, CLK_IS_CRITICAL,
			RK3588_CLKSEL_CON(0), 5, 1, MFLAGS, 0, 5, DFLAGS,
			RK3588_CLKGATE_CON(0), 0, GFLAGS),
	COMPOSITE(CLK_100M_SRC, "clk_100m_src", gpll_cpll_p, CLK_IS_CRITICAL,
			RK3588_CLKSEL_CON(0), 11, 1, MFLAGS, 6, 5, DFLAGS,
			RK3588_CLKGATE_CON(0), 1, GFLAGS),
	COMPOSITE(CLK_150M_SRC, "clk_150m_src", gpll_cpll_p, CLK_IS_CRITICAL,
			RK3588_CLKSEL_CON(1), 5, 1, MFLAGS, 0, 5, DFLAGS,
			RK3588_CLKGATE_CON(0), 2, GFLAGS),
	COMPOSITE(CLK_200M_SRC, "clk_200m_src", gpll_cpll_p, CLK_IS_CRITICAL,
			RK3588_CLKSEL_CON(1), 11, 1, MFLAGS, 6, 5, DFLAGS,
			RK3588_CLKGATE_CON(0), 3, GFLAGS),
	COMPOSITE(CLK_250M_SRC, "clk_250m_src", gpll_cpll_p, CLK_IS_CRITICAL,
			RK3588_CLKSEL_CON(2), 5, 1, MFLAGS, 0, 5, DFLAGS,
			RK3588_CLKGATE_CON(0), 4, GFLAGS),
	COMPOSITE(CLK_300M_SRC, "clk_300m_src", gpll_cpll_p, CLK_IS_CRITICAL,
			RK3588_CLKSEL_CON(2), 11, 1, MFLAGS, 6, 5, DFLAGS,
			RK3588_CLKGATE_CON(0), 5, GFLAGS),
	COMPOSITE(CLK_350M_SRC, "clk_350m_src", gpll_spll_p, CLK_IS_CRITICAL,
			RK3588_CLKSEL_CON(3), 5, 1, MFLAGS, 0, 5, DFLAGS,
			RK3588_CLKGATE_CON(0), 6, GFLAGS),
	COMPOSITE(CLK_400M_SRC, "clk_400m_src", gpll_cpll_p, CLK_IS_CRITICAL,
			RK3588_CLKSEL_CON(3), 11, 1, MFLAGS, 6, 5, DFLAGS,
			RK3588_CLKGATE_CON(0), 7, GFLAGS),
	COMPOSITE_HALFDIV(CLK_450M_SRC, "clk_450m_src", gpll_cpll_p, 0,
			RK3588_CLKSEL_CON(4), 5, 1, MFLAGS, 0, 5, DFLAGS,
			RK3588_CLKGATE_CON(0), 8, GFLAGS),
	COMPOSITE(CLK_500M_SRC, "clk_500m_src", gpll_cpll_p, CLK_IS_CRITICAL,
			RK3588_CLKSEL_CON(4), 11, 1, MFLAGS, 6, 5, DFLAGS,
			RK3588_CLKGATE_CON(0), 9, GFLAGS),
	COMPOSITE(CLK_600M_SRC, "clk_600m_src", gpll_cpll_p, CLK_IS_CRITICAL,
			RK3588_CLKSEL_CON(5), 5, 1, MFLAGS, 0, 5, DFLAGS,
			RK3588_CLKGATE_CON(0), 10, GFLAGS),
	COMPOSITE(CLK_650M_SRC, "clk_650m_src", gpll_lpll_p, 0,
			RK3588_CLKSEL_CON(5), 11, 1, MFLAGS, 6, 5, DFLAGS,
			RK3588_CLKGATE_CON(0), 11, GFLAGS),
	COMPOSITE(CLK_700M_SRC, "clk_700m_src", gpll_spll_p, CLK_IS_CRITICAL,
			RK3588_CLKSEL_CON(6), 5, 1, MFLAGS, 0, 5, DFLAGS,
			RK3588_CLKGATE_CON(0), 12, GFLAGS),
	COMPOSITE(CLK_800M_SRC, "clk_800m_src", gpll_aupll_p, CLK_IS_CRITICAL,
			RK3588_CLKSEL_CON(6), 11, 1, MFLAGS, 6, 5, DFLAGS,
			RK3588_CLKGATE_CON(0), 13, GFLAGS),
	COMPOSITE_HALFDIV(CLK_1000M_SRC, "clk_1000m_src", gpll_cpll_npll_v0pll_p, CLK_IS_CRITICAL,
			RK3588_CLKSEL_CON(7), 5, 2, MFLAGS, 0, 5, DFLAGS,
			RK3588_CLKGATE_CON(0), 14, GFLAGS),
	COMPOSITE(CLK_1200M_SRC, "clk_1200m_src", gpll_cpll_p, CLK_IS_CRITICAL,
			RK3588_CLKSEL_CON(7), 12, 1, MFLAGS, 7, 5, DFLAGS,
			RK3588_CLKGATE_CON(0), 15, GFLAGS),
	COMPOSITE_NODIV(ACLK_TOP_M300_ROOT, "aclk_top_m300_root", mux_300m_200m_100m_24m_p, CLK_IS_CRITICAL,
			RK3588_CLKSEL_CON(9), 0, 2, MFLAGS,
			RK3588_CLKGATE_CON(1), 10, GFLAGS),
	COMPOSITE_NODIV(ACLK_TOP_M500_ROOT, "aclk_top_m500_root", mux_500m_300m_100m_24m_p, CLK_IS_CRITICAL,
			RK3588_CLKSEL_CON(9), 2, 2, MFLAGS,
			RK3588_CLKGATE_CON(1), 11, GFLAGS),
	COMPOSITE_NODIV(ACLK_TOP_M400_ROOT, "aclk_top_m400_root", mux_400m_200m_100m_24m_p, CLK_IS_CRITICAL,
			RK3588_CLKSEL_CON(9), 4, 2, MFLAGS,
			RK3588_CLKGATE_CON(1), 12, GFLAGS),
	COMPOSITE_NODIV(ACLK_TOP_S200_ROOT, "aclk_top_s200_root", mux_200m_100m_50m_24m_p, CLK_IS_CRITICAL,
			RK3588_CLKSEL_CON(9), 6, 2, MFLAGS,
			RK3588_CLKGATE_CON(1), 13, GFLAGS),
	COMPOSITE_NODIV(ACLK_TOP_S400_ROOT, "aclk_top_s400_root", mux_400m_200m_100m_24m_p, CLK_IS_CRITICAL,
			RK3588_CLKSEL_CON(9), 8, 2, MFLAGS,
			RK3588_CLKGATE_CON(1), 14, GFLAGS),
	COMPOSITE(ACLK_TOP_ROOT, "aclk_top_root", gpll_cpll_aupll_p, CLK_IS_CRITICAL,
			RK3588_CLKSEL_CON(8), 5, 2, MFLAGS, 0, 5, DFLAGS,
			RK3588_CLKGATE_CON(1), 0, GFLAGS),
	COMPOSITE_NODIV(PCLK_TOP_ROOT, "pclk_top_root", mux_100m_50m_24m_p, CLK_IS_CRITICAL,
			RK3588_CLKSEL_CON(8), 7, 2, MFLAGS,
			RK3588_CLKGATE_CON(1), 1, GFLAGS),
	COMPOSITE(ACLK_LOW_TOP_ROOT, "aclk_low_top_root", gpll_cpll_p, CLK_IS_CRITICAL,
			RK3588_CLKSEL_CON(8), 14, 1, MFLAGS, 9, 5, DFLAGS,
			RK3588_CLKGATE_CON(1), 2, GFLAGS),
	COMPOSITE(CLK_MIPI_CAMARAOUT_M0, "clk_mipi_camaraout_m0", mux_24m_spll_gpll_cpll_p, 0,
			RK3588_CLKSEL_CON(18), 8, 2, MFLAGS, 0, 8, DFLAGS,
			RK3588_CLKGATE_CON(5), 9, GFLAGS),
	COMPOSITE(CLK_MIPI_CAMARAOUT_M1, "clk_mipi_camaraout_m1", mux_24m_spll_gpll_cpll_p, 0,
			RK3588_CLKSEL_CON(19), 8, 2, MFLAGS, 0, 8, DFLAGS,
			RK3588_CLKGATE_CON(5), 10, GFLAGS),
	COMPOSITE(CLK_MIPI_CAMARAOUT_M2, "clk_mipi_camaraout_m2", mux_24m_spll_gpll_cpll_p, 0,
			RK3588_CLKSEL_CON(20), 8, 2, MFLAGS, 0, 8, DFLAGS,
			RK3588_CLKGATE_CON(5), 11, GFLAGS),
	COMPOSITE(CLK_MIPI_CAMARAOUT_M3, "clk_mipi_camaraout_m3", mux_24m_spll_gpll_cpll_p, 0,
			RK3588_CLKSEL_CON(21), 8, 2, MFLAGS, 0, 8, DFLAGS,
			RK3588_CLKGATE_CON(5), 12, GFLAGS),
	COMPOSITE(CLK_MIPI_CAMARAOUT_M4, "clk_mipi_camaraout_m4", mux_24m_spll_gpll_cpll_p, 0,
			RK3588_CLKSEL_CON(22), 8, 2, MFLAGS, 0, 8, DFLAGS,
			RK3588_CLKGATE_CON(5), 13, GFLAGS),
	COMPOSITE(MCLK_GMAC0_OUT, "mclk_gmac0_out", gpll_cpll_p, 0,
			RK3588_CLKSEL_CON(15), 7, 1, MFLAGS, 0, 7, DFLAGS,
			RK3588_CLKGATE_CON(5), 3, GFLAGS),
	COMPOSITE(REFCLKO25M_ETH0_OUT, "refclko25m_eth0_out", gpll_cpll_p, CLK_IS_CRITICAL,
			RK3588_CLKSEL_CON(15), 15, 1, MFLAGS, 8, 7, DFLAGS,
			RK3588_CLKGATE_CON(5), 4, GFLAGS),
	COMPOSITE(REFCLKO25M_ETH1_OUT, "refclko25m_eth1_out", gpll_cpll_p, CLK_IS_CRITICAL,
			RK3588_CLKSEL_CON(16), 7, 1, MFLAGS, 0, 7, DFLAGS,
			RK3588_CLKGATE_CON(5), 5, GFLAGS),
	COMPOSITE(CLK_CIFOUT_OUT, "clk_cifout_out", gpll_cpll_24m_spll_p, 0,
			RK3588_CLKSEL_CON(17), 8, 2, MFLAGS, 0, 8, DFLAGS,
			RK3588_CLKGATE_CON(5), 6, GFLAGS),
	GATE(PCLK_MIPI_DCPHY0, "pclk_mipi_dcphy0", "pclk_top_root", 0,
			RK3588_CLKGATE_CON(3), 14, GFLAGS),
	GATE(PCLK_MIPI_DCPHY1, "pclk_mipi_dcphy1", "pclk_top_root", 0,
			RK3588_CLKGATE_CON(4), 3, GFLAGS),
	GATE(PCLK_CSIPHY0, "pclk_csiphy0", "pclk_top_root", 0,
			RK3588_CLKGATE_CON(1), 6, GFLAGS),
	GATE(PCLK_CSIPHY1, "pclk_csiphy1", "pclk_top_root", 0,
			RK3588_CLKGATE_CON(1), 8, GFLAGS),
	GATE(PCLK_CRU, "pclk_cru", "pclk_top_root", CLK_IS_CRITICAL,
			RK3588_CLKGATE_CON(5), 0, GFLAGS),

	/* bigcore0 */
	COMPOSITE_NODIV(PCLK_BIGCORE0_ROOT, "pclk_bigcore0_root", mux_100m_50m_24m_p,
			CLK_IS_CRITICAL,
			RK3588_BIGCORE0_CLKSEL_CON(2), 0, 2, MFLAGS,
			RK3588_BIGCORE0_CLKGATE_CON(0), 14, GFLAGS),
	GATE(PCLK_BIGCORE0_PVTM, "pclk_bigcore0_pvtm", "pclk_bigcore0_root", 0,
			RK3588_BIGCORE0_CLKGATE_CON(1), 0, GFLAGS),
	GATE(CLK_BIGCORE0_PVTM, "clk_bigcore0_pvtm", "xin24m", 0,
			RK3588_BIGCORE0_CLKGATE_CON(0), 12, GFLAGS),
	GATE(CLK_CORE_BIGCORE0_PVTM, "clk_core_bigcore0_pvtm", "armclk_b01", 0,
			RK3588_BIGCORE0_CLKGATE_CON(0), 13, GFLAGS),

	/* bigcore1 */
	COMPOSITE_NODIV(PCLK_BIGCORE1_ROOT, "pclk_bigcore1_root", mux_100m_50m_24m_p,
			CLK_IS_CRITICAL,
			RK3588_BIGCORE1_CLKSEL_CON(2), 0, 2, MFLAGS,
			RK3588_BIGCORE1_CLKGATE_CON(0), 14, GFLAGS),
	GATE(PCLK_BIGCORE1_PVTM, "pclk_bigcore1_pvtm", "pclk_bigcore1_root", 0,
			RK3588_BIGCORE1_CLKGATE_CON(1), 0, GFLAGS),
	GATE(CLK_BIGCORE1_PVTM, "clk_bigcore1_pvtm", "xin24m", 0,
			RK3588_BIGCORE1_CLKGATE_CON(0), 12, GFLAGS),
	GATE(CLK_CORE_BIGCORE1_PVTM, "clk_core_bigcore1_pvtm", "armclk_b23", 0,
			RK3588_BIGCORE1_CLKGATE_CON(0), 13, GFLAGS),

	/* dsu */
	COMPOSITE(0, "sclk_dsu", b0pll_b1pll_lpll_gpll_p, CLK_IS_CRITICAL,
			RK3588_DSU_CLKSEL_CON(0), 12, 2, MFLAGS, 0, 5, DFLAGS,
			RK3588_DSU_CLKGATE_CON(0), 4, GFLAGS),
	COMPOSITE_NOMUX(0, "atclk_dsu", "sclk_dsu", CLK_IS_CRITICAL,
			RK3588_DSU_CLKSEL_CON(3), 0, 5, DFLAGS | CLK_DIVIDER_READ_ONLY,
			RK3588_DSU_CLKGATE_CON(1), 0, GFLAGS),
	COMPOSITE_NOMUX(0, "gicclk_dsu", "sclk_dsu", CLK_IS_CRITICAL,
			RK3588_DSU_CLKSEL_CON(3), 5, 5, DFLAGS | CLK_DIVIDER_READ_ONLY,
			RK3588_DSU_CLKGATE_CON(1), 1, GFLAGS),
	COMPOSITE_NOMUX(0, "aclkmp_dsu", "sclk_dsu", CLK_IS_CRITICAL,
			RK3588_DSU_CLKSEL_CON(1), 11, 5, DFLAGS | CLK_DIVIDER_READ_ONLY,
			RK3588_DSU_CLKGATE_CON(0), 12, GFLAGS),
	COMPOSITE_NOMUX(0, "aclkm_dsu", "sclk_dsu", CLK_IS_CRITICAL,
			RK3588_DSU_CLKSEL_CON(1), 1, 5, DFLAGS | CLK_DIVIDER_READ_ONLY,
			RK3588_DSU_CLKGATE_CON(0), 8, GFLAGS),
	COMPOSITE_NOMUX(0, "aclks_dsu", "sclk_dsu", CLK_IS_CRITICAL,
			RK3588_DSU_CLKSEL_CON(1), 6, 5, DFLAGS | CLK_DIVIDER_READ_ONLY,
			RK3588_DSU_CLKGATE_CON(0), 9, GFLAGS),
	COMPOSITE_NOMUX(0, "periph_dsu", "sclk_dsu", CLK_IS_CRITICAL,
			RK3588_DSU_CLKSEL_CON(2), 0, 5, DFLAGS | CLK_DIVIDER_READ_ONLY,
			RK3588_DSU_CLKGATE_CON(0), 13, GFLAGS),
	COMPOSITE_NOMUX(0, "cntclk_dsu", "periph_dsu", CLK_IS_CRITICAL,
			RK3588_DSU_CLKSEL_CON(2), 5, 5, DFLAGS | CLK_DIVIDER_READ_ONLY,
			RK3588_DSU_CLKGATE_CON(0), 14, GFLAGS),
	COMPOSITE_NOMUX(0, "tsclk_dsu", "periph_dsu", CLK_IS_CRITICAL,
			RK3588_DSU_CLKSEL_CON(2), 10, 5, DFLAGS | CLK_DIVIDER_READ_ONLY,
			RK3588_DSU_CLKGATE_CON(0), 15, GFLAGS),
	COMPOSITE_NODIV(PCLK_DSU_S_ROOT, "pclk_dsu_s_root", mux_100m_50m_24m_p, CLK_IS_CRITICAL,
			RK3588_DSU_CLKSEL_CON(4), 11, 2, MFLAGS,
			RK3588_DSU_CLKGATE_CON(2), 2, GFLAGS),
	COMPOSITE(PCLK_DSU_ROOT, "pclk_dsu_root", b0pll_b1pll_lpll_gpll_p, CLK_IS_CRITICAL,
			RK3588_DSU_CLKSEL_CON(4), 5, 2, MFLAGS, 0, 5, DFLAGS,
			RK3588_DSU_CLKGATE_CON(1), 3, GFLAGS),
	COMPOSITE_NODIV(PCLK_DSU_NS_ROOT, "pclk_dsu_ns_root", mux_100m_50m_24m_p, CLK_IS_CRITICAL,
			RK3588_DSU_CLKSEL_CON(4), 7, 2, MFLAGS,
			RK3588_DSU_CLKGATE_CON(1), 4, GFLAGS),
	GATE(PCLK_LITCORE_PVTM, "pclk_litcore_pvtm", "pclk_dsu_ns_root", 0,
			RK3588_DSU_CLKGATE_CON(2), 6, GFLAGS),
	GATE(PCLK_DBG, "pclk_dbg", "pclk_dsu_root", CLK_IS_CRITICAL,
			RK3588_DSU_CLKGATE_CON(1), 7, GFLAGS),
	GATE(PCLK_DSU, "pclk_dsu", "pclk_dsu_root", CLK_IS_CRITICAL,
			RK3588_DSU_CLKGATE_CON(1), 6, GFLAGS),
	GATE(PCLK_S_DAPLITE, "pclk_s_daplite", "pclk_dsu_ns_root", CLK_IGNORE_UNUSED,
			RK3588_DSU_CLKGATE_CON(1), 8, GFLAGS),
	GATE(PCLK_M_DAPLITE, "pclk_m_daplite", "pclk_dsu_root", CLK_IGNORE_UNUSED,
			RK3588_DSU_CLKGATE_CON(1), 9, GFLAGS),
	GATE(CLK_LITCORE_PVTM, "clk_litcore_pvtm", "xin24m", 0,
			RK3588_DSU_CLKGATE_CON(2), 0, GFLAGS),
	GATE(CLK_CORE_LITCORE_PVTM, "clk_core_litcore_pvtm", "armclk_l", 0,
			RK3588_DSU_CLKGATE_CON(2), 1, GFLAGS),

	/* audio */
	COMPOSITE_NODIV(HCLK_AUDIO_ROOT, "hclk_audio_root", mux_200m_100m_50m_24m_p, 0,
			RK3588_CLKSEL_CON(24), 0, 2, MFLAGS,
			RK3588_CLKGATE_CON(7), 0, GFLAGS),
	COMPOSITE_NODIV(PCLK_AUDIO_ROOT, "pclk_audio_root", mux_100m_50m_24m_p, 0,
			RK3588_CLKSEL_CON(24), 2, 2, MFLAGS,
			RK3588_CLKGATE_CON(7), 1, GFLAGS),
	GATE(HCLK_I2S2_2CH, "hclk_i2s2_2ch", "hclk_audio_root", 0,
			RK3588_CLKGATE_CON(7), 12, GFLAGS),
	GATE(HCLK_I2S3_2CH, "hclk_i2s3_2ch", "hclk_audio_root", 0,
			RK3588_CLKGATE_CON(7), 13, GFLAGS),
	COMPOSITE(CLK_I2S2_2CH_SRC, "clk_i2s2_2ch_src", gpll_aupll_p, 0,
			RK3588_CLKSEL_CON(28), 9, 1, MFLAGS, 4, 5, DFLAGS,
			RK3588_CLKGATE_CON(7), 14, GFLAGS),
	COMPOSITE_FRACMUX(CLK_I2S2_2CH_FRAC, "clk_i2s2_2ch_frac", "clk_i2s2_2ch_src",
			CLK_SET_RATE_PARENT,
			RK3588_CLKSEL_CON(29), 0,
			RK3588_CLKGATE_CON(7), 15, GFLAGS,
			&rk3588_i2s2_2ch_fracmux),
};

#endif
