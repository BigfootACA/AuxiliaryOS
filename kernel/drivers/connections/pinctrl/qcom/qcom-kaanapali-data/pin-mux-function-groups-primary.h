/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries. */
#ifndef KERNEL_DRIVERS_CONNECTIONS_PINCTRL_QCOM_QCOM_KAANAPALI_DATA_PIN_MUX_FUNCTION_GROUPS_PRIMARY_H
#define KERNEL_DRIVERS_CONNECTIONS_PINCTRL_QCOM_QCOM_KAANAPALI_DATA_PIN_MUX_FUNCTION_GROUPS_PRIMARY_H

#include"pin-data-primary.h"

DECLARE_MSM_GPIO_PINS(119);
DECLARE_MSM_GPIO_PINS(120);
DECLARE_MSM_GPIO_PINS(121);
DECLARE_MSM_GPIO_PINS(122);
DECLARE_MSM_GPIO_PINS(123);
DECLARE_MSM_GPIO_PINS(124);
DECLARE_MSM_GPIO_PINS(125);
DECLARE_MSM_GPIO_PINS(126);
DECLARE_MSM_GPIO_PINS(127);
DECLARE_MSM_GPIO_PINS(128);
DECLARE_MSM_GPIO_PINS(129);
DECLARE_MSM_GPIO_PINS(130);
DECLARE_MSM_GPIO_PINS(131);
DECLARE_MSM_GPIO_PINS(132);
DECLARE_MSM_GPIO_PINS(133);
DECLARE_MSM_GPIO_PINS(134);
DECLARE_MSM_GPIO_PINS(135);
DECLARE_MSM_GPIO_PINS(136);
DECLARE_MSM_GPIO_PINS(137);
DECLARE_MSM_GPIO_PINS(138);
DECLARE_MSM_GPIO_PINS(139);
DECLARE_MSM_GPIO_PINS(140);
DECLARE_MSM_GPIO_PINS(141);
DECLARE_MSM_GPIO_PINS(142);
DECLARE_MSM_GPIO_PINS(143);
DECLARE_MSM_GPIO_PINS(144);
DECLARE_MSM_GPIO_PINS(145);
DECLARE_MSM_GPIO_PINS(146);
DECLARE_MSM_GPIO_PINS(147);
DECLARE_MSM_GPIO_PINS(148);
DECLARE_MSM_GPIO_PINS(149);
DECLARE_MSM_GPIO_PINS(150);
DECLARE_MSM_GPIO_PINS(151);
DECLARE_MSM_GPIO_PINS(152);
DECLARE_MSM_GPIO_PINS(153);
DECLARE_MSM_GPIO_PINS(154);
DECLARE_MSM_GPIO_PINS(155);
DECLARE_MSM_GPIO_PINS(156);
DECLARE_MSM_GPIO_PINS(157);
DECLARE_MSM_GPIO_PINS(158);
DECLARE_MSM_GPIO_PINS(159);
DECLARE_MSM_GPIO_PINS(160);
DECLARE_MSM_GPIO_PINS(161);
DECLARE_MSM_GPIO_PINS(162);
DECLARE_MSM_GPIO_PINS(163);
DECLARE_MSM_GPIO_PINS(164);
DECLARE_MSM_GPIO_PINS(165);
DECLARE_MSM_GPIO_PINS(166);
DECLARE_MSM_GPIO_PINS(167);
DECLARE_MSM_GPIO_PINS(168);
DECLARE_MSM_GPIO_PINS(169);
DECLARE_MSM_GPIO_PINS(170);
DECLARE_MSM_GPIO_PINS(171);
DECLARE_MSM_GPIO_PINS(172);
DECLARE_MSM_GPIO_PINS(173);
DECLARE_MSM_GPIO_PINS(174);
DECLARE_MSM_GPIO_PINS(175);
DECLARE_MSM_GPIO_PINS(176);
DECLARE_MSM_GPIO_PINS(177);
DECLARE_MSM_GPIO_PINS(178);
DECLARE_MSM_GPIO_PINS(179);
DECLARE_MSM_GPIO_PINS(180);
DECLARE_MSM_GPIO_PINS(181);
DECLARE_MSM_GPIO_PINS(182);
DECLARE_MSM_GPIO_PINS(183);
DECLARE_MSM_GPIO_PINS(184);
DECLARE_MSM_GPIO_PINS(185);
DECLARE_MSM_GPIO_PINS(186);
DECLARE_MSM_GPIO_PINS(187);
DECLARE_MSM_GPIO_PINS(188);
DECLARE_MSM_GPIO_PINS(189);
DECLARE_MSM_GPIO_PINS(190);
DECLARE_MSM_GPIO_PINS(191);
DECLARE_MSM_GPIO_PINS(192);
DECLARE_MSM_GPIO_PINS(193);
DECLARE_MSM_GPIO_PINS(194);
DECLARE_MSM_GPIO_PINS(195);
DECLARE_MSM_GPIO_PINS(196);
DECLARE_MSM_GPIO_PINS(197);
DECLARE_MSM_GPIO_PINS(198);
DECLARE_MSM_GPIO_PINS(199);
DECLARE_MSM_GPIO_PINS(200);
DECLARE_MSM_GPIO_PINS(201);
DECLARE_MSM_GPIO_PINS(202);
DECLARE_MSM_GPIO_PINS(203);
DECLARE_MSM_GPIO_PINS(204);
DECLARE_MSM_GPIO_PINS(205);
DECLARE_MSM_GPIO_PINS(206);
DECLARE_MSM_GPIO_PINS(207);
DECLARE_MSM_GPIO_PINS(208);
DECLARE_MSM_GPIO_PINS(209);
DECLARE_MSM_GPIO_PINS(210);
DECLARE_MSM_GPIO_PINS(211);
DECLARE_MSM_GPIO_PINS(212);
DECLARE_MSM_GPIO_PINS(213);
DECLARE_MSM_GPIO_PINS(214);
DECLARE_MSM_GPIO_PINS(215);
DECLARE_MSM_GPIO_PINS(216);

