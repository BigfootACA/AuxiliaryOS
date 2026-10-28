/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include"../../drivers/soc/firmware/qcom-scm/tzmem.h"
#include"../../drivers/soc/firmware/qcom-scm/scm-state.h"
#include<kernel/tests/selftest.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/genalloc.h>
#include<kernel/task/task-api.h>
#include<errno.h>
#include<string.h>

typedef struct qcom_tzmem_test_fixture{
	device dev;
	dma_addr_t next_dma;
	uint64_t next_handle;
	unsigned allocs,frees,bridge_creates,bridge_deletes;
	int alloc_error,free_error,create_error,delete_error;
}qcom_tzmem_test_fixture;

typedef struct qcom_tzmem_test_worker{
	qcom_tzmem_pool*pool;
	completion*start;
	void*address;
}qcom_tzmem_test_worker;

static unsigned qcom_tzmem_test_passed,qcom_tzmem_test_failed;
static const uint8_t qcom_tzmem_test_zero_page[PAGE_SIZE]={0};

static void qcom_tzmem_test_check(bool passed,const char*name){
	if(passed)qcom_tzmem_test_passed++,log_info("PASS: %s",name);
	else qcom_tzmem_test_failed++,log_error("FAIL: %s",name);
}

static int qcom_tzmem_test_alloc_area(
	void*context,device*dev,size_t size,void**cpu,dma_addr_t*dma
){
	qcom_tzmem_test_fixture*test=context;
	(void)dev;
	if(test->alloc_error)return test->alloc_error;
	*cpu=mm_mem_alloc_align(PAGE_SIZE,size);
	if(!*cpu)return errno?:ENOMEM;
	*dma=test->next_dma,test->next_dma+=size,test->allocs++;
	return 0;
}

static int qcom_tzmem_test_free_area(
	void*context,device*dev,size_t size,void*cpu,dma_addr_t dma
){
	qcom_tzmem_test_fixture*test=context;
	(void)dev,(void)size,(void)dma;
	if(test->free_error)return test->free_error;
	mm_mem_free(cpu);
	test->frees++;
	return 0;
}

static int qcom_tzmem_test_bridge_create(
	void*context,qcom_scm_state*scm,uint64_t address,size_t size,
	uint64_t*handle,bool*shared
){
	qcom_tzmem_test_fixture*test=context;
	(void)scm,(void)address,(void)size;
	test->bridge_creates++;
	*handle=++test->next_handle;
	*shared=true;
	return test->create_error;
}

static int qcom_tzmem_test_bridge_delete(
	void*context,qcom_scm_state*scm,uint64_t handle
){
	qcom_tzmem_test_fixture*test=context;
	(void)scm,(void)handle;
	if(test->delete_error)return test->delete_error;
	test->bridge_deletes++;
	return 0;
}

static const qcom_tzmem_ops qcom_tzmem_test_ops={
	.alloc=qcom_tzmem_test_alloc_area,
	.free=qcom_tzmem_test_free_area,
	.bridge_create=qcom_tzmem_test_bridge_create,
	.bridge_delete=qcom_tzmem_test_bridge_delete,
};

static void qcom_tzmem_test_fixture_init(qcom_tzmem_test_fixture*test){
	memzero(test,sizeof(*test));
	test->next_dma=0x10000000U;
}

