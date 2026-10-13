/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_SNPS_FEMTO_DATA_H
#define KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_SNPS_FEMTO_DATA_H

#include<defines.h>
#include<stdint.h>

/* 7 nm tuning maps derived from Linux phy-qcom-snps-femto-v2.c. */
#define USB2_PHY_USB_PHY_UTMI_CTRL0           0x03c
#define USB2_PHY_USB_PHY_UTMI_CTRL5           0x050
#define USB2_PHY_USB_PHY_HS_PHY_CTRL_COMMON0  0x054
#define USB2_PHY_USB_PHY_HS_PHY_CTRL_COMMON1  0x058
#define USB2_PHY_USB_PHY_HS_PHY_CTRL_COMMON2  0x05c
#define USB2_PHY_USB_PHY_HS_PHY_CTRL1         0x060
#define USB2_PHY_USB_PHY_HS_PHY_CTRL2         0x064
#define USB2_PHY_USB_PHY_HS_PHY_OVERRIDE_X0   0x06c
#define USB2_PHY_USB_PHY_HS_PHY_OVERRIDE_X1   0x070
#define USB2_PHY_USB_PHY_HS_PHY_OVERRIDE_X2   0x074
#define USB2_PHY_USB_PHY_HS_PHY_OVERRIDE_X3   0x078
#define USB2_PHY_USB_PHY_CFG0                 0x094
#define USB2_PHY_USB_PHY_REFCLK_CTRL          0x0a0

#define SLEEPM                                BIT(0)
#define POR                                   BIT(1)
#define SIDDQ                                 BIT(2)
#define FSEL_MASK                             ((uint32_t)BITMASK_SHIFT(3,4))
#define VBUSVLDEXTSEL0                        BIT(4)
#define PLLBTUNE                              BIT(5)
#define VREGBYPASS                            BIT(0)
#define VBUSVLDEXT0                           BIT(0)
#define USB2_SUSPEND_N                        BIT(2)
#define USB2_SUSPEND_N_SEL                    BIT(3)
#define UTMI_PHY_CMN_CTRL_OVERRIDE_EN         BIT(1)
#define REFCLK_SEL_MASK                       ((uint32_t)BITMASK_SHIFT(2,0))
#define REFCLK_SEL_DEFAULT                    BIT(1)

#define HS_DISCONNECT_MASK                    ((uint8_t)BITMASK_SHIFT(3,0))
#define SQUELCH_DETECTOR_MASK                 ((uint8_t)BITMASK_SHIFT(3,5))
#define HS_AMPLITUDE_MASK                     ((uint8_t)BITMASK_SHIFT(4,0))
#define PREEMPHASIS_DURATION_MASK             ((uint8_t)BIT(5))
#define PREEMPHASIS_AMPLITUDE_MASK            ((uint8_t)BITMASK_SHIFT(2,6))
#define HS_RISE_FALL_MASK                     ((uint8_t)BITMASK_SHIFT(2,0))
#define HS_CROSSOVER_VOLTAGE_MASK             ((uint8_t)BITMASK_SHIFT(2,2))
#define HS_OUTPUT_IMPEDANCE_MASK              ((uint8_t)BITMASK_SHIFT(2,4))
#define LS_FS_OUTPUT_IMPEDANCE_MASK           ((uint8_t)BITMASK_SHIFT(4,0))
#define NUM_HSPHY_TUNING_PARAMS               9

struct override_param{
	int32_t value;
	uint8_t reg_val;
};

struct override_param_map{
	const char*prop_name;
	const struct override_param*param_table;
	uint8_t table_size;
	uint8_t reg_offset;
	uint8_t param_mask;
};

static const struct override_param hs_disconnect_sc7280[] = {
	{ -272, 0 },
	{ 0, 1 },
	{ 317, 2 },
	{ 630, 3 },
	{ 973, 4 },
	{ 1332, 5 },
	{ 1743, 6 },
	{ 2156, 7 },
};

static const struct override_param squelch_det_threshold_sc7280[] = {
	{ -2090, 7 },
	{ -1560, 6 },
	{ -1030, 5 },
	{ -530, 4 },
	{ 0, 3 },
	{ 530, 2 },
	{ 1060, 1 },
	{ 1590, 0 },
};