enum kaanapali_functions {
	msm_mux_gpio,
	msm_mux_aoss_cti,
	msm_mux_atest_char,
	msm_mux_atest_usb,
	msm_mux_audio_ext_mclk0,
	msm_mux_audio_ext_mclk1,
	msm_mux_audio_ref_clk,
	msm_mux_cam_asc_mclk2,
	msm_mux_cam_asc_mclk4,
	msm_mux_cam_mclk,
	msm_mux_cci_async_in,
	msm_mux_cci_i2c_scl,
	msm_mux_cci_i2c_sda,
	msm_mux_cci_timer,
	msm_mux_cmu_rng,
	msm_mux_coex_uart1_rx,
	msm_mux_coex_uart1_tx,
	msm_mux_coex_uart2_rx,
	msm_mux_coex_uart2_tx,
	msm_mux_dbg_out_clk,
	msm_mux_ddr_bist_complete,
	msm_mux_ddr_bist_fail,
	msm_mux_ddr_bist_start,
	msm_mux_ddr_bist_stop,
	msm_mux_ddr_pxi0,
	msm_mux_ddr_pxi1,
	msm_mux_ddr_pxi2,
	msm_mux_ddr_pxi3,
	msm_mux_dp_hot,
	msm_mux_egpio,
	msm_mux_gcc_gp1,
	msm_mux_gcc_gp2,
	msm_mux_gcc_gp3,
	msm_mux_gnss_adc0,
	msm_mux_gnss_adc1,
	msm_mux_i2chub0_se0,
	msm_mux_i2chub0_se1,
	msm_mux_i2chub0_se2,
	msm_mux_i2chub0_se3,
	msm_mux_i2chub0_se4,
	msm_mux_i2s0_data0,
	msm_mux_i2s0_data1,
	msm_mux_i2s0_sck,
	msm_mux_i2s0_ws,
	msm_mux_i2s1_data0,
	msm_mux_i2s1_data1,
	msm_mux_i2s1_sck,
	msm_mux_i2s1_ws,
	msm_mux_ibi_i3c,
	msm_mux_jitter_bist,
	msm_mux_mdp_esync0_out,
	msm_mux_mdp_esync1_out,
	msm_mux_mdp_vsync,
	msm_mux_mdp_vsync0_out,
	msm_mux_mdp_vsync1_out,
	msm_mux_mdp_vsync2_out,
	msm_mux_mdp_vsync3_out,
	msm_mux_mdp_vsync5_out,
	msm_mux_mdp_vsync_e,
	msm_mux_nav_gpio0,
	msm_mux_nav_gpio1,
	msm_mux_nav_gpio2,
	msm_mux_nav_gpio3,
	msm_mux_pcie0_clk_req_n,
	msm_mux_phase_flag,
	msm_mux_pll_bist_sync,
	msm_mux_pll_clk_aux,
	msm_mux_prng_rosc0,
	msm_mux_prng_rosc1,
	msm_mux_prng_rosc2,
	msm_mux_prng_rosc3,
	msm_mux_qdss_cti,
	msm_mux_qdss_gpio_traceclk,
	msm_mux_qdss_gpio_tracectl,
	msm_mux_qdss_gpio_tracedata,
	msm_mux_qlink_big_enable,
	msm_mux_qlink_big_request,
	msm_mux_qlink_little_enable,
	msm_mux_qlink_little_request,
	msm_mux_qlink_wmss,
	msm_mux_qspi0,
	msm_mux_qspi1,
	msm_mux_qspi2,
	msm_mux_qspi3,
	msm_mux_qspi_clk,
	msm_mux_qspi_cs,
	msm_mux_qup1_se0,
	msm_mux_qup1_se1,
	msm_mux_qup1_se2,
	msm_mux_qup1_se3,
	msm_mux_qup1_se4,
	msm_mux_qup1_se5,
	msm_mux_qup1_se6,
	msm_mux_qup1_se7,
	msm_mux_qup2_se0,
	msm_mux_qup2_se1,
	msm_mux_qup2_se2,
	msm_mux_qup2_se3,
	msm_mux_qup2_se4,
	msm_mux_qup3_se0,
	msm_mux_qup3_se1,
	msm_mux_qup3_se2,
	msm_mux_qup3_se3,
	msm_mux_qup3_se4,
	msm_mux_qup3_se5,
	msm_mux_qup4_se0,
	msm_mux_qup4_se1,
	msm_mux_qup4_se2,
	msm_mux_qup4_se3,
	msm_mux_qup4_se4,
	msm_mux_sd_write_protect,
	msm_mux_sdc40,
	msm_mux_sdc41,
	msm_mux_sdc42,
	msm_mux_sdc43,
	msm_mux_sdc4_clk,
	msm_mux_sdc4_cmd,
	msm_mux_sys_throttle,
	msm_mux_tb_trig_sdc2,
	msm_mux_tb_trig_sdc4,
	msm_mux_tmess_prng0,
	msm_mux_tmess_prng1,
	msm_mux_tmess_prng2,
	msm_mux_tmess_prng3,
	msm_mux_tsense_pwm1,
	msm_mux_tsense_pwm2,
	msm_mux_tsense_pwm3,
	msm_mux_tsense_pwm4,
	msm_mux_tsense_pwm5,
	msm_mux_tsense_pwm6,
	msm_mux_tsense_pwm7,
	msm_mux_uim0_clk,
	msm_mux_uim0_data,
	msm_mux_uim0_present,
	msm_mux_uim0_reset,
	msm_mux_uim1_clk,
	msm_mux_uim1_data,
	msm_mux_uim1_present,
	msm_mux_uim1_reset,
	msm_mux_usb0_hs,
	msm_mux_usb_phy,
	msm_mux_vfr_0,
	msm_mux_vfr_1,
	msm_mux_vsense_trigger_mirnat,
	msm_mux_wcn_sw,
	msm_mux_wcn_sw_ctrl,
	msm_mux__,
};

