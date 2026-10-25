/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_CONNECTIONS_PINCTRL_QCOM_QCOM_SM8550_DATA_PIN_DATA_H
#define KERNEL_DRIVERS_CONNECTIONS_PINCTRL_QCOM_QCOM_SM8550_DATA_PIN_DATA_H

/* Adapted from Linux mainline drivers/pinctrl/qcom/pinctrl-sm8550.c. */
#include"../qcom-msm.h"
#define REG_SIZE 0x1000

#define SM8550_GPIO_PINS(X) \
	X(0) X(1) X(2) X(3) X(4) X(5) X(6) X(7) X(8) X(9) \
	X(10) X(11) X(12) X(13) X(14) X(15) X(16) X(17) X(18) X(19) \
	X(20) X(21) X(22) X(23) X(24) X(25) X(26) X(27) X(28) X(29) \
	X(30) X(31) X(32) X(33) X(34) X(35) X(36) X(37) X(38) X(39) \
	X(40) X(41) X(42) X(43) X(44) X(45) X(46) X(47) X(48) X(49) \
	X(50) X(51) X(52) X(53) X(54) X(55) X(56) X(57) X(58) X(59) \
	X(60) X(61) X(62) X(63) X(64) X(65) X(66) X(67) X(68) X(69) \
	X(70) X(71) X(72) X(73) X(74) X(75) X(76) X(77) X(78) X(79) \
	X(80) X(81) X(82) X(83) X(84) X(85) X(86) X(87) X(88) X(89) \
	X(90) X(91) X(92) X(93) X(94) X(95) X(96) X(97) X(98) X(99) \
	X(100) X(101) X(102) X(103) X(104) X(105) X(106) X(107) X(108) X(109) \
	X(110) X(111) X(112) X(113) X(114) X(115) X(116) X(117) X(118) X(119) \
	X(120) X(121) X(122) X(123) X(124) X(125) X(126) X(127) X(128) X(129) \
	X(130) X(131) X(132) X(133) X(134) X(135) X(136) X(137) X(138) X(139) \
	X(140) X(141) X(142) X(143) X(144) X(145) X(146) X(147) X(148) X(149) \
	X(150) X(151) X(152) X(153) X(154) X(155) X(156) X(157) X(158) X(159) \
	X(160) X(161) X(162) X(163) X(164) X(165) X(166) X(167) X(168) X(169) \
	X(170) X(171) X(172) X(173) X(174) X(175) X(176) X(177) X(178) X(179) \
	X(180) X(181) X(182) X(183) X(184) X(185) X(186) X(187) X(188) X(189) \
	X(190) X(191) X(192) X(193) X(194) X(195) X(196) X(197) X(198) X(199) \
	X(200) X(201) X(202) X(203) X(204) X(205) X(206) X(207) X(208) X(209)

#define SM8550_GPIO_FUNCTION_LIST(X) \
	X(aon_cci) X(aoss_cti) X(atest_char) X(atest_usb) X(audio_ext_mclk0) \
	X(audio_ext_mclk1) X(audio_ref_clk) X(cam_aon_mclk4) X(cam_mclk) X(cci_async_in) \
	X(cci_i2c_scl) X(cci_i2c_sda) X(cci_timer) X(cmu_rng) X(coex_uart1_rx) \
	X(coex_uart1_tx) X(coex_uart2_rx) X(coex_uart2_tx) X(cri_trng) X(dbg_out_clk) \
	X(ddr_bist_complete) X(ddr_bist_fail) X(ddr_bist_start) X(ddr_bist_stop) X(ddr_pxi0) \
	X(ddr_pxi1) X(ddr_pxi2) X(ddr_pxi3) X(dp_hot) X(gcc_gp1) \
	X(gcc_gp2) X(gcc_gp3) X(i2chub0_se0) X(i2chub0_se1) X(i2chub0_se2) \
	X(i2chub0_se3) X(i2chub0_se4) X(i2chub0_se5) X(i2chub0_se6) X(i2chub0_se7) \
	X(i2chub0_se8) X(i2chub0_se9) X(i2s0_data0) X(i2s0_data1) X(i2s0_sck) \
	X(i2s0_ws) X(i2s1_data0) X(i2s1_data1) X(i2s1_sck) X(i2s1_ws) \
	X(ibi_i3c) X(jitter_bist) X(mdp_vsync) X(mdp_vsync0_out) X(mdp_vsync1_out) \
	X(mdp_vsync2_out) X(mdp_vsync3_out) X(mdp_vsync_e) X(nav_gpio0) X(nav_gpio1) \
	X(nav_gpio2) X(pcie0_clk_req_n) X(pcie1_clk_req_n) X(phase_flag) X(pll_bist_sync) \
	X(pll_clk_aux) X(prng_rosc0) X(prng_rosc1) X(prng_rosc2) X(prng_rosc3) \
	X(qdss_cti) X(qdss_gpio) X(qlink0_enable) X(qlink0_request) X(qlink0_wmss) \
	X(qlink1_enable) X(qlink1_request) X(qlink1_wmss) X(qlink2_enable) X(qlink2_request) \
	X(qlink2_wmss) X(qspi0) X(qspi1) X(qspi2) X(qspi3) \
	X(qspi_clk) X(qspi_cs) X(qup1_se0) X(qup1_se1) X(qup1_se2) \
	X(qup1_se3) X(qup1_se4) X(qup1_se5) X(qup1_se6) X(qup1_se7) \
	X(qup2_se0) X(qup2_se0_l0_mira) X(qup2_se0_l0_mirb) X(qup2_se0_l1_mira) X(qup2_se0_l1_mirb) \
	X(qup2_se0_l2_mira) X(qup2_se0_l2_mirb) X(qup2_se0_l3_mira) X(qup2_se0_l3_mirb) X(qup2_se1) \
	X(qup2_se2) X(qup2_se3) X(qup2_se4) X(qup2_se5) X(qup2_se6) \
	X(qup2_se7) X(resout_n) X(sd_write_protect) X(sdc40) X(sdc41) \
	X(sdc42) X(sdc43) X(sdc4_clk) X(sdc4_cmd) X(tb_trig_sdc2) \
	X(tb_trig_sdc4) X(tgu_ch0_trigout) X(tgu_ch1_trigout) X(tgu_ch2_trigout) X(tgu_ch3_trigout) \
	X(tmess_prng0) X(tmess_prng1) X(tmess_prng2) X(tmess_prng3) X(tsense_pwm1) \
	X(tsense_pwm2) X(tsense_pwm3) X(uim0_clk) X(uim0_data) X(uim0_present) \
	X(uim0_reset) X(uim1_clk) X(uim1_data) X(uim1_present) X(uim1_reset) \
	X(usb1_hs) X(usb_phy) X(vfr_0) X(vfr_1) X(vsense_trigger_mirnat)

