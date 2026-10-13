/* SPDX-License-Identifier: GPL-2.0 */

#ifndef _KERNEL_DRIVERS_SOC_CLOCK_ROCKCHIP_RK3568_CLOCK_DATA_H
#define _KERNEL_DRIVERS_SOC_CLOCK_ROCKCHIP_RK3568_CLOCK_DATA_H

#include "../rockchip.h"
#include "../rk3568-cru.h"

#define MFLAGS CLK_MUX_HIWORD_MASK
#define DFLAGS CLK_DIVIDER_HIWORD_MASK
#define GFLAGS (CLK_GATE_HIWORD_MASK|CLK_GATE_SET_TO_DISABLE)

enum rk3568_clock_data_count{
	RK3568_PLL_COUNT=6,
	RK3568_PMU_PLL_COUNT=2,
	RK3568_CPU_CLOCK_COUNT=1,
	RK3568_SOURCE_BRANCH_COUNT=4,
	RK3568_CORE_GPU_DDR_PIPE_BRANCH_COUNT=166,
	RK3568_PHP_USB_MULTIMEDIA_BUS_BRANCH_COUNT=171,
	RK3568_TOP_BUS_BRANCH_COUNT=64,
};

extern const char*const mux_pll_p[1];
extern const char*const mux_armclk_p[2];
extern const char*const mux_usb480m_p[3];
extern const char*const mux_usb480m_phy_p[2];
extern const char*const clk_i2s0_8ch_tx_p[4];
extern const char*const clk_i2s0_8ch_rx_p[4];
extern const char*const clk_i2s1_8ch_tx_p[4];
extern const char*const clk_i2s1_8ch_rx_p[4];
extern const char*const clk_i2s2_2ch_p[4];
extern const char*const clk_i2s3_2ch_tx_p[4];
extern const char*const clk_i2s3_2ch_rx_p[4];
extern const char*const mclk_spdif_8ch_p[2];
extern const char*const sclk_audpwm_p[2];
extern const char*const sclk_uart1_p[3];
extern const char*const sclk_uart2_p[3];
extern const char*const sclk_uart3_p[3];
extern const char*const sclk_uart4_p[3];
extern const char*const sclk_uart5_p[3];
extern const char*const sclk_uart6_p[3];
extern const char*const sclk_uart7_p[3];
extern const char*const sclk_uart8_p[3];
extern const char*const sclk_uart9_p[3];
extern const char*const sclk_uart0_p[3];
extern const char*const clk_rtc32k_pmu_p[3];
extern const char*const mpll_gpll_cpll_npll_p[4];
extern const char*const gpll_cpll_npll_p[3];
extern const char*const npll_gpll_p[2];
extern const char*const cpll_gpll_p[2];
extern const char*const gpll_cpll_p[2];
extern const char*const gpll_cpll_npll_vpll_p[4];
extern const char*const apll_gpll_npll_p[3];
extern const char*const sclk_core_pre_p[2];
extern const char*const gpll150_gpll100_gpll75_xin24m_p[4];
extern const char*const clk_gpu_pre_mux_p[2];
extern const char*const clk_npu_pre_ndft_p[2];
extern const char*const clk_npu_p[2];
extern const char*const dpll_gpll_cpll_p[3];
extern const char*const clk_ddr1x_p[2];
extern const char*const gpll200_gpll150_gpll100_xin24m_p[4];
extern const char*const gpll100_gpll75_gpll50_p[3];
extern const char*const i2s0_mclkout_tx_p[2];
extern const char*const i2s0_mclkout_rx_p[2];
extern const char*const i2s1_mclkout_tx_p[2];
extern const char*const i2s1_mclkout_rx_p[2];
extern const char*const i2s2_mclkout_p[2];
extern const char*const i2s3_mclkout_tx_p[2];
extern const char*const i2s3_mclkout_rx_p[2];
extern const char*const mclk_pdm_p[4];
extern const char*const clk_i2c_p[4];
extern const char*const gpll200_gpll150_gpll100_p[3];
extern const char*const gpll300_gpll200_gpll100_p[3];
extern const char*const clk_nandc_p[4];
extern const char*const sclk_sfc_p[6];
extern const char*const gpll200_gpll150_cpll125_p[3];
extern const char*const cclk_emmc_p[6];
extern const char*const aclk_pipe_p[4];
extern const char*const gpll200_cpll125_p[2];
extern const char*const gpll300_gpll200_gpll100_xin24m_p[4];
extern const char*const clk_sdmmc_p[6];
extern const char*const cpll125_cpll50_cpll25_xin24m_p[4];
extern const char*const clk_gmac_ptp_p[4];
extern const char*const cpll333_gpll300_gpll200_p[3];
extern const char*const cpll_gpll_hpll_p[3];
extern const char*const gpll_usb480m_xin24m_p[4];
extern const char*const gpll300_cpll250_gpll100_xin24m_p[4];
extern const char*const cpll_gpll_hpll_vpll_p[4];
extern const char*const hpll_vpll_gpll_cpll_p[4];
extern const char*const gpll400_cpll333_gpll200_p[3];
extern const char*const gpll100_gpll75_cpll50_xin24m_p[4];
extern const char*const xin24m_gpll100_cpll100_p[3];
extern const char*const gpll_cpll_usb480m_p[3];
extern const char*const gpll100_xin24m_cpll100_p[3];
extern const char*const gpll200_xin24m_cpll100_p[3];
extern const char*const xin24m_32k_p[2];
extern const char*const cpll500_gpll400_gpll300_xin24m_p[4];
extern const char*const gpll400_gpll300_gpll200_xin24m_p[4];
extern const char*const xin24m_cpll100_p[2];
extern const char*const ppll_usb480m_cpll_gpll_p[4];
extern const char*const clk_usbphy0_ref_p[2];
extern const char*const clk_usbphy1_ref_p[2];
extern const char*const clk_mipidsiphy0_ref_p[2];
extern const char*const clk_mipidsiphy1_ref_p[2];
extern const char*const clk_wifi_p[2];
extern const char*const clk_pciephy0_ref_p[2];
extern const char*const clk_pciephy1_ref_p[2];
extern const char*const clk_pciephy2_ref_p[2];
extern const char*const mux_gmac0_p[2];
extern const char*const mux_gmac0_rgmii_speed_p[4];
extern const char*const mux_gmac0_rmii_speed_p[2];
extern const char*const mux_gmac0_rx_tx_p[3];
extern const char*const mux_gmac1_p[2];
extern const char*const mux_gmac1_rgmii_speed_p[4];
extern const char*const mux_gmac1_rmii_speed_p[2];
extern const char*const mux_gmac1_rx_tx_p[3];
extern const char*const clk_hdmi_ref_p[2];
extern const char*const clk_pdpmu_p[2];
extern const char*const clk_mac_2top_p[4];
extern const char*const clk_pwm0_p[2];
extern const char*const aclk_rkvdec_pre_p[2];
extern const char*const clk_rkvdec_core_p[4];

