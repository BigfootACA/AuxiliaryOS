/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm SPMI regulator common definitions, adapted from Linux
 * drivers/regulator/qcom_spmi-regulator.c.
 */

#ifndef KERNEL_DRIVERS_POWER_REGULATOR_QCOM_SPMI_REGULATOR_H
#define KERNEL_DRIVERS_POWER_REGULATOR_QCOM_SPMI_REGULATOR_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/spmi.h>

#define SPMI_REG_REV_INF 0xffffffffU

enum spmi_regulator_type{
	SPMI_REGULATOR_TYPE_BUCK=0x03,
	SPMI_REGULATOR_TYPE_LDO=0x04,
	SPMI_REGULATOR_TYPE_VS=0x05,
	SPMI_REGULATOR_TYPE_BOOST=0x1b,
	SPMI_REGULATOR_TYPE_FTS=0x1c,
	SPMI_REGULATOR_TYPE_BOOST_BYP=0x1f,
	SPMI_REGULATOR_TYPE_ULT_LDO=0x21,
	SPMI_REGULATOR_TYPE_ULT_BUCK=0x22,
};

enum spmi_regulator_subtype{
	SPMI_REGULATOR_SUBTYPE_GP_CTL=0x08,
	SPMI_REGULATOR_SUBTYPE_RF_CTL=0x09,
	SPMI_REGULATOR_SUBTYPE_N50=0x01,
	SPMI_REGULATOR_SUBTYPE_N150=0x02,
	SPMI_REGULATOR_SUBTYPE_N300=0x03,
	SPMI_REGULATOR_SUBTYPE_N600=0x04,
	SPMI_REGULATOR_SUBTYPE_N1200=0x05,
	SPMI_REGULATOR_SUBTYPE_N600_ST=0x06,
	SPMI_REGULATOR_SUBTYPE_N1200_ST=0x07,
	SPMI_REGULATOR_SUBTYPE_N900_ST=0x14,
	SPMI_REGULATOR_SUBTYPE_N300_ST=0x15,
	SPMI_REGULATOR_SUBTYPE_P50=0x08,
	SPMI_REGULATOR_SUBTYPE_P150=0x09,
	SPMI_REGULATOR_SUBTYPE_P300=0x0a,
	SPMI_REGULATOR_SUBTYPE_P600=0x0b,
	SPMI_REGULATOR_SUBTYPE_P1200=0x0c,
	SPMI_REGULATOR_SUBTYPE_LN=0x10,
	SPMI_REGULATOR_SUBTYPE_LV_P50=0x28,
	SPMI_REGULATOR_SUBTYPE_LV_P150=0x29,
	SPMI_REGULATOR_SUBTYPE_LV_P300=0x2a,
	SPMI_REGULATOR_SUBTYPE_LV_P600=0x2b,
	SPMI_REGULATOR_SUBTYPE_LV_P1200=0x2c,
	SPMI_REGULATOR_SUBTYPE_LV_P450=0x2d,
	SPMI_REGULATOR_SUBTYPE_HT_N300_ST=0x30,
	SPMI_REGULATOR_SUBTYPE_HT_N600_ST=0x31,
	SPMI_REGULATOR_SUBTYPE_HT_N1200_ST=0x32,
	SPMI_REGULATOR_SUBTYPE_HT_LVP150=0x3b,
	SPMI_REGULATOR_SUBTYPE_HT_LVP300=0x3c,
	SPMI_REGULATOR_SUBTYPE_L660_N300_ST=0x42,
	SPMI_REGULATOR_SUBTYPE_L660_N600_ST=0x43,
	SPMI_REGULATOR_SUBTYPE_L660_P50=0x46,
	SPMI_REGULATOR_SUBTYPE_L660_P150=0x47,
	SPMI_REGULATOR_SUBTYPE_L660_P600=0x49,
	SPMI_REGULATOR_SUBTYPE_L660_LVP150=0x4d,
	SPMI_REGULATOR_SUBTYPE_L660_LVP600=0x4f,
	SPMI_REGULATOR_SUBTYPE_LV100=0x01,
	SPMI_REGULATOR_SUBTYPE_LV300=0x02,
	SPMI_REGULATOR_SUBTYPE_MV300=0x08,
	SPMI_REGULATOR_SUBTYPE_MV500=0x09,
	SPMI_REGULATOR_SUBTYPE_HDMI=0x10,
	SPMI_REGULATOR_SUBTYPE_OTG=0x11,
	SPMI_REGULATOR_SUBTYPE_5V_BOOST=0x01,
	SPMI_REGULATOR_SUBTYPE_FTS_CTL=0x08,
	SPMI_REGULATOR_SUBTYPE_FTS2p5_CTL=0x09,
	SPMI_REGULATOR_SUBTYPE_FTS426_CTL=0x0a,
	SPMI_REGULATOR_SUBTYPE_BB_2A=0x01,
	SPMI_REGULATOR_SUBTYPE_ULT_HF_CTL1=0x0d,
	SPMI_REGULATOR_SUBTYPE_ULT_HF_CTL2=0x0e,
	SPMI_REGULATOR_SUBTYPE_ULT_HF_CTL3=0x0f,
	SPMI_REGULATOR_SUBTYPE_ULT_HF_CTL4=0x10,
	SPMI_REGULATOR_SUBTYPE_HFS430=0x0a,
	SPMI_REGULATOR_SUBTYPE_HT_P150=0x35,
	SPMI_REGULATOR_SUBTYPE_HT_P600=0x3d,
	SPMI_REGULATOR_SUBTYPE_HFSMPS_510=0x0a,
	SPMI_REGULATOR_SUBTYPE_FTSMPS_510=0x0b,
	SPMI_REGULATOR_SUBTYPE_LV_P150_510=0x71,
	SPMI_REGULATOR_SUBTYPE_LV_P300_510=0x72,
	SPMI_REGULATOR_SUBTYPE_LV_P600_510=0x73,
	SPMI_REGULATOR_SUBTYPE_N300_510=0x6a,
	SPMI_REGULATOR_SUBTYPE_N600_510=0x6b,
	SPMI_REGULATOR_SUBTYPE_N1200_510=0x6c,
	SPMI_REGULATOR_SUBTYPE_MV_P50_510=0x7a,
	SPMI_REGULATOR_SUBTYPE_MV_P150_510=0x7b,
	SPMI_REGULATOR_SUBTYPE_MV_P600_510=0x7d,
};