static const char *const gpio_groups[] = {
	"gpio0", "gpio1", "gpio2", "gpio3", "gpio4", "gpio5", "gpio6", "gpio7",
	"gpio8", "gpio9", "gpio10", "gpio11", "gpio12", "gpio13", "gpio14",
	"gpio15", "gpio16", "gpio17", "gpio18", "gpio19", "gpio20", "gpio21",
	"gpio22", "gpio23", "gpio24", "gpio25", "gpio26", "gpio27", "gpio28",
	"gpio29", "gpio30", "gpio31", "gpio32", "gpio33", "gpio34", "gpio35",
	"gpio36", "gpio37", "gpio38", "gpio39", "gpio40", "gpio41", "gpio42",
	"gpio43", "gpio44", "gpio45", "gpio46", "gpio47", "gpio48", "gpio49",
	"gpio50", "gpio51", "gpio52", "gpio53", "gpio54", "gpio55", "gpio56",
	"gpio57", "gpio58", "gpio59", "gpio60", "gpio61", "gpio62", "gpio63",
	"gpio64", "gpio65", "gpio66", "gpio67", "gpio68", "gpio69", "gpio70",
	"gpio71", "gpio72", "gpio73", "gpio74", "gpio75", "gpio76", "gpio77",
	"gpio78", "gpio79", "gpio80", "gpio81", "gpio82", "gpio83", "gpio84",
	"gpio85", "gpio86", "gpio87", "gpio88", "gpio89", "gpio90", "gpio91",
	"gpio92", "gpio93", "gpio94", "gpio95", "gpio96", "gpio97", "gpio98",
	"gpio99", "gpio100", "gpio101", "gpio102", "gpio103", "gpio104", "gpio105",
	"gpio106", "gpio107", "gpio108", "gpio109", "gpio110", "gpio111", "gpio112",
	"gpio113", "gpio114", "gpio115", "gpio116", "gpio117", "gpio118", "gpio119",
	"gpio120", "gpio121", "gpio122", "gpio123", "gpio124", "gpio125", "gpio126",
	"gpio127", "gpio128", "gpio129", "gpio130", "gpio131", "gpio132", "gpio133",
	"gpio134", "gpio135", "gpio136", "gpio137", "gpio138", "gpio139", "gpio140",
	"gpio141", "gpio142", "gpio143", "gpio144", "gpio145", "gpio146", "gpio147",
	"gpio148", "gpio149", "gpio150", "gpio151", "gpio152", "gpio153", "gpio154",
	"gpio155", "gpio156", "gpio157", "gpio158", "gpio159", "gpio160", "gpio161",
	"gpio162", "gpio163", "gpio164", "gpio165", "gpio166", "gpio167", "gpio168",
	"gpio169", "gpio170", "gpio171", "gpio172", "gpio173", "gpio174", "gpio175",
	"gpio176", "gpio177", "gpio178", "gpio179", "gpio180", "gpio181", "gpio182",
	"gpio183", "gpio184", "gpio185", "gpio186", "gpio187", "gpio188", "gpio189",
	"gpio190", "gpio191", "gpio192", "gpio193", "gpio194", "gpio195", "gpio196",
	"gpio197", "gpio198", "gpio199", "gpio200", "gpio201", "gpio202", "gpio203",
	"gpio204", "gpio205", "gpio206", "gpio207", "gpio208", "gpio209", "gpio210",
	"gpio211", "gpio212", "gpio213", "gpio214", "gpio215", "gpio216",
};