static int qcom_tzmem_test_static_lifetime(void){
	qcom_tzmem_test_fixture test;
	qcom_tzmem_pool_config config={
		.initial_size=2U*PAGE_SIZE,
		.policy=QCOM_TZMEM_POLICY_STATIC,
		.max_size=2U*PAGE_SIZE,
	};
	qcom_tzmem_pool*pool=NULL;
	void*a=NULL,*b=NULL,*extra=NULL,*foreign=NULL;
	uint64_t physical=0;
	size_t rounded=0;
	int r;
	qcom_tzmem_test_fixture_init(&test);
	r=qcom_tzmem_test_pool_create(&test.dev,&config,&qcom_tzmem_test_ops,&test,&pool);
	if(r||!pool)return EIO;
	a=qcom_tzmem_test_alloc(pool,1U,false);
	b=qcom_tzmem_test_alloc(pool,PAGE_SIZE,false);
	if(!a||!b){
		if(a)qcom_tzmem_test_free(pool,a);
		if(b)qcom_tzmem_test_free(pool,b);
		(void)qcom_tzmem_test_pool_destroy(pool);
		return ENOMEM;
	}
	qcom_tzmem_test_check(
		a&&b&&a!=b,"static pool allocates page-granular chunks without growth"
	);
	qcom_tzmem_test_check(
		!qcom_tzmem_test_alloc(pool,0,false)&&errno==EINVAL,
		"zero-size allocation is rejected"
	);
	extra=qcom_tzmem_test_alloc(pool,1U,false);
	qcom_tzmem_test_check(
		!extra&&errno==ENOSPC&&test.allocs==1U,
		"atomic allocation fails without growing an exhausted static pool"
	);
	if(extra)qcom_tzmem_test_free(pool,extra);
	qcom_tzmem_test_check(
		!qcom_tzmem_test_to_phys(pool,(uint8_t*)a+37U,&physical)&&
		physical==test.next_dma-2U*PAGE_SIZE+37U,
		"interior address resolves to its physical offset"
	);
	foreign=mm_mem_alloc_align(PAGE_SIZE,PAGE_SIZE);
	qcom_tzmem_test_check(
		qcom_tzmem_test_to_phys(pool,foreign,&physical)==ENOENT&&
		qcom_tzmem_test_free(pool,foreign)==ENOENT&&
		qcom_tzmem_test_free(pool,NULL)==EINVAL,
		"foreign lookup/free and zero free are rejected"
	);
	mm_mem_free(foreign),foreign=NULL;
	memset(a,0xa5,PAGE_SIZE);
	if(qcom_tzmem_test_free(pool,a)==0){
		a=qcom_tzmem_test_alloc(pool,PAGE_SIZE,false);
			qcom_tzmem_test_check(
				a&&memcmp(a,qcom_tzmem_test_zero_page,PAGE_SIZE)==0,
				"freed chunks are cleared and reused");
	}else qcom_tzmem_test_check(false,"freed chunks are cleared and reused");
	r=qcom_tzmem_test_pool_destroy(pool);
	qcom_tzmem_test_check(r==EBUSY,"pool teardown rejects outstanding allocations");
	if(!r)return EIO;
	if(a)qcom_tzmem_test_free(pool,a);
	if(b)qcom_tzmem_test_free(pool,b);
	qcom_tzmem_test_check(
		qcom_tzmem_test_round_size(1U,&rounded)==0&&rounded==PAGE_SIZE&&
		qcom_tzmem_test_round_size(SIZE_MAX,&rounded)==EOVERFLOW,
		"page rounding checks overflow"
	);
	r=qcom_tzmem_test_pool_destroy(pool);
	qcom_tzmem_test_check(!r&&test.frees==1U,"idle pool releases its backing area");
	return r;
}

static int qcom_tzmem_test_fragmentation(void){
	qcom_tzmem_test_fixture test;
	qcom_tzmem_pool_config config={
		.initial_size=4U*PAGE_SIZE,
		.policy=QCOM_TZMEM_POLICY_STATIC,
	};
	qcom_tzmem_pool*pool=NULL;
	void*chunk[4]={0},*joined=NULL;
	void*middle=NULL;
	int r;
	qcom_tzmem_test_fixture_init(&test);
	r=qcom_tzmem_test_pool_create(&test.dev,&config,&qcom_tzmem_test_ops,&test,&pool);
	if(r||!pool)return EIO;
	for(unsigned index=0;index<ARRAY_SIZE(chunk);index++)
		chunk[index]=qcom_tzmem_test_alloc(pool,PAGE_SIZE,false);
	if(chunk[1])middle=chunk[1],qcom_tzmem_test_free(pool,chunk[1]),chunk[1]=NULL;
	if(chunk[2])qcom_tzmem_test_free(pool,chunk[2]),chunk[2]=NULL;
	joined=qcom_tzmem_test_alloc(pool,2U*PAGE_SIZE,false);
	qcom_tzmem_test_check(joined==middle,"adjacent freed pages satisfy a larger allocation");
	if(joined)qcom_tzmem_test_free(pool,joined);
	for(unsigned index=0;index<ARRAY_SIZE(chunk);index++)
		if(chunk[index])qcom_tzmem_test_free(pool,chunk[index]);
	r=qcom_tzmem_test_pool_destroy(pool);
	return r;
}