enum spmi_regulator_logical_type{
	SPMI_REGULATOR_LOGICAL_TYPE_SMPS,
	SPMI_REGULATOR_LOGICAL_TYPE_LDO,
	SPMI_REGULATOR_LOGICAL_TYPE_VS,
	SPMI_REGULATOR_LOGICAL_TYPE_BOOST,
	SPMI_REGULATOR_LOGICAL_TYPE_FTSMPS,
	SPMI_REGULATOR_LOGICAL_TYPE_BOOST_BYP,
	SPMI_REGULATOR_LOGICAL_TYPE_LN_LDO,
	SPMI_REGULATOR_LOGICAL_TYPE_ULT_LO_SMPS,
	SPMI_REGULATOR_LOGICAL_TYPE_ULT_HO_SMPS,
	SPMI_REGULATOR_LOGICAL_TYPE_ULT_LDO,
	SPMI_REGULATOR_LOGICAL_TYPE_FTSMPS426,
	SPMI_REGULATOR_LOGICAL_TYPE_HFS430,
	SPMI_REGULATOR_LOGICAL_TYPE_FTSMPS3,
	SPMI_REGULATOR_LOGICAL_TYPE_LDO_510,
	SPMI_REGULATOR_LOGICAL_TYPE_HFSMPS,
};

/*
 * Linux maps these entries to its own regulator_ops.  This port keeps the
 * identity in the mapping table and resolves it to framework ops later.
 */
enum spmi_regulator_ops_id{
	SPMI_REGULATOR_OPS_SMPS,
	SPMI_REGULATOR_OPS_LDO,
	SPMI_REGULATOR_OPS_LN_LDO,
	SPMI_REGULATOR_OPS_VS,
	SPMI_REGULATOR_OPS_BOOST,
	SPMI_REGULATOR_OPS_FTSMPS,
	SPMI_REGULATOR_OPS_FTSMPS426,
	SPMI_REGULATOR_OPS_HFS430,
	SPMI_REGULATOR_OPS_HFSMPS,
	SPMI_REGULATOR_OPS_ULT_LDO,
	SPMI_REGULATOR_OPS_ULT_LO_SMPS,
	SPMI_REGULATOR_OPS_ULT_HO_SMPS,
};

