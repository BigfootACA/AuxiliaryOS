/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_QCOM_SMD_RPM_SMD_RPM_H
#define KERNEL_DRIVERS_SOC_QCOM_SMD_RPM_SMD_RPM_H

#include<defines.h>
#include<kernel/core/driver.h>
#include<kernel/soc/qcom/smd-rpm.h>

typedef struct qcom_smd_rpm_transport_ops{
	int(*send)(struct qcom_smd_rpm*rpm,const void*data,size_t length);
}qcom_smd_rpm_transport_ops;

/* Test-only transport lifetime; production drivers use the RPMsg path. */
struct qcom_smd_rpm *qcom_smd_rpm_create(
	device*owner,const qcom_smd_rpm_transport_ops*ops,void*private
);
void qcom_smd_rpm_destroy(struct qcom_smd_rpm*rpm);
void *qcom_smd_rpm_private(struct qcom_smd_rpm*rpm);
void qcom_smd_rpm_test_receive(struct qcom_smd_rpm*rpm,const void*data,size_t length);
void qcom_smd_rpm_test_set_timeout(struct qcom_smd_rpm*rpm,uint64_t timeout_ms);
void qcom_smd_rpm_test_set_regulator_read_only(struct qcom_smd_rpm*rpm,bool enabled);
uint32_t qcom_smd_rpm_test_pending(struct qcom_smd_rpm*rpm);
unsigned qcom_smd_rpm_test_live_count(void);
unsigned qcom_smd_rpm_test_claim_count(void);
bool qcom_smd_rpm_test_claim_invariant(void);
void qcom_smd_rpm_test_fail_claim_alloc(struct qcom_smd_rpm*rpm);
void qcom_smd_rpm_test_fail_claim_alloc_after(
	struct qcom_smd_rpm*rpm,unsigned successful_allocations
);

/*
 * One RPM parameter (resource type, id and KVP key) has a single owner.
 * Independent voters on the same parameter would overwrite each other, so a
 * provider must claim every parameter it writes and fail on a conflict.
 * Kernel providers create keys from DT resources; callers must not expose
 * arbitrary claim creation to untrusted input. Release claims on probe unwind.
 */
int qcom_smd_rpm_claim_key(
	struct qcom_smd_rpm*rpm,uint32_t type,uint32_t id,uint32_t key,void*owner
);
void qcom_smd_rpm_release_key(
	struct qcom_smd_rpm*rpm,uint32_t type,uint32_t id,uint32_t key,void*owner
);
void qcom_smd_rpm_release_owner(struct qcom_smd_rpm*rpm,void*owner);

#endif
