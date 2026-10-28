/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#ifndef _KERNEL_SOC_QCOM_TZMEM_H
#define _KERNEL_SOC_QCOM_TZMEM_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>

typedef struct qcom_tzmem_pool qcom_tzmem_pool;

typedef enum qcom_tzmem_policy{
	QCOM_TZMEM_POLICY_STATIC=1,
	QCOM_TZMEM_POLICY_MULTIPLIER,
	QCOM_TZMEM_POLICY_ON_DEMAND,
}qcom_tzmem_policy;

typedef struct qcom_tzmem_pool_config{
	size_t initial_size;
	qcom_tzmem_policy policy;
	size_t increment;
	size_t max_size;
}qcom_tzmem_pool_config;

/* On cleanup failure, create may return a retained pool through *out. */
extern int qcom_tzmem_pool_create(
	const qcom_tzmem_pool_config*config,qcom_tzmem_pool**out
);
/* May sleep; serialize with users. Returns EBUSY while chunks remain live. */
extern int qcom_tzmem_pool_destroy(qcom_tzmem_pool*pool);
/* can_sleep=false uses existing backing only and never grows the pool. */
extern void*qcom_tzmem_alloc(qcom_tzmem_pool*pool,size_t size,bool can_sleep);
extern int qcom_tzmem_free(qcom_tzmem_pool*pool,void*address);
extern int qcom_tzmem_to_phys(
	qcom_tzmem_pool*pool,const void*address,uint64_t*physical
);

#endif