enum spmi_common_regulator_registers{
	SPMI_COMMON_REG_DIG_MAJOR_REV=0x01,
	SPMI_COMMON_REG_TYPE=0x04,
	SPMI_COMMON_REG_SUBTYPE=0x05,
	SPMI_COMMON_REG_VOLTAGE_RANGE=0x40,
	SPMI_COMMON_REG_VOLTAGE_SET=0x41,
	SPMI_COMMON_REG_MODE=0x45,
	SPMI_COMMON_REG_ENABLE=0x46,
	SPMI_COMMON_REG_PULL_DOWN=0x48,
	SPMI_COMMON_REG_SOFT_START=0x4c,
	SPMI_COMMON_REG_STEP_CTRL=0x61,
};

enum spmi_ftsmps426_regulator_registers{
	SPMI_FTSMPS426_REG_VOLTAGE_LSB=0x40,
	SPMI_FTSMPS426_REG_VOLTAGE_MSB=0x41,
	SPMI_FTSMPS426_REG_VOLTAGE_ULS_LSB=0x68,
	SPMI_FTSMPS426_REG_VOLTAGE_ULS_MSB=0x69,
};

enum spmi_hfsmps_regulator_registers{
	SPMI_HFSMPS_REG_STEP_CTRL=0x3c,
	SPMI_HFSMPS_REG_PULL_DOWN=0xa0,
};

enum spmi_vs_registers{
	SPMI_VS_REG_OCP=0x4a,
	SPMI_VS_REG_SOFT_START=0x4c,
};

enum spmi_boost_registers{
	SPMI_BOOST_REG_CURRENT_LIMIT=0x4a,
};

enum spmi_boost_byp_registers{
	SPMI_BOOST_BYP_REG_CURRENT_LIMIT=0x4b,
};

enum spmi_common_control_register_index{
	SPMI_COMMON_IDX_VOLTAGE_RANGE=0,
	SPMI_COMMON_IDX_VOLTAGE_SET=1,
	SPMI_COMMON_IDX_MODE=5,
	SPMI_COMMON_IDX_ENABLE=6,
};

#define SPMI_COMMON_ENABLE_MASK			0x80
#define SPMI_COMMON_ENABLE			0x80
#define SPMI_COMMON_DISABLE			0x00
#define SPMI_COMMON_ENABLE_FOLLOW_HW_EN3_MASK	0x08
#define SPMI_COMMON_ENABLE_FOLLOW_HW_EN2_MASK	0x04
#define SPMI_COMMON_ENABLE_FOLLOW_HW_EN1_MASK	0x02
#define SPMI_COMMON_ENABLE_FOLLOW_HW_EN0_MASK	0x01
#define SPMI_COMMON_ENABLE_FOLLOW_ALL_MASK	0x0f

#define SPMI_COMMON_MODE_HPM_MASK		0x80
#define SPMI_COMMON_MODE_AUTO_MASK		0x40
#define SPMI_COMMON_MODE_BYPASS_MASK		0x20
#define SPMI_COMMON_MODE_FOLLOW_AWAKE_MASK	0x10
#define SPMI_COMMON_MODE_FOLLOW_HW_EN3_MASK	0x08
#define SPMI_COMMON_MODE_FOLLOW_HW_EN2_MASK	0x04
#define SPMI_COMMON_MODE_FOLLOW_HW_EN1_MASK	0x02
#define SPMI_COMMON_MODE_FOLLOW_HW_EN0_MASK	0x01
#define SPMI_COMMON_MODE_FOLLOW_ALL_MASK	0x1f

#define SPMI_REGULATOR_PIN_CTRL_ENABLE_NONE		0x00
#define SPMI_REGULATOR_PIN_CTRL_ENABLE_EN0		0x01
#define SPMI_REGULATOR_PIN_CTRL_ENABLE_EN1		0x02
#define SPMI_REGULATOR_PIN_CTRL_ENABLE_EN2		0x04
#define SPMI_REGULATOR_PIN_CTRL_ENABLE_EN3		0x08
#define SPMI_REGULATOR_PIN_CTRL_ENABLE_HW_DEFAULT	0x10