extern struct rockchip_clk_branch rk3568_i2s0_8ch_tx_fracmux;
extern struct rockchip_clk_branch rk3568_i2s0_8ch_rx_fracmux;
extern struct rockchip_clk_branch rk3568_i2s1_8ch_tx_fracmux;
extern struct rockchip_clk_branch rk3568_i2s1_8ch_rx_fracmux;
extern struct rockchip_clk_branch rk3568_i2s2_2ch_fracmux;
extern struct rockchip_clk_branch rk3568_i2s3_2ch_tx_fracmux;
extern struct rockchip_clk_branch rk3568_i2s3_2ch_rx_fracmux;
extern struct rockchip_clk_branch rk3568_spdif_8ch_fracmux;
extern struct rockchip_clk_branch rk3568_audpwm_fracmux;
extern struct rockchip_clk_branch rk3568_uart1_fracmux;
extern struct rockchip_clk_branch rk3568_uart2_fracmux;
extern struct rockchip_clk_branch rk3568_uart3_fracmux;
extern struct rockchip_clk_branch rk3568_uart4_fracmux;
extern struct rockchip_clk_branch rk3568_uart5_fracmux;
extern struct rockchip_clk_branch rk3568_uart6_fracmux;
extern struct rockchip_clk_branch rk3568_uart7_fracmux;
extern struct rockchip_clk_branch rk3568_uart8_fracmux;
extern struct rockchip_clk_branch rk3568_uart9_fracmux;
extern struct rockchip_clk_branch rk3568_uart0_fracmux;
extern struct rockchip_clk_branch rk3568_rtc32k_pmu_fracmux;

extern struct rockchip_pll_clock rk3568_pll_clks[RK3568_PLL_COUNT];
extern struct rockchip_pll_clock rk3568_pmu_pll_clks[RK3568_PMU_PLL_COUNT];
extern const rk_cpu_clock_desc rk3568_cpu_clocks[RK3568_CPU_CLOCK_COUNT];
extern struct rockchip_clk_branch rk3568_clk_branches[RK3568_SOURCE_BRANCH_COUNT];
extern struct rockchip_clk_branch rk3568_core_gpu_ddr_pipe_branches[RK3568_CORE_GPU_DDR_PIPE_BRANCH_COUNT];
extern struct rockchip_clk_branch rk3568_php_usb_multimedia_bus_branches[RK3568_PHP_USB_MULTIMEDIA_BUS_BRANCH_COUNT];
extern struct rockchip_clk_branch rk3568_top_bus_branches[RK3568_TOP_BUS_BRANCH_COUNT];
extern const rk_soc_data rk3568_cru_data;
extern const rk_soc_data rk3568_pmucru_data;

#endif
