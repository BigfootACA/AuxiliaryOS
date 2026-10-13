/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef INCLUDE_KERNEL_SOC_QCOM_SMEM_STATE_H
#define INCLUDE_KERNEL_SOC_QCOM_SMEM_STATE_H

#include<stdint.h>

typedef struct device device;
typedef union of_node of_node;
typedef struct qcom_smem_state qcom_smem_state;
typedef struct qcom_smem_state_ops qcom_smem_state_ops;

struct qcom_smem_state_ops{
	int(*update_bits)(void*private,uint32_t mask,uint32_t value);
};

extern qcom_smem_state*qcom_smem_state_get(device*consumer,const char*name,unsigned*bit);
extern void qcom_smem_state_put(qcom_smem_state*state);
extern int qcom_smem_state_update_bits(qcom_smem_state*state,uint32_t mask,uint32_t value);
extern qcom_smem_state*qcom_smem_state_register(const of_node*node,const qcom_smem_state_ops*ops,void*private);
extern void qcom_smem_state_unregister(qcom_smem_state*state);

#endif
