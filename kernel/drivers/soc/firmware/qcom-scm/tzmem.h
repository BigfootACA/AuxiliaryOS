/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#ifndef _KERNEL_DRIVERS_SOC_FIRMWARE_QCOM_SCM_TZMEM_H
#define _KERNEL_DRIVERS_SOC_FIRMWARE_QCOM_SCM_TZMEM_H

#include<kernel/soc/qcom/tzmem.h>
#include<kernel/soc/dma.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/sync.h>

typedef struct qcom_scm_state qcom_scm_state;
typedef struct gen_pool gen_pool;
typedef struct qcom_tzmem_area qcom_tzmem_area;
typedef struct qcom_tzmem_chunk qcom_tzmem_chunk;

typedef struct qcom_tzmem_ops{
	int(*alloc)(void*context,device*dev,size_t size,void**cpu,dma_addr_t*dma);
	int(*free)(void*context,device*dev,size_t size,void*cpu,dma_addr_t dma);
	int(*bridge_create)(
		void*context,qcom_scm_state*scm,uint64_t address,size_t size,
		uint64_t*handle,bool*shared
	);
	int(*bridge_delete)(void*context,qcom_scm_state*scm,uint64_t handle);
}qcom_tzmem_ops;

struct qcom_tzmem_area{
	qcom_tzmem_area*next;
	qcom_tzmem_chunk*chunks;
	void*cpu;
	dma_addr_t dma;
	size_t size;
	uint64_t bridge_handle;
	bool shared;
	bool bridge_uncertain;
};

struct qcom_tzmem_chunk{
	qcom_tzmem_chunk*next;
	void*address;
	size_t size;
};

struct qcom_tzmem_pool{
	qcom_scm_state*scm;
	gen_pool*allocator;
	qcom_tzmem_area*areas;
	qcom_tzmem_chunk*free_chunks;
	qcom_tzmem_chunk*allocations;
	const qcom_tzmem_ops*ops;
	void*ops_context;
	mutex growth_lock;
	spinlock lock;
	size_t increment;
	size_t max_size;
	size_t backing_size;
	size_t active_count;
	qcom_tzmem_policy policy;
	bool registered;
	bool internal;
	bool destroying;
};

extern int qcom_scm_setup_tzmem_pool(qcom_scm_state*scm);
extern int qcom_scm_release_tzmem_pool(qcom_scm_state*scm);
extern int qcom_tzmem_state_register(
	qcom_scm_state*scm,qcom_tzmem_pool*pool,bool internal
);
extern void qcom_tzmem_state_unregister(
	qcom_scm_state*scm,qcom_tzmem_pool*pool,bool internal
);
extern unsigned qcom_tzmem_state_external_count(qcom_scm_state*scm);
extern int qcom_tzmem_scm_alloc(
	qcom_scm_state*scm,size_t size,bool can_sleep,void**address
);
extern int qcom_tzmem_scm_free(qcom_scm_state*scm,void*address);
extern int qcom_tzmem_scm_to_phys(
	qcom_scm_state*scm,const void*address,uint64_t*physical
);
extern int qcom_tzmem_scm_can_release(qcom_scm_state*scm,unsigned active_allowed);
/* SHM bridges the SCM's own pool holds, and its live allocations. */
extern unsigned qcom_tzmem_scm_bridges(qcom_scm_state*scm,size_t*allocations);

extern int qcom_tzmem_test_pool_create(
	device*dev,const qcom_tzmem_pool_config*config,const qcom_tzmem_ops*ops,
	void*context,qcom_tzmem_pool**out
);
extern int qcom_tzmem_test_pool_destroy(qcom_tzmem_pool*pool);
extern qcom_scm_state*qcom_tzmem_test_pool_state(qcom_tzmem_pool*pool);
extern void*qcom_tzmem_test_alloc(qcom_tzmem_pool*pool,size_t size,bool can_sleep);
extern int qcom_tzmem_test_free(qcom_tzmem_pool*pool,void*address);
extern int qcom_tzmem_test_to_phys(
	qcom_tzmem_pool*pool,const void*address,uint64_t*physical
);
extern int qcom_tzmem_test_round_size(size_t size,size_t*out);

#endif