static const char *const aoss_cti_groups[] = {
	"gpio74", "gpio75", "gpio76", "gpio77",
};

static const char *const atest_char_groups[] = {
	"gpio126", "gpio127", "gpio128", "gpio129", "gpio133",
};

static const char *const atest_usb_groups[] = {
	"gpio70", "gpio71", "gpio72", "gpio73", "gpio129",
};

static const char *const audio_ext_mclk0_groups[] = {
	"gpio121",
};

static const char *const audio_ext_mclk1_groups[] = {
	"gpio120",
};

static const char *const audio_ref_clk_groups[] = {
	"gpio120",
};

static const char *const cam_asc_mclk2_groups[] = {
	"gpio91",
};

static const char *const cam_asc_mclk4_groups[] = {
	"gpio93",
};

static const char *const cam_mclk_groups[] = {
	"gpio89", "gpio90", "gpio92", "gpio94", "gpio95", "gpio96",
};

static const char *const cci_async_in_groups[] = {
	"gpio10", "gpio11", "gpio15",
};

static const char *const cci_i2c_scl_groups[] = {
	"gpio110", "gpio112", "gpio114", "gpio116", "gpio149", "gpio160",
};

static const char *const cci_i2c_sda_groups[] = {
	"gpio107", "gpio108", "gpio109", "gpio111", "gpio113", "gpio115",
};

static const char *const cci_timer_groups[] = {
	"gpio105", "gpio106", "gpio107", "gpio159", "gpio160",
};

static const char *const cmu_rng_groups[] = {
	"gpio40", "gpio41", "gpio42", "gpio43", "gpio144", "gpio145", "gpio146",
	"gpio147",
};

static const char *const coex_uart1_rx_groups[] = {
	"gpio144",
};

static const char *const coex_uart1_tx_groups[] = {
	"gpio145",
};

static const char *const coex_uart2_rx_groups[] = {
	"gpio146",
};

static const char *const coex_uart2_tx_groups[] = {
	"gpio147",
};

static const char *const dbg_out_clk_groups[] = {
	"gpio42",
};

