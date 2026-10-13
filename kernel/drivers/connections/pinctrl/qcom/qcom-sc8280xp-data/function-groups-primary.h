
/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_CONNECTIONS_PINCTRL_QCOM_QCOM_SC8280XP_DATA_FUNCTION_GROUPS_PRIMARY_H
#define KERNEL_DRIVERS_CONNECTIONS_PINCTRL_QCOM_QCOM_SC8280XP_DATA_FUNCTION_GROUPS_PRIMARY_H

#include"pin-mux-function-data.h"

static const char * const ddr_pxi4_groups[] = {
	"gpio216", "gpio217",
};

static const char * const ddr_pxi5_groups[] = {
	"gpio214", "gpio215",
};

static const char * const ddr_pxi6_groups[] = {
	"gpio79", "gpio218",
};

static const char * const ddr_pxi7_groups[] = {
	"gpio135", "gpio136",
};

static const char * const dp2_hot_groups[] = {
	"gpio20",
};

static const char * const dp3_hot_groups[] = {
	"gpio45",
};

static const char * const edp0_lcd_groups[] = {
	"gpio26",
};

static const char * const edp1_lcd_groups[] = {
	"gpio27",
};

static const char * const edp2_lcd_groups[] = {
	"gpio28",
};

static const char * const edp3_lcd_groups[] = {
	"gpio29",
};

static const char * const edp_hot_groups[] = {
	"gpio2", "gpio3", "gpio6", "gpio7",
};

static const char * const egpio_groups[] = {
	"gpio189", "gpio190", "gpio191", "gpio192", "gpio193", "gpio194",
	"gpio195", "gpio196", "gpio197", "gpio198", "gpio199", "gpio200",
	"gpio201", "gpio202", "gpio203", "gpio204", "gpio205", "gpio206",
	"gpio207", "gpio208", "gpio209", "gpio210", "gpio211", "gpio212",
	"gpio213", "gpio214", "gpio215", "gpio216", "gpio217", "gpio218",
	"gpio219", "gpio220", "gpio221", "gpio222", "gpio223", "gpio224",
	"gpio225", "gpio226", "gpio227",
};

static const char * const emac0_dll_groups[] = {
	"gpio216", "gpio217",
};

static const char * const emac0_mcg0_groups[] = {
	"gpio160",
};

static const char * const emac0_mcg1_groups[] = {
	"gpio161",
};

static const char * const emac0_mcg2_groups[] = {
	"gpio162",
};

static const char * const emac0_mcg3_groups[] = {
	"gpio163",
};

static const char * const emac0_phy_groups[] = {
	"gpio127",
};

static const char * const emac0_ptp_groups[] = {
	"gpio130", "gpio130", "gpio131", "gpio131", "gpio156", "gpio156",
	"gpio157", "gpio157", "gpio158", "gpio158", "gpio159", "gpio159",
};

static const char * const emac1_dll0_groups[] = {
	"gpio215",
};

static const char * const emac1_dll1_groups[] = {
	"gpio218",
};

static const char * const emac1_mcg0_groups[] = {
	"gpio57",
};

static const char * const emac1_mcg1_groups[] = {
	"gpio58",
};

static const char * const emac1_mcg2_groups[] = {
	"gpio68",
};

static const char * const emac1_mcg3_groups[] = {
	"gpio69",
};

static const char * const emac1_phy_groups[] = {
	"gpio54",
};

static const char * const emac1_ptp_groups[] = {
	"gpio55", "gpio55", "gpio56", "gpio56", "gpio93", "gpio93", "gpio94",
	"gpio94", "gpio95", "gpio95", "gpio96", "gpio96",
};

static const char * const gcc_gp1_groups[] = {
	"gpio119", "gpio149",
};

static const char * const gcc_gp2_groups[] = {
	"gpio114", "gpio120",
};

static const char * const gcc_gp3_groups[] = {
	"gpio115", "gpio139",
};

static const char * const gcc_gp4_groups[] = {
	"gpio160", "gpio162",
};