#define SPMI_REGULATOR_PIN_CTRL_HPM_NONE		0x00
#define SPMI_REGULATOR_PIN_CTRL_HPM_EN0			0x01
#define SPMI_REGULATOR_PIN_CTRL_HPM_EN1			0x02
#define SPMI_REGULATOR_PIN_CTRL_HPM_EN2			0x04
#define SPMI_REGULATOR_PIN_CTRL_HPM_EN3			0x08
#define SPMI_REGULATOR_PIN_CTRL_HPM_SLEEP_B		0x10
#define SPMI_REGULATOR_PIN_CTRL_HPM_HW_DEFAULT		0x20

#define SPMI_REGULATOR_PIN_CTRL_ENABLE_MASK		0x1f
#define SPMI_REGULATOR_PIN_CTRL_HPM_MASK		0x3f

#define SPMI_VS_SOFT_START_STR_0P05_UA			0
#define SPMI_VS_SOFT_START_STR_0P25_UA			1
#define SPMI_VS_SOFT_START_STR_0P55_UA			2
#define SPMI_VS_SOFT_START_STR_0P75_UA			3
#define SPMI_VS_SOFT_START_STR_HW_DEFAULT		4

#define SPMI_FTSMPS426_MODE_BYPASS_MASK		3
#define SPMI_FTSMPS426_MODE_RETENTION_MASK	4
#define SPMI_FTSMPS426_MODE_LPM_MASK		5
#define SPMI_FTSMPS426_MODE_AUTO_MASK		6
#define SPMI_FTSMPS426_MODE_HPM_MASK		7
#define SPMI_FTSMPS426_MODE_MASK		0x07

#define SPMI_HFSMPS_MODE_BYPASS_MASK		2
#define SPMI_HFSMPS_MODE_RETENTION_MASK		3
#define SPMI_HFSMPS_MODE_LPM_MASK		4
#define SPMI_HFSMPS_MODE_AUTO_MASK		6
#define SPMI_HFSMPS_MODE_HPM_MASK		7
#define SPMI_HFSMPS_MODE_MASK			0x07

#define SPMI_COMMON_PULL_DOWN_ENABLE_MASK	0x80
#define SPMI_LDO_CURRENT_LIMIT_ENABLE_MASK	0x80
#define SPMI_LDO_SOFT_START_ENABLE_MASK		0x80

#define SPMI_VS_OCP_OVERRIDE			0x01
#define SPMI_VS_OCP_NO_OVERRIDE			0x00
#define SPMI_VS_SOFT_START_ENABLE_MASK		0x80
#define SPMI_VS_SOFT_START_SEL_MASK		0x03

#define SPMI_BOOST_CURRENT_LIMIT_ENABLE_MASK	0x80
#define SPMI_BOOST_CURRENT_LIMIT_MASK		0x07

#define SPMI_FTSMPS_STEP_CTRL_STEP_MASK		0x18
#define SPMI_FTSMPS_STEP_CTRL_STEP_SHIFT	3
#define SPMI_FTSMPS_STEP_CTRL_DELAY_MASK	0x07
#define SPMI_FTSMPS_STEP_CTRL_DELAY_SHIFT	0
#define SPMI_FTSMPS_CLOCK_RATE			19200
#define SPMI_FTSMPS_STEP_DELAY			8
#define SPMI_DEFAULT_STEP_DELAY			20
#define SPMI_FTSMPS_STEP_MARGIN_NUM		4
#define SPMI_FTSMPS_STEP_MARGIN_DEN		5

#define SPMI_FTSMPS426_STEP_CTRL_DELAY_MASK	0x03
#define SPMI_FTSMPS426_STEP_CTRL_DELAY_SHIFT	0
#define SPMI_FTSMPS426_CLOCK_RATE		4800
#define SPMI_HFS430_CLOCK_RATE			1600
#define SPMI_FTSMPS426_STEP_DELAY		2
#define SPMI_FTSMPS426_STEP_MARGIN_NUM		10
#define SPMI_FTSMPS426_STEP_MARGIN_DEN		11

#define SPMI_HFSMPS_SLEW_RATE_38p4		38400

#define ULT_SMPS_RANGE_SPLIT			0x60

struct spmi_regulator_init_data{
	uint32_t pin_ctrl_enable;
	uint32_t pin_ctrl_hpm;
	uint32_t vs_soft_start_strength;
	bool have_pin_ctrl_enable;
	bool have_pin_ctrl_hpm;
	bool have_vs_soft_start;
};