static const char *const ddr_bist_complete_groups[] = {
	"gpio44",
};

static const char *const ddr_bist_fail_groups[] = {
	"gpio40",
};

static const char *const ddr_bist_start_groups[] = {
	"gpio41",
};

static const char *const ddr_bist_stop_groups[] = {
	"gpio45",
};

static const char *const ddr_pxi0_groups[] = {
	"gpio54", "gpio55",
};

static const char *const ddr_pxi1_groups[] = {
	"gpio44", "gpio45",
};

static const char *const ddr_pxi2_groups[] = {
	"gpio43", "gpio52",
};

static const char *const ddr_pxi3_groups[] = {
	"gpio46", "gpio53",
};

static const char *const dp_hot_groups[] = {
	"gpio47",
};

static const char *const egpio_groups[] = {
	"gpio0", "gpio1", "gpio2", "gpio3", "gpio4", "gpio5", "gpio6", "gpio7",
	"gpio28", "gpio29", "gpio48", "gpio49", "gpio50", "gpio51", "gpio163",
	"gpio164", "gpio165", "gpio166", "gpio167", "gpio168", "gpio169", "gpio170",
	"gpio171", "gpio172", "gpio173", "gpio174", "gpio175", "gpio176", "gpio177",
	"gpio178", "gpio179", "gpio180", "gpio181", "gpio182", "gpio183", "gpio184",
	"gpio185", "gpio186", "gpio187", "gpio188", "gpio189", "gpio190", "gpio191",
	"gpio192", "gpio193", "gpio194", "gpio195", "gpio196", "gpio197", "gpio198",
	"gpio199", "gpio200", "gpio201", "gpio202", "gpio203", "gpio204", "gpio205",
	"gpio206", "gpio207", "gpio208", "gpio209", "gpio210", "gpio211", "gpio212",
	"gpio213", "gpio214", "gpio215", "gpio216",
};

static const char *const gcc_gp1_groups[] = {
	"gpio130", "gpio158",
};

static const char *const gcc_gp2_groups[] = {
	"gpio86", "gpio131",
};

static const char *const gcc_gp3_groups[] = {
	"gpio87", "gpio132",
};

static const char *const gnss_adc0_groups[] = {
	"gpio40", "gpio41",
};

static const char *const gnss_adc1_groups[] = {
	"gpio42", "gpio77",
};

static const char *const i2chub0_se0_groups[] = {
	"gpio66", "gpio67",
};

static const char *const i2chub0_se1_groups[] = {
	"gpio78", "gpio79",
};

static const char *const i2chub0_se2_groups[] = {
	"gpio68", "gpio69",
};

static const char *const i2chub0_se3_groups[] = {
	"gpio70", "gpio71",
};

static const char *const i2chub0_se4_groups[] = {
	"gpio72", "gpio73",
};

static const char *const i2s0_data0_groups[] = {
	"gpio123",
};

static const char *const i2s0_data1_groups[] = {
	"gpio124",
};

static const char *const i2s0_sck_groups[] = {
	"gpio122",
};

static const char *const i2s0_ws_groups[] = {
	"gpio125",
};

static const char *const i2s1_data0_groups[] = {
	"gpio118",
};

static const char *const i2s1_data1_groups[] = {
	"gpio120",
};

static const char *const i2s1_sck_groups[] = {
	"gpio117",
};

static const char *const i2s1_ws_groups[] = {
	"gpio119",
};

static const char *const ibi_i3c_groups[] = {
	"gpio0", "gpio1", "gpio4", "gpio5", "gpio8", "gpio9", "gpio12", "gpio13",
	"gpio28", "gpio29", "gpio32", "gpio33", "gpio36", "gpio37", "gpio48",
	"gpio49", "gpio60", "gpio61",
};

static const char *const jitter_bist_groups[] = {
	"gpio73",
};

static const char *const mdp_esync0_out_groups[] = {
	"gpio88",
};

static const char *const mdp_esync1_out_groups[] = {
	"gpio100",
};

static const char *const mdp_vsync_groups[] = {
	"gpio86", "gpio87", "gpio97", "gpio98",
};

static const char *const mdp_vsync0_out_groups[] = {
	"gpio86",
};

static const char *const mdp_vsync1_out_groups[] = {
	"gpio86",
};

static const char *const mdp_vsync2_out_groups[] = {
	"gpio87",
};

