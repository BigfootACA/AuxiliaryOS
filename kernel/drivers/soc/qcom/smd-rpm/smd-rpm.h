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
uint32_t qcom_smd_rpm_test_pending(struct qcom_smd_rpm*rpm);

#endif
