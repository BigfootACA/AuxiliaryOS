/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_SOC_QCOM_CRM_H
#define KERNEL_SOC_QCOM_CRM_H
#include <kernel/core/driver.h>

#define QCOM_CRM_MAX_STATES 5U
typedef struct qcom_crm_client qcom_crm_client;

extern qcom_crm_client*qcom_crm_get(device*consumer,const char*name,unsigned drv);
extern void qcom_crm_put(qcom_crm_client*client);
extern int qcom_crm_set_bw(qcom_crm_client*client,unsigned node,const uint32_t*votes,unsigned count);

#endif