struct spmi_voltage_range{
	int min_uV;
	int max_uV;
	int step_uV;
	int set_point_min_uV;
	int set_point_max_uV;
	unsigned n_voltages;
	uint8_t range_sel;
};

struct spmi_voltage_set_points{
	const struct spmi_voltage_range*range;
	unsigned count;
};

struct spmi_regulator_mapping{
	enum spmi_regulator_type type;
	enum spmi_regulator_subtype subtype;
	enum spmi_regulator_logical_type logical_type;
	uint32_t revision_min;
	uint32_t revision_max;
	enum spmi_regulator_ops_id ops;
	const struct spmi_voltage_set_points*set_points;
	int hpm_min_load;
};

/*
 * Register access is provided by the PMIC bus owner.  Callbacks take the
 * absolute SPMI register address (base + offset) and return 0 or errno.
 */
struct spmi_regulator_io{
	void*ctx;
	int(*read)(void*ctx,uint16_t addr,uint8_t*buf,size_t len);
	int(*write)(void*ctx,uint16_t addr,const uint8_t*buf,size_t len);
	int(*update_bits)(void*ctx,uint16_t addr,uint8_t mask,uint8_t val);
};

struct spmi_regulator{
	const char*name;
	uint16_t base;
	struct spmi_regulator_io io;
	device*dev;
	spmi_device spmi;
	regulator_desc desc;
	regulator_dev*rdev;
	const struct spmi_voltage_set_points*set_points;
	enum spmi_regulator_logical_type logical_type;
	enum spmi_regulator_ops_id ops;
	int hpm_min_load;
	unsigned n_voltages;
	int slew_rate;
};

#define SPMI_REG_MAX_RAILS 32U

struct spmi_regulator_rail{
	const char*name;
	uint16_t base;
	const char*supply;
	uint16_t force_type;
};

struct spmi_regulator_table{
	const struct spmi_regulator_rail*rails;
	size_t num_rails;
};

typedef struct spmi_regulator_data{
	device*dev;
	spmi_device spmi;
	const struct spmi_regulator_table*table;
	size_t count;
	struct spmi_regulator*rails[SPMI_REG_MAX_RAILS];
}spmi_regulator_data;

extern const struct spmi_regulator_mapping*spmi_regulator_mappings;
extern const size_t spmi_regulator_mapping_count;

extern const struct spmi_regulator_mapping*spmi_regulator_find_mapping(
	uint8_t type,uint8_t subtype,uint32_t revision
);
extern unsigned spmi_regulator_set_points_count(
	const struct spmi_voltage_set_points*points
);
extern int spmi_regulator_match(struct spmi_regulator*vreg,uint16_t force_type);
extern int spmi_regulator_read_reg(
	struct spmi_regulator*vreg,uint16_t addr,uint8_t*buf,size_t len
);
extern int spmi_regulator_write_reg(
	struct spmi_regulator*vreg,uint16_t addr,const uint8_t*buf,size_t len
);
extern int spmi_regulator_update_reg(
	struct spmi_regulator*vreg,uint16_t addr,uint8_t mask,uint8_t val
);
extern int spmi_regulator_find_range(
	struct spmi_regulator*vreg,const struct spmi_voltage_range**range
);
extern int spmi_regulator_list_voltage(
	const struct spmi_regulator*vreg,unsigned selector
);
extern int spmi_regulator_sw_selector_to_hw(
	const struct spmi_regulator*vreg,unsigned selector,
	uint8_t*range_sel,uint8_t*voltage_sel
);
extern int spmi_regulator_hw_selector_to_sw(
	const struct spmi_regulator*vreg,uint8_t hw_sel,
	const struct spmi_voltage_range*range
);
extern int spmi_regulator_map_voltage(
	struct spmi_regulator*vreg,int min_uV,int max_uV
);
extern int spmi_regulator_slew_rate(struct spmi_regulator*vreg);
extern int spmi_regulator_ramp_time_us(
	const struct spmi_regulator*vreg,int old_selector,int new_selector,
	uint64_t*delay_us
);
extern int spmi_regulator_config_init(
	struct spmi_regulator*vreg,of_node*node
);
extern int qcom_spmi_regulator_core_probe(device*dev);
extern int qcom_spmi_regulator_core_remove(device*dev);

#endif