#define SM8550_GPIO_PIN(pin) PINCTRL_PIN(pin,"GPIO_"#pin),
static const pinctrl_pin_desc sm8550_pins[]={
	SM8550_GPIO_PINS(SM8550_GPIO_PIN)
	PINCTRL_PIN(210,"UFS_RESET"),PINCTRL_PIN(211,"SDC2_CLK"),
	PINCTRL_PIN(212,"SDC2_CMD"),PINCTRL_PIN(213,"SDC2_DATA"),
};

#define DECLARE_MSM_GPIO_PINS(pin) static const unsigned gpio##pin##_pins[]={pin};
SM8550_GPIO_PINS(DECLARE_MSM_GPIO_PINS)
static const unsigned ufs_reset_pins[]={210};
static const unsigned sdc2_clk_pins[]={211};
static const unsigned sdc2_cmd_pins[]={212};
static const unsigned sdc2_data_pins[]={213};

#define SM8550_GPIO_GROUP_NAME(pin) "gpio"#pin,
static const char*const sm8550_gpio_groups[]={
	SM8550_GPIO_PINS(SM8550_GPIO_GROUP_NAME)
};

#define PINGROUP(id,f1,f2,f3,f4,f5,f6,f7,f8,f9) \
	{ \
		.grp=PINCTRL_PINGROUP("gpio"#id,gpio##id##_pins,ARRAY_SIZE(gpio##id##_pins)), \
		.funcs=(const unsigned[]){msm_mux_gpio,msm_mux_##f1,msm_mux_##f2,msm_mux_##f3, \
			msm_mux_##f4,msm_mux_##f5,msm_mux_##f6,msm_mux_##f7,msm_mux_##f8,msm_mux_##f9}, \
		.nfuncs=10,.ctl_reg=REG_SIZE*id,.io_reg=0x4+REG_SIZE*id, \
		.intr_cfg_reg=0x8+REG_SIZE*id,.intr_status_reg=0xc+REG_SIZE*id, \
		.mux_bit=2,.pull_bit=0,.drv_bit=6,.i2c_pull_bit=13, \
		.egpio_enable=12,.egpio_present=11,.oe_bit=9, \
		.in_bit=0,.out_bit=1,.intr_enable_bit=0,.intr_status_bit=0, \
		.intr_target_bit=5,.intr_target_kpss_val=3,.intr_raw_status_bit=4, \
		.intr_polarity_bit=1,.intr_detection_bit=2,.intr_detection_width=2, \
	}

#define SDC_QDSD_PINGROUP(pg_name,ctl,pull,drv) \
	{ \
		.grp=PINCTRL_PINGROUP(#pg_name,pg_name##_pins,ARRAY_SIZE(pg_name##_pins)), \
		.ctl_reg=ctl,.mux_bit=-1,.pull_bit=pull,.drv_bit=drv,.oe_bit=-1, \
		.in_bit=-1,.out_bit=-1,.intr_enable_bit=-1,.intr_status_bit=-1, \
		.intr_target_bit=-1,.intr_raw_status_bit=-1,.intr_polarity_bit=-1, \
		.intr_detection_bit=-1,.intr_detection_width=-1, \
	}

#define UFS_RESET(pg_name,offset) \
	{ \
		.grp=PINCTRL_PINGROUP(#pg_name,pg_name##_pins,ARRAY_SIZE(pg_name##_pins)), \
		.ctl_reg=offset,.io_reg=offset+0x4,.mux_bit=-1,.pull_bit=3,.drv_bit=0, \
		.oe_bit=-1,.in_bit=-1,.out_bit=0,.intr_enable_bit=-1,.intr_status_bit=-1, \
		.intr_target_bit=-1,.intr_raw_status_bit=-1,.intr_polarity_bit=-1, \
		.intr_detection_bit=-1,.intr_detection_width=-1, \
	}

#endif