static const char * const gcc_gp5_groups[] = {
	"gpio167", "gpio168",
};

static const char * const hs1_mi2s_groups[] = {
	"gpio208", "gpio209", "gpio210", "gpio211",
};

static const char * const hs2_mi2s_groups[] = {
	"gpio91", "gpio92", "gpio218", "gpio219",
};

static const char * const hs3_mi2s_groups[] = {
	"gpio224", "gpio225", "gpio226", "gpio227",
};

static const char * const ibi_i3c_groups[] = {
	"gpio4", "gpio5", "gpio36", "gpio37", "gpio128", "gpio129", "gpio154",
	"gpio155",
};

static const char * const jitter_bist_groups[] = {
	"gpio140",
};

static const char * const lpass_slimbus_groups[] = {
	"gpio220", "gpio221",
};

static const char * const mdp0_vsync0_groups[] = {
	"gpio1",
};

static const char * const mdp0_vsync1_groups[] = {
	"gpio2",
};

static const char * const mdp0_vsync2_groups[] = {
	"gpio8",
};

static const char * const mdp0_vsync3_groups[] = {
	"gpio9",
};

static const char * const mdp0_vsync4_groups[] = {
	"gpio10",
};

static const char * const mdp0_vsync5_groups[] = {
	"gpio11",
};

static const char * const mdp0_vsync6_groups[] = {
	"gpio12",
};

static const char * const mdp0_vsync7_groups[] = {
	"gpio13",
};

static const char * const mdp0_vsync8_groups[] = {
	"gpio16",
};

static const char * const mdp1_vsync0_groups[] = {
	"gpio17",
};

static const char * const mdp1_vsync1_groups[] = {
	"gpio18",
};

static const char * const mdp1_vsync2_groups[] = {
	"gpio19",
};

static const char * const mdp1_vsync3_groups[] = {
	"gpio20",
};

static const char * const mdp1_vsync4_groups[] = {
	"gpio36",
};

static const char * const mdp1_vsync5_groups[] = {
	"gpio37",
};

static const char * const mdp1_vsync6_groups[] = {
	"gpio38",
};

static const char * const mdp1_vsync7_groups[] = {
	"gpio39",
};

static const char * const mdp1_vsync8_groups[] = {
	"gpio40",
};

static const char * const mdp_vsync_groups[] = {
	"gpio8", "gpio100", "gpio101",
};

static const char * const mi2s0_data0_groups[] = {
	"gpio95",
};

static const char * const mi2s0_data1_groups[] = {
	"gpio96",
};

static const char * const mi2s0_sck_groups[] = {
	"gpio93",
};

static const char * const mi2s0_ws_groups[] = {
	"gpio94",
};

static const char * const mi2s1_data0_groups[] = {
	"gpio222",
};

static const char * const mi2s1_data1_groups[] = {
	"gpio223",
};

static const char * const mi2s1_sck_groups[] = {
	"gpio220",
};

static const char * const mi2s1_ws_groups[] = {
	"gpio221",
};

static const char * const mi2s2_data0_groups[] = {
	"gpio214",
};

static const char * const mi2s2_data1_groups[] = {
	"gpio215",
};

static const char * const mi2s2_sck_groups[] = {
	"gpio212",
};

static const char * const mi2s2_ws_groups[] = {
	"gpio213",
};

static const char * const mi2s_mclk1_groups[] = {
	"gpio80", "gpio216",
};

static const char * const mi2s_mclk2_groups[] = {
	"gpio217",
};

static const char * const pcie2a_clkreq_groups[] = {
	"gpio142",
};

static const char * const pcie2b_clkreq_groups[] = {
	"gpio144",
};

static const char * const pcie3a_clkreq_groups[] = {
	"gpio150",
};

static const char * const pcie3b_clkreq_groups[] = {
	"gpio152",
};

static const char * const pcie4_clkreq_groups[] = {
	"gpio140",
};