static int qcom_tzmem_test_growth(void){
	qcom_tzmem_test_fixture test;
	qcom_tzmem_pool_config demand={
		.initial_size=PAGE_SIZE,
		.policy=QCOM_TZMEM_POLICY_ON_DEMAND,
		.max_size=4U*PAGE_SIZE,
	};
	qcom_tzmem_pool_config multiplier={
		.initial_size=PAGE_SIZE,
		.policy=QCOM_TZMEM_POLICY_MULTIPLIER,
		.increment=2U,
		.max_size=4U*PAGE_SIZE,
	};
	qcom_tzmem_pool*pool=NULL;
	void*large=NULL,*extra=NULL,*oversized=NULL;
	int r;
	qcom_tzmem_test_fixture_init(&test);
	r=qcom_tzmem_test_pool_create(&test.dev,&demand,&qcom_tzmem_test_ops,&test,&pool);
	if(r||!pool)return EIO;
	large=qcom_tzmem_test_alloc(pool,3U*PAGE_SIZE,true);
	qcom_tzmem_test_check(
		large&&gen_pool_size(pool->allocator)==4U*PAGE_SIZE,
		"on-demand growth adds the requested bounded area"
	);
	extra=qcom_tzmem_test_alloc(pool,2U*PAGE_SIZE,true);
	qcom_tzmem_test_check(
		!extra&&errno==ENOSPC,
		"on-demand growth respects its maximum"
	);
	oversized=qcom_tzmem_test_alloc(pool,SIZE_MAX,true);
	qcom_tzmem_test_check(
		!oversized&&errno==EOVERFLOW,
		"oversized allocation is rejected before growth"
	);
	if(extra)qcom_tzmem_test_free(pool,extra);
	if(oversized)qcom_tzmem_test_free(pool,oversized);
	if(large)qcom_tzmem_test_free(pool,large);
	r=qcom_tzmem_test_pool_destroy(pool);
	if(r)return r;
	qcom_tzmem_test_fixture_init(&test);
	pool=NULL;
	r=qcom_tzmem_test_pool_create(&test.dev,&multiplier,&qcom_tzmem_test_ops,&test,&pool);
	if(r||!pool)return EIO;
	large=qcom_tzmem_test_alloc(pool,2U*PAGE_SIZE,true);
	qcom_tzmem_test_check(
		large&&gen_pool_size(pool->allocator)==3U*PAGE_SIZE,
		"multiplier growth adds a bounded area"
	);
	extra=qcom_tzmem_test_alloc(pool,2U*PAGE_SIZE,true);
	qcom_tzmem_test_check(
		!extra&&errno==ENOSPC&&
		gen_pool_size(pool->allocator)==3U*PAGE_SIZE,
		"multiplier growth stops at its maximum"
	);
	if(extra)qcom_tzmem_test_free(pool,extra);
	if(large)qcom_tzmem_test_free(pool,large);
	r=qcom_tzmem_test_pool_destroy(pool);
	return r;
}

