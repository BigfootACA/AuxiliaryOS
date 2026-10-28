/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Downstream RPM-SMD resource and voter regulators, adapted from Linux
 * drivers/regulator/rpm-smd-regulator.c.
 */

#ifndef KERNEL_DRIVERS_POWER_REGULATOR_QCOM_SMD_REGULATOR_DOWNSTREAM_H
#define KERNEL_DRIVERS_POWER_REGULATOR_QCOM_SMD_REGULATOR_DOWNSTREAM_H

#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/of.h>
#include<kernel/task/sync.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/qcom/smd-rpm.h>

#define SMD_DS_MAGIC 0x7164736dU
#define SMD_DS_MAX_VOTERS 8U
#define SMD_DS_MAX_PARAMS 20U
#define SMD_DS_MAX_MODES 5U
#define SMD_DS_MODE_MASK 0x3U

/* Generic mode values from dt-bindings/regulator/qcom,rpm-smd-regulator.h. */
#define SMD_DS_MODE_PASS 0U
#define SMD_DS_MODE_RET 1U
#define SMD_DS_MODE_LPM 2U
#define SMD_DS_MODE_AUTO 3U
#define SMD_DS_MODE_HPM 4U

typedef enum smd_ds_regulator_type{
	SMD_DS_TYPE_LDO,
	SMD_DS_TYPE_SMPS,
	SMD_DS_TYPE_VS,
	SMD_DS_TYPE_NCP,
	SMD_DS_TYPE_BOB,
	SMD_DS_TYPE_MAX,
}smd_ds_regulator_type;

typedef enum smd_ds_hw_type{
	SMD_DS_HW_UNKNOWN,
	SMD_DS_HW_PMIC4_LDO,
	SMD_DS_HW_PMIC5_LDO,
	SMD_DS_HW_PMIC4_BOB,
	SMD_DS_HW_PMIC5_BOB,
}smd_ds_hw_type;

typedef enum smd_ds_param{
	SMD_DS_ENABLE,
	SMD_DS_VOLTAGE,
	SMD_DS_CURRENT,
	SMD_DS_MODE_LDO,
	SMD_DS_MODE_SMPS,
	SMD_DS_PIN_CTRL_ENABLE,
	SMD_DS_PIN_CTRL_MODE,
	SMD_DS_FREQUENCY,
	SMD_DS_HEAD_ROOM,
	SMD_DS_QUIET_MODE,
	SMD_DS_FREQ_REASON,
	SMD_DS_CORNER,
	SMD_DS_BYPASS,
	SMD_DS_FLOOR_CORNER,
	SMD_DS_LEVEL,
	SMD_DS_FLOOR_LEVEL,
	SMD_DS_MODE_BOB,
	SMD_DS_PIN_CTRL_VOLTAGE1,
	SMD_DS_PIN_CTRL_VOLTAGE2,
	SMD_DS_PIN_CTRL_VOLTAGE3,
}smd_ds_param;

/* How the RPM aggregates a parameter between masters. */
typedef enum smd_ds_aggregation{
	SMD_DS_AGG_MAX,
	SMD_DS_AGG_SUM,
	SMD_DS_AGG_MIN,
	SMD_DS_AGG_OR,
}smd_ds_aggregation;

typedef struct smd_ds_param_info{
	const char*name;
	const char*property;
	uint32_t min;
	uint32_t max;
	uint32_t type_mask;
	smd_ds_aggregation aggregation;
}smd_ds_param_info;

typedef struct smd_ds_mode{
	uint32_t generic;
	uint32_t hardware;
	uint32_t framework;
	uint32_t min_load_uA;
}smd_ds_mode;

struct smd_ds_resource;

typedef struct smd_ds_voter{
	struct smd_ds_resource*res;
	device*dev;
	char*name;
	regulator_desc desc;
	regulator_dev*rdev;
	uint32_t param[SMD_DS_MAX_PARAMS];
	uint32_t valid;
	uint32_t system_load;
	uint32_t pin_ctrl_mask[2];
	unsigned int voltage_index;
	unsigned int mode_index;
	unsigned int mode_count;
	smd_ds_mode modes[SMD_DS_MAX_MODES];
	bool set_active;
	bool set_sleep;
	bool always_send_voltage;
	bool always_send_current;
	bool use_pin_ctrl;
	bool enabled;
}smd_ds_voter;

typedef struct smd_ds_resource{
	uint32_t magic;
	device*dev;
	struct qcom_smd_rpm*rpm;
	char*resource_name;
	uint32_t resource_type;
	uint32_t resource_id;
	smd_ds_regulator_type type;
	smd_ds_hw_type hw_type;
	uint32_t hpm_min_load;
	smd_ds_voter*voters[SMD_DS_MAX_VOTERS];
	unsigned int count;
	uint32_t sent_active[SMD_DS_MAX_PARAMS];
	uint32_t sent_active_valid;
	uint32_t sent_sleep[SMD_DS_MAX_PARAMS];
	uint32_t sent_sleep_valid;
	mutex lock;
	bool send_defaults;
	bool sleep_sent;
	bool probing;
}smd_ds_resource;

extern const regulator_ops smd_ds_ldo_ops;
extern const regulator_ops smd_ds_smps_ops;
extern const regulator_ops smd_ds_switch_ops;
extern const regulator_ops smd_ds_ncp_ops;
extern const regulator_ops smd_ds_bob_ops;
extern int smd_ds_resource_probe(device*dev);
extern int smd_ds_resource_remove(device*dev);
extern int smd_ds_voter_probe(device*dev);
extern int smd_ds_voter_remove(device*dev);

#endif
