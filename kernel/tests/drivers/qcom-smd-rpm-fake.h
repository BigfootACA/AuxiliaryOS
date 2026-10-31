/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Test-only RPM-SMD transport. It implements the public RPM-SMD ABI for
 * selftests so resource clients can be exercised without an SMD endpoint.
 */

#ifndef KERNEL_TESTS_DRIVERS_QCOM_SMD_RPM_FAKE_H
#define KERNEL_TESTS_DRIVERS_QCOM_SMD_RPM_FAKE_H
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<kernel/soc/qcom/smd-rpm.h>
#ifdef __cplusplus
extern "C"{
#endif

#define QCOM_SMD_RPM_FAKE_MAX_TRANSFERS 16U
#define QCOM_SMD_RPM_FAKE_MAX_BYTES 256U

typedef struct qcom_smd_rpm_fake_transfer{
	int state;
	uint32_t resource_type;
	uint32_t resource_id;
	size_t count;
	const uint8_t *data;
}qcom_smd_rpm_fake_transfer;

typedef struct qcom_smd_rpm_fake{
	device provider;
	struct qcom_smd_rpm *rpm;
	int error;
	unsigned int count;
	unsigned int calls;
	unsigned int fail_at;
	int fail_error;
	uint8_t data[QCOM_SMD_RPM_FAKE_MAX_TRANSFERS]
		    [QCOM_SMD_RPM_FAKE_MAX_BYTES];
	qcom_smd_rpm_fake_transfer transfers[QCOM_SMD_RPM_FAKE_MAX_TRANSFERS];
}qcom_smd_rpm_fake;

/* Register a provider device; children must have it in their parent chain. */
extern int qcom_smd_rpm_fake_init(qcom_smd_rpm_fake *fake,const char *name);
extern void qcom_smd_rpm_fake_cleanup(qcom_smd_rpm_fake *fake);
extern void qcom_smd_rpm_fake_reset(qcom_smd_rpm_fake *fake);
/* Returned without taking a reference. */
extern struct qcom_smd_rpm *qcom_smd_rpm_fake_handle(qcom_smd_rpm_fake *fake);
/* Errno returned by subsequent writes; 0 restores success. */
extern void qcom_smd_rpm_fake_set_error(qcom_smd_rpm_fake *fake,int error);
/* Fail only write number @call (one-based) after this call. */
extern void qcom_smd_rpm_fake_fail_once(qcom_smd_rpm_fake *fake,
	unsigned int call,int error);
extern unsigned int qcom_smd_rpm_fake_count(qcom_smd_rpm_fake *fake);
extern const qcom_smd_rpm_fake_transfer *qcom_smd_rpm_fake_get(
	qcom_smd_rpm_fake *fake,unsigned int index);

#ifdef __cplusplus
}
#endif
#endif
