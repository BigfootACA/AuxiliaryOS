/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm RPM-SMD client interface.
 */

#ifndef INCLUDE_KERNEL_SOC_QCOM_SMD_RPM_H
#define INCLUDE_KERNEL_SOC_QCOM_SMD_RPM_H
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<kernel/core/driver.h>
#ifdef __cplusplus
extern "C"{
#endif

struct qcom_smd_rpm;

#define QCOM_SMD_RPM_ACTIVE_STATE 0
#define QCOM_SMD_RPM_SLEEP_STATE 1

extern int qcom_rpm_smd_write(struct qcom_smd_rpm *rpm, int state,
	uint32_t resource_type, uint32_t resource_id,
	const void *buf, size_t count);
extern struct qcom_smd_rpm *qcom_smd_rpm_get(device *child);
extern void qcom_smd_rpm_put(struct qcom_smd_rpm *rpm);

#ifdef __cplusplus
}
#endif
#endif
