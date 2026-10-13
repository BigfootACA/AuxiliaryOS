/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_POWER_REGULATOR_QCOM_QCOM_RPMH_REGULATOR_QCOM_RPMH_REGULATOR_H
#define KERNEL_DRIVERS_POWER_REGULATOR_QCOM_QCOM_RPMH_REGULATOR_QCOM_RPMH_REGULATOR_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/qcom/rpmh.h>

#define RPMH_REGULATOR_REG_VRM_VOLTAGE 0x0U
#define RPMH_REGULATOR_REG_ENABLE      0x4U
#define RPMH_REGULATOR_REG_VRM_MODE    0x8U
#define RPMH_REGULATOR_MAX_RAILS       64U

#define RPMH_REGULATOR_MODE_RET  0U
#define RPMH_REGULATOR_MODE_LPM  1U
#define RPMH_REGULATOR_MODE_AUTO 2U
#define RPMH_REGULATOR_MODE_HPM  3U

#define PMIC4_LDO_MODE_RETENTION 4
#define PMIC4_LDO_MODE_LPM       5
#define PMIC4_LDO_MODE_HPM       7
#define PMIC4_SMPS_MODE_RETENTION 4
#define PMIC4_SMPS_MODE_PFM       5
#define PMIC4_SMPS_MODE_AUTO      6
#define PMIC4_SMPS_MODE_PWM       7
#define PMIC4_BOB_MODE_PASS       0
#define PMIC4_BOB_MODE_PFM        1
#define PMIC4_BOB_MODE_AUTO       2
#define PMIC4_BOB_MODE_PWM        3

#define PMIC5_LDO_MODE_RETENTION 3
#define PMIC5_LDO_MODE_LPM       4
#define PMIC5_LDO_MODE_HPM       7
#define PMIC5_SMPS_MODE_RETENTION 3
#define PMIC5_SMPS_MODE_PFM       4
#define PMIC5_SMPS_MODE_AUTO      6
#define PMIC5_SMPS_MODE_PWM       7
#define PMIC5_BOB_MODE_PASS       2
#define PMIC5_BOB_MODE_PFM        4
#define PMIC5_BOB_MODE_AUTO       6
#define PMIC5_BOB_MODE_PWM        7

#define PMIC530_LDO_MODE_RETENTION 3
#define PMIC530_LDO_MODE_LPM       4
#define PMIC530_LDO_MODE_OPM       5
#define PMIC530_LDO_MODE_HPM       7

enum rpmh_regulator_type{VRM,XOB};
enum regulator_hw_type{SMPS,LDO,BOB,VS,NUM_REGULATOR_TYPES};

struct linear_range{
	uint32_t min;
	unsigned min_sel;
	unsigned max_sel;
	uint32_t step;
};

#define REGULATOR_LINEAR_RANGE(_min,_min_sel,_max_sel,_step) \
	{.min=(_min),.min_sel=(_min_sel),.max_sel=(_max_sel),.step=(_step)}

struct rpmh_vreg_hw_data{
	enum rpmh_regulator_type regulator_type;
	const regulator_ops*ops;
	const struct linear_range*voltage_ranges;
	int n_linear_ranges;
	int n_voltages;
	int hpm_min_load_uA;
	const int*pmic_mode_map;
	unsigned bypass_mode;
	bool bypass_supported;
	unsigned(*of_map_mode)(unsigned mode);
};

struct rpmh_vreg_init_data{
	const char*name;
	enum regulator_hw_type vreg_hw_type;
	int index;
	const char*supply_name;
	const struct rpmh_vreg_hw_data*hw_data;
};

typedef struct rpmh_vreg{
	device*dev;
	uint32_t address;
	regulator_desc desc;
	regulator_dev*rdev;
	const struct rpmh_vreg_hw_data*hw_data;
	struct rpmh_vreg*next;
	int enabled;
	int voltage_selector;
	unsigned mode;
	bool bypassed;
	bool always_wait_for_ack;
}rpmh_vreg;

typedef struct rpmh_regulator_data{
	device*dev;
	rpmh_vreg*regulators;
	regulator_dev*rdevs[RPMH_REGULATOR_MAX_RAILS];
	unsigned count;
}rpmh_regulator_data;

extern const regulator_ops rpmh_regulator_vrm_ops;
extern const regulator_ops rpmh_regulator_vrm_drms_ops;
extern const regulator_ops rpmh_regulator_vrm_bypass_ops;
extern const regulator_ops rpmh_regulator_xob_ops;
extern const int pmic_mode_map_pmic4_ldo[REGULATOR_MODE_STANDBY+1];
extern const int pmic_mode_map_pmic5_ldo[REGULATOR_MODE_STANDBY+1];
extern const int pmic_mode_map_pmic5_ldo_hpm[REGULATOR_MODE_STANDBY+1];
extern const int pmic_mode_map_pmic530_ldo[REGULATOR_MODE_STANDBY+1];
extern const int pmic_mode_map_pmic4_smps[REGULATOR_MODE_STANDBY+1];
extern const int pmic_mode_map_pmic5_smps[REGULATOR_MODE_STANDBY+1];
extern const int pmic_mode_map_pmic4_bob[REGULATOR_MODE_STANDBY+1];
extern const int pmic_mode_map_pmic5_bob[REGULATOR_MODE_STANDBY+1];
extern unsigned rpmh_regulator_pmic4_ldo_of_map_mode(unsigned mode);
extern unsigned rpmh_regulator_pmic530_ldo_of_map_mode(unsigned mode);
extern unsigned rpmh_regulator_pmic4_smps_of_map_mode(unsigned mode);
extern unsigned rpmh_regulator_pmic4_bob_of_map_mode(unsigned mode);
extern int rpmh_regulator_set_mode_bypass(rpmh_vreg*vreg,unsigned mode,bool bypassed);

#endif