static const char *const mdp_vsync3_out_groups[] = {
	"gpio87",
};

static const char *const mdp_vsync5_out_groups[] = {
	"gpio87",
};

static const char *const mdp_vsync_e_groups[] = {
	"gpio88",
};

static const char *const nav_gpio0_groups[] = {
	"gpio150",
};

static const char *const nav_gpio1_groups[] = {
	"gpio151",
};

static const char *const nav_gpio2_groups[] = {
	"gpio148",
};

static const char *const nav_gpio3_groups[] = {
	"gpio150",
};

static const char *const pcie0_clk_req_n_groups[] = {
	"gpio103",
};

static const char *const phase_flag_groups[] = {
	"gpio117", "gpio118", "gpio119", "gpio123", "gpio124", "gpio125", "gpio169",
	"gpio170", "gpio171", "gpio172", "gpio173", "gpio175", "gpio176", "gpio179",
	"gpio180", "gpio181", "gpio184", "gpio185", "gpio192", "gpio196", "gpio197",
	"gpio198", "gpio199", "gpio204", "gpio206", "gpio207", "gpio208", "gpio210",
	"gpio211", "gpio214", "gpio215", "gpio216",
};

static const char *const pll_bist_sync_groups[] = {
	"gpio104",
};

static const char *const pll_clk_aux_groups[] = {
	"gpio94",
};

static const char *const prng_rosc0_groups[] = {
	"gpio85",
};

static const char *const prng_rosc1_groups[] = {
	"gpio64",
};

static const char *const prng_rosc2_groups[] = {
	"gpio65",
};

static const char *const prng_rosc3_groups[] = {
	"gpio66",
};

static const char *const qdss_cti_groups[] = {
	"gpio27", "gpio31", "gpio72", "gpio73", "gpio82", "gpio83", "gpio155",
	"gpio158",
};

static const char *const qdss_gpio_traceclk_groups[] = {
	"gpio128",
};

static const char *const qdss_gpio_tracectl_groups[] = {
	"gpio127",
};

static const char *const qdss_gpio_tracedata_groups[] = {
	"gpio38", "gpio39", "gpio40", "gpio41", "gpio42", "gpio43", "gpio62",
	"gpio63", "gpio68", "gpio69", "gpio126", "gpio129", "gpio130", "gpio131",
	"gpio132", "gpio133",
};

static const char *const qlink_big_enable_groups[] = {
	"gpio156",
};

static const char *const qlink_big_request_groups[] = {
	"gpio155",
};

static const char *const qlink_little_enable_groups[] = {
	"gpio153",
};

static const char *const qlink_little_request_groups[] = {
	"gpio152",
};

static const char *const qlink_wmss_groups[] = {
	"gpio154",
};

static const char *const qspi0_groups[] = {
	"gpio80",
};

static const char *const qspi1_groups[] = {
	"gpio147",
};

static const char *const qspi2_groups[] = {
	"gpio81",
};

static const char *const qspi3_groups[] = {
	"gpio82",
};

static const char *const qspi_clk_groups[] = {
	"gpio83",
};

static const char *const qspi_cs_groups[] = {
	"gpio146", "gpio148",
};

static const char *const qup1_se0_groups[] = {
	"gpio80", "gpio81", "gpio82", "gpio83",
};

static const char *const qup1_se1_groups[] = {
	"gpio74", "gpio75", "gpio76", "gpio77",
};

static const char *const qup1_se2_groups[] = {
	"gpio40", "gpio41", "gpio42", "gpio43", "gpio130", "gpio131", "gpio132",
};

static const char *const qup1_se3_groups[] = {
	"gpio44", "gpio45", "gpio46", "gpio47",
};

static const char *const qup1_se4_groups[] = {
	"gpio36", "gpio37", "gpio38", "gpio39",
};

static const char *const qup1_se5_groups[] = {
	"gpio52", "gpio53", "gpio54", "gpio55",
};

static const char *const qup1_se6_groups[] = {
	"gpio56", "gpio57", "gpio58", "gpio59",
};

static const char *const qup1_se7_groups[] = {
	"gpio60", "gpio61", "gpio62", "gpio63",
};

static const char *const qup2_se0_groups[] = {
	"gpio0", "gpio1", "gpio2", "gpio3",
};

static const char *const qup2_se1_groups[] = {
	"gpio4", "gpio5", "gpio6", "gpio7",
};

