/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm RPM-SMD regulator definitions, adapted from Linux
 * drivers/regulator/qcom_smd-regulator.c.
 */

#ifndef KERNEL_DRIVERS_POWER_REGULATOR_QCOM_SMD_REGULATOR_H
#define KERNEL_DRIVERS_POWER_REGULATOR_QCOM_SMD_REGULATOR_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/qcom/smd-rpm.h>

#define SMD_REG_MAX_RAILS 48U
#define SMD_REG_MAX_REQUESTS 3U

#define SMD_REG_KEY_SWEN 0x6e657773U /* "swen" */
#define SMD_REG_KEY_UV 0x00007675U /* "uv" */
#define SMD_REG_KEY_MA 0x0000616dU /* "ma" */

#define SMD_REG_RESOURCE_SMPA 0x61706d73U
#define SMD_REG_RESOURCE_SMPB 0x62706d73U
#define SMD_REG_RESOURCE_LDOA 0x616f646cU
#define SMD_REG_RESOURCE_LDOB 0x626f646cU
#define SMD_REG_RESOURCE_VSA 0x00617376U
#define SMD_REG_RESOURCE_BOBB 0x62626f62U
#define SMD_REG_RESOURCE_RWCX 0x78637772U
#define SMD_REG_RESOURCE_RWMX 0x786d7772U
#define SMD_REG_RESOURCE_RWLC 0x636c7772U
#define SMD_REG_RESOURCE_RWLM 0x6d6c7772U

enum smd_regulator_kind{
	SMD_REG_KIND_VOLTAGE,
	SMD_REG_KIND_SWITCH,
	SMD_REG_KIND_BOB,
};

struct smd_regulator_range{
	uint32_t min_uV;
	uint32_t step_uV;
	uint16_t min_sel;
	uint16_t max_sel;
};

struct smd_regulator_hw{
	const char*name;
	uint32_t resource_type;
	uint32_t resource_id;
	enum smd_regulator_kind kind;
	const struct smd_regulator_range*ranges;
	uint8_t num_ranges;
	uint16_t n_voltages;
	const char*supply;
};

struct smd_regulator_table{
	const struct smd_regulator_hw*rails;
	size_t num_rails;
};

struct qcom_smd_regulator{
	device*dev;
	struct qcom_smd_rpm*rpm;
	const struct smd_regulator_hw*hw;
	regulator_desc desc;
	regulator_dev*rdev;
	int selector;
	int uV;
	uint32_t load;
	bool enabled;
	bool enabled_updated;
	bool uv_updated;
	bool load_updated;
};

typedef struct smd_regulator_data{
	struct qcom_smd_rpm*rpm;
	const struct smd_regulator_table*table;
	size_t count;
	struct qcom_smd_regulator*rails[SMD_REG_MAX_RAILS];
}smd_regulator_data;

extern const regulator_ops smd_regulator_voltage_ops;
extern const regulator_ops smd_regulator_switch_ops;
extern const regulator_ops smd_regulator_bob_ops;
extern int qcom_smd_regulator_core_probe(device*dev);
extern int qcom_smd_regulator_core_remove(device*dev);

#endif