static const struct override_param hs_amplitude_sc7280[] = {
	{ -660, 0 },
	{ -440, 1 },
	{ -220, 2 },
	{ 0, 3 },
	{ 230, 4 },
	{ 440, 5 },
	{ 650, 6 },
	{ 890, 7 },
	{ 1110, 8 },
	{ 1330, 9 },
	{ 1560, 10 },
	{ 1780, 11 },
	{ 2000, 12 },
	{ 2220, 13 },
	{ 2430, 14 },
	{ 2670, 15 },
};

static const struct override_param preemphasis_duration_sc7280[] = {
	{ 10000, 1 },
	{ 20000, 0 },
};

static const struct override_param preemphasis_amplitude_sc7280[] = {
	{ 10000, 1 },
	{ 20000, 2 },
	{ 30000, 3 },
	{ 40000, 0 },
};

static const struct override_param hs_rise_fall_time_sc7280[] = {
	{ -4100, 3 },
	{ 0, 2 },
	{ 2810, 1 },
	{ 5430, 0 },
};

static const struct override_param hs_crossover_voltage_sc7280[] = {
	{ -31000, 1 },
	{ 0, 3 },
	{ 28000, 2 },
};

static const struct override_param hs_output_impedance_sc7280[] = {
	{ -2300000, 3 },
	{ 0, 2 },
	{ 2600000, 1 },
	{ 6100000, 0 },
};

static const struct override_param ls_fs_output_impedance_sc7280[] = {
	{ -1053, 15 },
	{ -557, 7 },
	{ 0, 3 },
	{ 612, 1 },
	{ 1310, 0 },
};

static const struct override_param_map sc7280_snps_7nm_phy[] = {
	{
		"qcom,hs-disconnect-bp",
		hs_disconnect_sc7280,
		ARRAY_SIZE(hs_disconnect_sc7280),
		USB2_PHY_USB_PHY_HS_PHY_OVERRIDE_X0,
		HS_DISCONNECT_MASK
	},
	{
		"qcom,squelch-detector-bp",
		squelch_det_threshold_sc7280,
		ARRAY_SIZE(squelch_det_threshold_sc7280),
		USB2_PHY_USB_PHY_HS_PHY_OVERRIDE_X0,
		SQUELCH_DETECTOR_MASK
	},
	{
		"qcom,hs-amplitude-bp",
		hs_amplitude_sc7280,
		ARRAY_SIZE(hs_amplitude_sc7280),
		USB2_PHY_USB_PHY_HS_PHY_OVERRIDE_X1,
		HS_AMPLITUDE_MASK
	},
	{
		"qcom,pre-emphasis-duration-bp",
		preemphasis_duration_sc7280,
		ARRAY_SIZE(preemphasis_duration_sc7280),
		USB2_PHY_USB_PHY_HS_PHY_OVERRIDE_X1,
		PREEMPHASIS_DURATION_MASK,
	},
	{
		"qcom,pre-emphasis-amplitude-bp",
		preemphasis_amplitude_sc7280,
		ARRAY_SIZE(preemphasis_amplitude_sc7280),
		USB2_PHY_USB_PHY_HS_PHY_OVERRIDE_X1,
		PREEMPHASIS_AMPLITUDE_MASK,
	},
	{
		"qcom,hs-rise-fall-time-bp",
		hs_rise_fall_time_sc7280,
		ARRAY_SIZE(hs_rise_fall_time_sc7280),
		USB2_PHY_USB_PHY_HS_PHY_OVERRIDE_X2,
		HS_RISE_FALL_MASK
	},
	{
		"qcom,hs-crossover-voltage-microvolt",
		hs_crossover_voltage_sc7280,
		ARRAY_SIZE(hs_crossover_voltage_sc7280),
		USB2_PHY_USB_PHY_HS_PHY_OVERRIDE_X2,
		HS_CROSSOVER_VOLTAGE_MASK
	},
	{
		"qcom,hs-output-impedance-micro-ohms",
		hs_output_impedance_sc7280,
		ARRAY_SIZE(hs_output_impedance_sc7280),
		USB2_PHY_USB_PHY_HS_PHY_OVERRIDE_X2,
		HS_OUTPUT_IMPEDANCE_MASK,
	},
	{
		"qcom,ls-fs-output-impedance-bp",
		ls_fs_output_impedance_sc7280,
		ARRAY_SIZE(ls_fs_output_impedance_sc7280),
		USB2_PHY_USB_PHY_HS_PHY_OVERRIDE_X3,
		LS_FS_OUTPUT_IMPEDANCE_MASK,
	},
	{},
};

#endif