static const char * const phase_flag_groups[] = {
	"gpio80", "gpio81", "gpio82", "gpio83", "gpio87", "gpio88", "gpio89",
	"gpio90", "gpio91", "gpio92", "gpio93", "gpio94", "gpio95", "gpio132",
	"gpio144", "gpio145", "gpio146", "gpio147", "gpio195", "gpio196",
	"gpio197", "gpio198", "gpio202", "gpio219", "gpio220", "gpio221",
	"gpio222", "gpio223", "gpio224", "gpio225", "gpio226", "gpio227",
};

static const char * const pll_bist_groups[] = {
	"gpio84",
};

static const char * const pll_clk_groups[] = {
	"gpio84", "gpio86",
};

static const char * const prng_rosc0_groups[] = {
	"gpio189",
};

static const char * const prng_rosc1_groups[] = {
	"gpio191",
};

static const char * const prng_rosc2_groups[] = {
	"gpio193",
};

static const char * const prng_rosc3_groups[] = {
	"gpio194",
};

static const char * const qdss_cti_groups[] = {
	"gpio3", "gpio4", "gpio7", "gpio21", "gpio30", "gpio30", "gpio31",
	"gpio31",
};

static const char * const qdss_gpio_groups[] = {
	"gpio10", "gpio11", "gpio12", "gpio13", "gpio14", "gpio15", "gpio16",
	"gpio17", "gpio80", "gpio96", "gpio115", "gpio116", "gpio117",
	"gpio118", "gpio119", "gpio120", "gpio121", "gpio122", "gpio161",
	"gpio162", "gpio195", "gpio196", "gpio197", "gpio198", "gpio201",
	"gpio202", "gpio206", "gpio207", "gpio212", "gpio213", "gpio214",
	"gpio215", "gpio216", "gpio217", "gpio222", "gpio223",
};

static const char * const qspi_clk_groups[] = {
	"gpio74",
};

static const char * const qspi_cs_groups[] = {
	"gpio75", "gpio81",
};

static const char * const qspi_groups[] = {
	"gpio76", "gpio78", "gpio79",
};

static const char * const qup0_groups[] = {
	"gpio135", "gpio136", "gpio137", "gpio138",
};

static const char * const qup10_groups[] = {
	"gpio22", "gpio23", "gpio24", "gpio25",
};

static const char * const qup11_groups[] = {
	"gpio18", "gpio19", "gpio20", "gpio21",
};

static const char * const qup12_groups[] = {
	"gpio0", "gpio1", "gpio2", "gpio3",
};

static const char * const qup13_groups[] = {
	"gpio26", "gpio27", "gpio28", "gpio29",
};

static const char * const qup14_groups[] = {
	"gpio4", "gpio5", "gpio6", "gpio7",
};

static const char * const qup15_groups[] = {
	"gpio36", "gpio37", "gpio38", "gpio39",
};

static const char * const qup16_groups[] = {
	"gpio70", "gpio71", "gpio72", "gpio73",
};

static const char * const qup17_groups[] = {
	"gpio61", "gpio62", "gpio63", "gpio64",
};

static const char * const qup18_groups[] = {
	"gpio66", "gpio67", "gpio68", "gpio69",
};

static const char * const qup19_groups[] = {
	"gpio55", "gpio56", "gpio57", "gpio58",
};

static const char * const qup1_groups[] = {
	"gpio158", "gpio159", "gpio160", "gpio161",
};

static const char * const qup20_groups[] = {
	"gpio87", "gpio88", "gpio89", "gpio90", "gpio91", "gpio92", "gpio110",
};

static const char * const qup21_groups[] = {
	"gpio81", "gpio82", "gpio83", "gpio84",
};

static const char * const qup22_groups[] = {
	"gpio83", "gpio84", "gpio85", "gpio86",
};

static const char * const qup23_groups[] = {
	"gpio59", "gpio60", "gpio61", "gpio62",
};

static const char * const qup2_groups[] = {
	"gpio121", "gpio122", "gpio123", "gpio124",
};

#endif