static int qcom_tzmem_test_bridge_lifetime(void){
	qcom_tzmem_test_fixture test;
	qcom_tzmem_pool_config config={
		.initial_size=PAGE_SIZE,
		.policy=QCOM_TZMEM_POLICY_STATIC,
	};
	qcom_tzmem_pool*pool=NULL;
	int r;
	qcom_tzmem_test_fixture_init(&test);
	test.create_error=EIO,test.delete_error=EBUSY;
	r=qcom_tzmem_test_pool_create(&test.dev,&config,&qcom_tzmem_test_ops,&test,&pool);
	qcom_tzmem_test_check(
		r==EBUSY&&pool&&test.allocs==1U&&!test.frees&&test.bridge_deletes==0U,
		"failed bridge cleanup retains the allocated area"
	);
	if(!pool)return EIO;
	if(r!=EBUSY){
		if(!r){
			(void)qcom_tzmem_test_pool_destroy(pool);
			return EIO;
		}
		test.delete_error=0;
		(void)qcom_tzmem_test_pool_destroy(pool);
		return r;
	}
	test.delete_error=0;
	r=qcom_tzmem_test_pool_destroy(pool);
	qcom_tzmem_test_check(
		!r&&test.frees==1U&&test.bridge_deletes==1U,
		"retained bridge area is released after deletion succeeds"
	);
	if(r)return r;

	qcom_tzmem_test_fixture_init(&test);
	pool=NULL;
	r=qcom_tzmem_test_pool_create(&test.dev,&config,&qcom_tzmem_test_ops,&test,&pool);
	if(r||!pool)return EIO;
	test.delete_error=EBUSY;
	r=qcom_tzmem_test_pool_destroy(pool);
	qcom_tzmem_test_check(
		r==EBUSY&&test.frees==0U,
		"bridge delete failure retains backing memory"
	);
	if(!r)return EIO;
	test.delete_error=0;
	r=qcom_tzmem_test_pool_destroy(pool);
	qcom_tzmem_test_check(!r&&test.frees==1U,"bridge deletion retry releases retained memory");
	return r;
}

static int qcom_tzmem_test_alloc_worker(void*context){
	qcom_tzmem_test_worker*worker=context;
	int r=wait_for_completion_timeout(worker->start,3000U);
	if(r)return r;
	worker->address=qcom_tzmem_test_alloc(worker->pool,PAGE_SIZE,false);
	if(!worker->address)return errno?:ENOMEM;
	return 0;
}

static int qcom_tzmem_test_concurrent(void){
	qcom_tzmem_test_fixture test;
	qcom_tzmem_pool_config config={
		.initial_size=4U*PAGE_SIZE,
		.policy=QCOM_TZMEM_POLICY_STATIC,
	};
	qcom_tzmem_pool*pool=NULL;
	completion start;
	qcom_tzmem_test_worker workers[4]={0};
	task*threads[ARRAY_SIZE(workers)]={0};
	bool started[ARRAY_SIZE(workers)]={0},ready=true;
	int r;
	qcom_tzmem_test_fixture_init(&test);
	if((r=qcom_tzmem_test_pool_create(
		&test.dev,&config,&qcom_tzmem_test_ops,&test,&pool
	))!=0||!pool)return EIO;
	completion_init(&start,"tzmem-start");
	for(unsigned index=0;index<ARRAY_SIZE(workers);index++){
		workers[index].pool=pool,workers[index].start=&start;
		threads[index]=task_create_kernel_ex(
			"tzmem-allocate",qcom_tzmem_test_alloc_worker,&workers[index],
			TASK_PRIORITY_DEFAULT,false
		);
		if(!threads[index]||task_start(threads[index]))ready=false;
		else started[index]=true;
	}
	complete_all(&start);
	for(unsigned index=0;index<ARRAY_SIZE(workers);index++)if(started[index]){
		int code=-1;
		if(task_join(threads[index],&code)||code)ready=false;
	}else if(threads[index])task_free(threads[index]);
	for(unsigned index=0;index<ARRAY_SIZE(workers);index++)
		if(started[index]&&!workers[index].address)ready=false;
	for(unsigned i=0;i<ARRAY_SIZE(workers);i++)for(unsigned j=i+1U;j<ARRAY_SIZE(workers);j++)
		if(workers[i].address&&workers[j].address&&
			workers[i].address==workers[j].address)ready=false;
	for(unsigned index=0;index<ARRAY_SIZE(workers);index++)
		if(workers[index].address)qcom_tzmem_test_free(pool,workers[index].address);
	qcom_tzmem_test_check(ready,"concurrent allocations return distinct page chunks");
	r=qcom_tzmem_test_pool_destroy(pool);
	return r;
}