static const char *const qup2_se2_groups[] = {
	"gpio117", "gpio118", "gpio119", "gpio120",
};

static const char *const qup2_se3_groups[] = {
	"gpio122", "gpio123", "gpio124", "gpio125",
};

static const char *const qup2_se4_groups[] = {
	"gpio208", "gpio209",
};

static const char *const qup3_se0_groups[] = {
	"gpio64", "gpio65",
};

static const char *const qup3_se1_groups[] = {
	"gpio8", "gpio9", "gpio10", "gpio11", "gpio12", "gpio13", "gpio15",
};

static const char *const qup3_se2_groups[] = {
	"gpio12", "gpio13", "gpio14", "gpio15",
};

static const char *const qup3_se3_groups[] = {
	"gpio16", "gpio17", "gpio18", "gpio19",
};

static const char *const qup3_se4_groups[] = {
	"gpio20", "gpio21", "gpio22", "gpio23",
};

static const char *const qup3_se5_groups[] = {
	"gpio24", "gpio25", "gpio26", "gpio27",
};

static const char *const qup4_se0_groups[] = {
	"gpio48", "gpio49", "gpio50", "gpio51",
};

static const char *const qup4_se1_groups[] = {
	"gpio28", "gpio29", "gpio30", "gpio31",
};

static const char *const qup4_se2_groups[] = {
	"gpio32", "gpio33", "gpio34", "gpio35",
};

static const char *const qup4_se3_groups[] = {
	"gpio84", "gpio121",
};

static const char *const qup4_se4_groups[] = {
	"gpio161", "gpio162",
};

static const char *const sd_write_protect_groups[] = {
	"gpio85",
};

static const char *const sdc40_groups[] = {
	"gpio80",
};

static const char *const sdc41_groups[] = {
	"gpio147",
};

static const char *const sdc42_groups[] = {
	"gpio81",
};

static const char *const sdc43_groups[] = {
	"gpio82",
};

static const char *const sdc4_clk_groups[] = {
	"gpio83",
};

static const char *const sdc4_cmd_groups[] = {
	"gpio148",
};

static const char *const sys_throttle_groups[] = {
	"gpio99",
};

static const char *const tb_trig_sdc2_groups[] = {
	"gpio88",
};

static const char *const tb_trig_sdc4_groups[] = {
	"gpio146",
};

static const char *const tmess_prng0_groups[] = {
	"gpio85",
};

static const char *const tmess_prng1_groups[] = {
	"gpio64",
};

static const char *const tmess_prng2_groups[] = {
	"gpio65",
};

static const char *const tmess_prng3_groups[] = {
	"gpio66",
};

static const char *const tsense_pwm1_groups[] = {
	"gpio87",
};

static const char *const tsense_pwm2_groups[] = {
	"gpio10",
};

static const char *const tsense_pwm3_groups[] = {
	"gpio97",
};

static const char *const tsense_pwm4_groups[] = {
	"gpio99",
};

static const char *const tsense_pwm5_groups[] = {
	"gpio105",
};

static const char *const tsense_pwm6_groups[] = {
	"gpio106",
};

static const char *const tsense_pwm7_groups[] = {
	"gpio159",
};

static const char *const uim0_clk_groups[] = {
	"gpio127",
};

static const char *const uim0_data_groups[] = {
	"gpio126",
};

static const char *const uim0_present_groups[] = {
	"gpio129",
};

static const char *const uim0_reset_groups[] = {
	"gpio128",
};

static const char *const uim1_clk_groups[] = {
	"gpio37", "gpio55", "gpio71", "gpio131",
};

static const char *const uim1_data_groups[] = {
	"gpio36", "gpio54", "gpio70", "gpio130",
};

static const char *const uim1_present_groups[] = {
	"gpio133",
};

static const char *const uim1_reset_groups[] = {
	"gpio39", "gpio56", "gpio72", "gpio132",
};

static const char *const usb0_hs_groups[] = {
	"gpio79",
};

static const char *const usb_phy_groups[] = {
	"gpio59", "gpio60",
};

static const char *const vfr_0_groups[] = {
	"gpio146",
};

static const char *const vfr_1_groups[] = {
	"gpio151",
};

static const char *const vsense_trigger_mirnat_groups[] = {
	"gpio59",
};

static const char *const wcn_sw_groups[] = {
	"gpio19",
};

static const char *const wcn_sw_ctrl_groups[] = {
	"gpio18",
};

#endif
