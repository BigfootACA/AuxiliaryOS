/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* SM8750 TLMM function selectors the published devices ask for. */

#include<kernel/firmware/acpi-dt.h>
#include"../qcom-msm/acpi.h"

static const acpi_pin_function tlmm_sm8750_functions[]={
	{0,3,"qup2_se0",1},
	{4,7,"qup2_se1",1},
	{8,11,"qup2_se2",1},
	{12,15,"qup2_se3",1},
	{12,13,"qup2_se2",3},
	{15,15,"qup2_se2",3},
	{16,17,"qup2_se4",1},
	{18,19,"qup2_se4",2},
	{20,23,"qup2_se5",1},
	{24,27,"qup2_se6",1},
	{28,31,"qup2_se7",1},
	{32,35,"qup1_se0",1},
	{36,39,"qup1_se1",1},
	{40,43,"qup1_se2",1},
	{44,47,"qup1_se3",1},
	{48,51,"qup1_se4",1},
	{52,55,"qup1_se5",1},
	{56,59,"qup1_se6",1},
	{60,63,"qup1_se7",1},
	{64,65,"i2chub0_se0",1},
	{66,67,"i2chub0_se1",1},
	{68,69,"i2chub0_se2",1},
	{70,71,"i2chub0_se3",1},
	{72,73,"i2chub0_se4",1},
	{74,75,"i2chub0_se5",1},
	{76,77,"i2chub0_se6",1},
	{80,81,"i2chub0_se9",1},
	{82,83,"i2chub0_se7",1},
	{86,87,"mdp_vsync",1},
	{89,90,"cam_mclk",1},
	{91,91,"cam_aon_mclk2",1},
	{91,91,"cam_asc_mclk2",1},
	{92,92,"cam_mclk",1},
	{93,93,"cam_aon_mclk4",1},
	{93,93,"cam_asc_mclk4",1},
	{94,96,"cam_mclk",1},
	{97,98,"mdp_vsync",1},
	{111,111,"cci_i2c_sda",2},
	{112,113,"cci_i2c_sda",1},
	{114,114,"cci_i2c_scl",1},
	{115,115,"cci_i2c_sda",1},
	{116,116,"cci_i2c_scl",1},
	{117,117,"cci_i2c_sda",1},
	{118,118,"cci_i2c_scl",1},
	{119,119,"cci_i2c_sda",1},
	{120,120,"cci_i2c_scl",1},
	{121,121,"i2s1_sck",1},
	{122,122,"i2s1_data0",1},
	{123,123,"i2s1_ws",1},
	{124,124,"i2s1_data1",1},
	{134,136,"qup1_se2",2},
	{153,153,"cci_i2c_scl",1},
	{164,164,"cci_i2c_scl",2},
	{206,207,"i2chub0_se8",1},
	{0,215,"gpio",0},
};

static const acpi_pin_controller tlmm_sm8750={
	.compatible="qcom,sm8750-tlmm",
	.functions=tlmm_sm8750_functions,
	.count=ARRAY_SIZE(tlmm_sm8750_functions),
};

const acpi_pin_controller*const acpi_pin_controllers[]={
	&tlmm_sm8750,
	&acpi_pin_eliza,
};

const size_t acpi_pin_controller_count=ARRAY_SIZE(acpi_pin_controllers);