static int qcom_tzmem_test_state_owned(void){
	qcom_tzmem_test_fixture test;
	qcom_tzmem_pool_config config={
		.initial_size=PAGE_SIZE,
		.policy=QCOM_TZMEM_POLICY_STATIC,
	};
	qcom_tzmem_pool*pool=NULL;
	qcom_scm_state*scm;
	void*address=NULL;
	uint64_t physical=UINT64_MAX;
	int r;
	qcom_tzmem_test_fixture_init(&test);
	r=qcom_tzmem_test_pool_create(&test.dev,&config,&qcom_tzmem_test_ops,&test,&pool);
	if(r||!pool)return EIO;
	scm=qcom_tzmem_test_pool_state(pool);
	if(!scm){
		(void)qcom_tzmem_test_pool_destroy(pool);
		return EIO;
	}
	spinlock_init(&scm->tzmem_lock);
	scm->tzmem_pool=pool;
	r=qcom_tzmem_scm_alloc(scm,64U,true,&address);
	qcom_tzmem_test_check(!r&&address,"SCM state allocates from its internal TZ pool");
	if(!r&&address)r=qcom_tzmem_scm_to_phys(scm,(uint8_t*)address+17U,&physical);
	qcom_tzmem_test_check(!r&&physical==test.next_dma-PAGE_SIZE+17U,
		"SCM state resolves interior DMA addresses");
	qcom_tzmem_test_check(!qcom_tzmem_scm_can_release(scm,1U)&&
		qcom_tzmem_scm_can_release(scm,0U)==EBUSY,
		"teardown permits only the retained extended-argument slot");
	if(address){
		int cleanup=qcom_tzmem_scm_free(scm,address);
		if(!r)r=cleanup;
	}
	qcom_tzmem_test_check(!r&&!qcom_tzmem_scm_can_release(scm,0U),
		"returning the slot releases internal pool ownership");
	r=qcom_tzmem_test_pool_destroy(pool);
	qcom_tzmem_test_check(!r&&test.allocs==test.frees&&
		test.bridge_creates==1U&&test.bridge_deletes==1U,
		"internal pool drops its single shared-area bridge after slot release");
	return r;
}

static int qcom_tzmem_selftest(void){
	qcom_tzmem_test_passed=qcom_tzmem_test_failed=0;
	qcom_tzmem_test_check(!qcom_tzmem_test_static_lifetime(),"static lifetime test completes");
	qcom_tzmem_test_check(!qcom_tzmem_test_fragmentation(),"fragmentation test completes");
	qcom_tzmem_test_check(!qcom_tzmem_test_growth(),"growth policy test completes");
	qcom_tzmem_test_check(!qcom_tzmem_test_bridge_lifetime(),"bridge lifetime test completes");
	qcom_tzmem_test_check(!qcom_tzmem_test_concurrent(),"concurrent allocator test completes");
	qcom_tzmem_test_check(!qcom_tzmem_test_state_owned(),
		"SCM-owned slot and teardown accounting completes"
	);
	log_info(
		"=== Qualcomm TZ memory self test: %u passed, %u failed ===",
		qcom_tzmem_test_passed,qcom_tzmem_test_failed
	);
	return qcom_tzmem_test_failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	qcom_tzmem,"qcom-tzmem","Qualcomm TZ memory pool self test",
	qcom_tzmem_selftest,SELFTEST_DEFAULT
);
