/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#define TAG "qcom-scm"
#include"tzmem.h"
#include"scm-state.h"
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/genalloc.h>

static int qcom_tzmem_dma_alloc(
	void*context,device*dev,size_t size,void**cpu,dma_addr_t*dma
){
	(void)context;
	*dma=UINT64_MAX;
	*cpu=dma_alloc_coherent(dev,size,dma);
	return *cpu?0:(errno?:ENOMEM);
}

static int qcom_tzmem_dma_free(
	void*context,device*dev,size_t size,void*cpu,dma_addr_t dma
){
	(void)context;
	return dma_free_coherent_checked(dev,size,cpu,dma);
}

static int qcom_tzmem_bridge_create(
	void*context,qcom_scm_state*scm,uint64_t address,size_t size,
	uint64_t*handle,bool*shared
){
	(void)context;
	return qcom_scm_shm_bridge_create_region_state(
		scm,address,size,handle,shared
	);
}

static int qcom_tzmem_bridge_delete(
	void*context,qcom_scm_state*scm,uint64_t handle
){
	(void)context;
	return qcom_scm_shm_bridge_delete_state(scm,handle);
}

static const qcom_tzmem_ops qcom_tzmem_default_ops={
	.alloc=qcom_tzmem_dma_alloc,
	.free=qcom_tzmem_dma_free,
	.bridge_create=qcom_tzmem_bridge_create,
	.bridge_delete=qcom_tzmem_bridge_delete,
};

static int qcom_tzmem_round_size(size_t size,size_t*out){
	if(unlikely(!out||!size))return EINVAL;
	if(size>SIZE_MAX-(PAGE_SIZE-1U))return EOVERFLOW;
	*out=(size+PAGE_SIZE-1U)&~(PAGE_SIZE-1U);
	return 0;
}

static int qcom_tzmem_configure(
	const qcom_tzmem_pool_config*config,size_t*initial,size_t*maximum
){
	int r;
	if(unlikely(!config||!initial||!maximum))return EINVAL;
	switch(config->policy){
	case QCOM_TZMEM_POLICY_STATIC:
		if(!config->initial_size)return EINVAL;
		break;
	case QCOM_TZMEM_POLICY_MULTIPLIER:
		if(!config->initial_size||!config->increment)return EINVAL;
		break;
	case QCOM_TZMEM_POLICY_ON_DEMAND:
		break;
	default:
		return EINVAL;
	}
	*initial=0,*maximum=0;
	if(config->initial_size&&
		(r=qcom_tzmem_round_size(config->initial_size,initial))!=0)return r;
	if(config->max_size&&
		(r=qcom_tzmem_round_size(config->max_size,maximum))!=0)return r;
	if(*maximum&&*initial>*maximum)return EINVAL;
	return 0;
}

static void qcom_tzmem_retain_area(qcom_tzmem_pool*pool,qcom_tzmem_area*area){
	uintn_t flags=spinlock_lock_irqsave(&pool->lock);
	area->next=pool->areas,pool->areas=area;
	spinlock_unlock_irqrestore(&pool->lock,flags);
}

static int qcom_tzmem_backing_add(qcom_tzmem_pool*pool,size_t size){
	uintn_t flags=spinlock_lock_irqsave(&pool->lock);
	if(pool->backing_size>SIZE_MAX-size){
		pool->backing_size=SIZE_MAX;
		spinlock_unlock_irqrestore(&pool->lock,flags);
		return EOVERFLOW;
	}
	pool->backing_size+=size;
	spinlock_unlock_irqrestore(&pool->lock,flags);
	return 0;
}

static void qcom_tzmem_backing_remove(qcom_tzmem_pool*pool,size_t size){
	uintn_t flags=spinlock_lock_irqsave(&pool->lock);
	if(unlikely(pool->backing_size<size))WARN_ON(true);
	else pool->backing_size-=size;
	spinlock_unlock_irqrestore(&pool->lock,flags);
}

static int qcom_tzmem_pool_add_memory(qcom_tzmem_pool*pool,size_t size){
	qcom_tzmem_area*area;
	size_t chunk_count,bytes;
	uint64_t handle=0;
	bool shared=false;
	int alloc_r,r,cleanup;
	if((r=qcom_tzmem_round_size(size,&size))!=0)return r;
	chunk_count=size/PAGE_SIZE;
	if(unlikely(!chunk_count||chunk_count>SIZE_MAX/sizeof(qcom_tzmem_chunk)))return EOVERFLOW;
	if(unlikely(!(area=zalloc(sizeof(*area)))))return ENOMEM;
	bytes=chunk_count*sizeof(qcom_tzmem_chunk);
	area->chunks=zalloc(bytes);
	if(!area->chunks){
		free(area);
		return errno?:ENOMEM;
	}
	area->dma=UINT64_MAX,area->size=size;
	alloc_r=pool->ops->alloc(
		pool->ops_context,pool->scm->dev,size,&area->cpu,&area->dma
	);
	if(area->cpu&&(r=qcom_tzmem_backing_add(pool,size))!=0){
		area->bridge_uncertain=true;
		qcom_tzmem_retain_area(pool,area);
		return r;
	}
	if(alloc_r){
		r=alloc_r;
		goto fail;
	}
	if(unlikely(!area->cpu||area->dma==UINT64_MAX||
		((uintptr_t)area->cpu&(PAGE_SIZE-1U))||(area->dma&(PAGE_SIZE-1U))||
		area->dma>=UINT64_MAX-(size-1U))){
		r=EPROTO;
		goto fail;
	}
	memzero(area->cpu,size);
	r=pool->ops->bridge_create(
		pool->ops_context,pool->scm,area->dma,size,&handle,&shared
	);
	if(r){
		if(shared){
			area->bridge_handle=handle,area->shared=true;
			goto fail;
		}
		area->bridge_uncertain=true;
		qcom_tzmem_retain_area(pool,area);
		return r;
	}
	area->bridge_handle=handle,area->shared=shared;
	if((r=gen_pool_add_virt(
		pool->allocator,(uintptr_t)area->cpu,area->dma,size,-1
	))!=0)goto fail;
	{
		uintn_t flags=spinlock_lock_irqsave(&pool->lock);
		area->next=pool->areas,pool->areas=area;
		for(size_t index=0;index<chunk_count;index++){
			area->chunks[index].next=pool->free_chunks;
			pool->free_chunks=&area->chunks[index];
		}
		spinlock_unlock_irqrestore(&pool->lock,flags);
	}
	return 0;
fail:
	if(area->shared){
		cleanup=pool->ops->bridge_delete(
			pool->ops_context,pool->scm,area->bridge_handle
		);
		if(cleanup){
			qcom_tzmem_retain_area(pool,area);
			return cleanup;
		}
		area->shared=false;
	}
	if(area->cpu){
		cleanup=pool->ops->free(
			pool->ops_context,pool->scm->dev,size,area->cpu,area->dma
		);
		if(cleanup){
			qcom_tzmem_retain_area(pool,area);
			return cleanup;
		}
		qcom_tzmem_backing_remove(pool,size);
	}
	free(area->chunks);
	free(area);
	return r;
}

static int qcom_tzmem_pool_create_state(
	qcom_scm_state*scm,const qcom_tzmem_pool_config*config,
	const qcom_tzmem_ops*ops,void*context,bool internal,bool register_state,
	qcom_tzmem_pool**out
){
	qcom_tzmem_pool*pool;
	size_t initial,maximum;
	int r;
	if(unlikely(!scm||!scm->dev||!out))return EINVAL;
	*out=NULL;
	if((r=qcom_tzmem_configure(config,&initial,&maximum))!=0)return r;
	if(unlikely(!(pool=zalloc(sizeof(*pool)))))return errno?:ENOMEM;
	pool->scm=scm,pool->policy=config->policy;
	pool->increment=config->increment,pool->max_size=maximum;
	pool->ops=ops?:&qcom_tzmem_default_ops,pool->ops_context=context;
	pool->internal=internal;
	spinlock_init(&pool->lock);
	mutex_init(&pool->growth_lock,"qcom-tzmem-growth");
	pool->allocator=gen_pool_create(PAGE_SIZE_BITS,-1);
	if(!pool->allocator){
		r=errno?:ENOMEM;
		goto fail_pool;
	}
	if(register_state){
		if((r=qcom_tzmem_state_register(scm,pool,internal))!=0)goto fail_allocator;
		pool->registered=true;
	}
	if(initial&&(r=qcom_tzmem_pool_add_memory(pool,initial))!=0){
		if(pool->areas){
			*out=pool;
			return r;
		}
		if(pool->registered)
			qcom_tzmem_state_unregister(scm,pool,internal),pool->registered=false;
		goto fail_allocator;
	}
	*out=pool;
	return 0;
fail_allocator:
	(void)gen_pool_destroy(pool->allocator);
fail_pool:
	free(pool);
	return r;
}

static int qcom_tzmem_pool_destroy_state(qcom_tzmem_pool*pool){
	qcom_tzmem_area*area;
	uintn_t flags;
	int r,first_error=0;
	if(unlikely(!pool||!pool->scm))return EINVAL;
	if((r=mutex_lock_uninterruptible(&pool->growth_lock))!=0)return r;
	flags=spinlock_lock_irqsave(&pool->lock);
	if(pool->active_count){
		spinlock_unlock_irqrestore(&pool->lock,flags);
		mutex_unlock(&pool->growth_lock);
		return EBUSY;
	}
	pool->destroying=true;
	spinlock_unlock_irqrestore(&pool->lock,flags);
	for(area=pool->areas;area;area=area->next){
		if(area->bridge_uncertain){
			if(!first_error)first_error=EIO;
			continue;
		}
		if(area->shared){
			r=pool->ops->bridge_delete(
				pool->ops_context,pool->scm,area->bridge_handle
			);
			if(r){
				if(!first_error)first_error=r;
				continue;
			}
			area->shared=false,area->bridge_handle=0;
		}
		if(area->cpu){
			r=pool->ops->free(
				pool->ops_context,pool->scm->dev,area->size,
				area->cpu,area->dma
			);
			if(r){
				if(!first_error)first_error=r;
				continue;
			}
			area->cpu=NULL,area->dma=UINT64_MAX;
			qcom_tzmem_backing_remove(pool,area->size);
		}
	}
	if(first_error){
		mutex_unlock(&pool->growth_lock);
		return first_error;
	}
	if((r=gen_pool_destroy(pool->allocator))!=0){
		mutex_unlock(&pool->growth_lock);
		return r;
	}
	for(area=pool->areas;area;){
		qcom_tzmem_area*next=area->next;
		free(area->chunks);
		free(area);
		area=next;
	}
	if(pool->registered)
		qcom_tzmem_state_unregister(pool->scm,pool,pool->internal);
	mutex_unlock(&pool->growth_lock);
	free(pool);
	return 0;
}

static int qcom_tzmem_pool_grow(qcom_tzmem_pool*pool,size_t requested){
	size_t current,size,limit;
	uintn_t flags=spinlock_lock_irqsave(&pool->lock);
	current=pool->backing_size;
	spinlock_unlock_irqrestore(&pool->lock,flags);
	if(current>SIZE_MAX-requested)return EOVERFLOW;
	if(pool->max_size){
		if(current>=pool->max_size)return ENOSPC;
		limit=pool->max_size-current;
		if(requested>limit)return ENOSPC;
	}else limit=SIZE_MAX-current;
	switch(pool->policy){
	case QCOM_TZMEM_POLICY_STATIC:
		return ENOSPC;
	case QCOM_TZMEM_POLICY_MULTIPLIER:
		if(current&&pool->increment>SIZE_MAX/current){
			if(!pool->max_size)return EOVERFLOW;
			size=limit;
		}else size=current*pool->increment;
		break;
	case QCOM_TZMEM_POLICY_ON_DEMAND:
		size=requested;
		break;
	default:
		return EINVAL;
	}
	if(size<requested)size=requested;
	if(size>limit)size=limit;
	if((size_t)(size&(PAGE_SIZE-1U)))return EOVERFLOW;
	if(size<requested)return ENOSPC;
	return qcom_tzmem_pool_add_memory(pool,size);
}

static int qcom_tzmem_alloc_state(
	qcom_tzmem_pool*pool,size_t size,bool can_sleep,void**out
){
	qcom_tzmem_chunk*chunk;
	uintptr_t address;
	uintn_t flags;
	size_t rounded;
	int r;
	if(unlikely(!pool||!out))return EINVAL;
	*out=NULL;
	if((r=qcom_tzmem_round_size(size,&rounded))!=0)return r;
	for(;;){
		flags=spinlock_lock_irqsave(&pool->lock);
		if(pool->destroying){
			spinlock_unlock_irqrestore(&pool->lock,flags);
			return ENODEV;
		}
		chunk=pool->free_chunks;
		if(!chunk){
			spinlock_unlock_irqrestore(&pool->lock,flags);
			r=ENOSPC;
		}else{
			errno=0;
			address=gen_pool_alloc(pool->allocator,rounded);
			if(!address){
				r=errno?:ENOSPC;
				spinlock_unlock_irqrestore(&pool->lock,flags);
			}else{
				pool->free_chunks=chunk->next;
				chunk->next=pool->allocations;
				chunk->address=(void*)address,chunk->size=rounded;
				pool->allocations=chunk,pool->active_count++;
				spinlock_unlock_irqrestore(&pool->lock,flags);
				*out=(void*)address;
				return 0;
			}
		}
		if(!can_sleep)return r;
		if((r=mutex_lock_uninterruptible(&pool->growth_lock))!=0)return r;
		flags=spinlock_lock_irqsave(&pool->lock);
		if(pool->destroying){
			spinlock_unlock_irqrestore(&pool->lock,flags);
			mutex_unlock(&pool->growth_lock);
			return ENODEV;
		}
		chunk=pool->free_chunks;
		if(chunk){
			errno=0;
			address=gen_pool_alloc(pool->allocator,rounded);
		}else address=0,errno=ENOSPC;
		if(address){
			pool->free_chunks=chunk->next;
			chunk->next=pool->allocations;
			chunk->address=(void*)address,chunk->size=rounded;
			pool->allocations=chunk,pool->active_count++;
			spinlock_unlock_irqrestore(&pool->lock,flags);
			mutex_unlock(&pool->growth_lock);
			*out=(void*)address;
			return 0;
		}
		r=errno?:ENOSPC;
		spinlock_unlock_irqrestore(&pool->lock,flags);
		if(r==ENOSPC)r=qcom_tzmem_pool_grow(pool,rounded);
		mutex_unlock(&pool->growth_lock);
		if(r)return r;
	}
}

static int qcom_tzmem_free_state(qcom_tzmem_pool*pool,void*address){
	qcom_tzmem_chunk**at,*chunk;
	uintn_t flags;
	int r;
	if(unlikely(!pool||!address))return EINVAL;
	flags=spinlock_lock_irqsave(&pool->lock);
	for(at=&pool->allocations;*at&&(*at)->address!=address;at=&(*at)->next);
	if(!*at){
		spinlock_unlock_irqrestore(&pool->lock,flags);
		return ENOENT;
	}
	chunk=*at,*at=chunk->next,chunk->next=NULL;
	spinlock_unlock_irqrestore(&pool->lock,flags);
	memzero(address,chunk->size);
	r=gen_pool_free(pool->allocator,(uintptr_t)address,chunk->size);
	if(r){
		flags=spinlock_lock_irqsave(&pool->lock);
		chunk->next=pool->allocations,pool->allocations=chunk;
		spinlock_unlock_irqrestore(&pool->lock,flags);
		return r;
	}
	flags=spinlock_lock_irqsave(&pool->lock);
	if(unlikely(!pool->active_count))WARN_ON(true);
	else pool->active_count--;
	chunk->address=NULL,chunk->size=0;
	chunk->next=pool->free_chunks,pool->free_chunks=chunk;
	spinlock_unlock_irqrestore(&pool->lock,flags);
	return 0;
}

static int qcom_tzmem_to_phys_state(
	qcom_tzmem_pool*pool,const void*address,uint64_t*physical
){
	qcom_tzmem_chunk*chunk;
	uintptr_t pointer,base;
	uintn_t flags;
	uint64_t result;
	if(unlikely(!pool||!address||!physical))return EINVAL;
	pointer=(uintptr_t)address;
	flags=spinlock_lock_irqsave(&pool->lock);
	for(chunk=pool->allocations;chunk;chunk=chunk->next){
		base=(uintptr_t)chunk->address;
		if(pointer<base||pointer-base>=chunk->size)continue;
		result=gen_pool_virt_to_phys(pool->allocator,pointer);
		spinlock_unlock_irqrestore(&pool->lock,flags);
		if(result==UINT64_MAX)return errno?:ENOENT;
		*physical=result;
		return 0;
	}
	spinlock_unlock_irqrestore(&pool->lock,flags);
	return ENOENT;
}

static qcom_tzmem_pool*qcom_tzmem_internal_pool(qcom_scm_state*scm){
	qcom_tzmem_pool*pool;
	uintn_t flags=spinlock_lock_irqsave(&scm->tzmem_lock);
	pool=scm->tzmem_pool;
	spinlock_unlock_irqrestore(&scm->tzmem_lock,flags);
	return pool;
}

int qcom_tzmem_scm_alloc(
	qcom_scm_state*scm,size_t size,bool can_sleep,void**address
){
	qcom_tzmem_pool*pool;
	if(unlikely(!scm||!address))return EINVAL;
	if(!(pool=qcom_tzmem_internal_pool(scm)))return ENODEV;
	return qcom_tzmem_alloc_state(pool,size,can_sleep,address);
}

int qcom_tzmem_scm_free(qcom_scm_state*scm,void*address){
	qcom_tzmem_pool*pool;
	if(unlikely(!scm||!address))return EINVAL;
	if(!(pool=qcom_tzmem_internal_pool(scm)))return ENODEV;
	return qcom_tzmem_free_state(pool,address);
}

int qcom_tzmem_scm_to_phys(
	qcom_scm_state*scm,const void*address,uint64_t*physical
){
	qcom_tzmem_pool*pool;
	if(unlikely(!scm||!address||!physical))return EINVAL;
	if(!(pool=qcom_tzmem_internal_pool(scm)))return ENODEV;
	return qcom_tzmem_to_phys_state(pool,address,physical);
}

int qcom_tzmem_scm_can_release(qcom_scm_state*scm,unsigned active_allowed){
	qcom_tzmem_pool*pool;
	uintn_t flags;
	if(unlikely(!scm))return EINVAL;
	if(qcom_tzmem_state_external_count(scm))return EBUSY;
	if(!(pool=qcom_tzmem_internal_pool(scm)))return 0;
	flags=spinlock_lock_irqsave(&pool->lock);
	if(pool->active_count!=active_allowed){
		spinlock_unlock_irqrestore(&pool->lock,flags);
		return EBUSY;
	}
	spinlock_unlock_irqrestore(&pool->lock,flags);
	return 0;
}

unsigned qcom_tzmem_scm_bridges(qcom_scm_state*scm,size_t*allocations){
	qcom_tzmem_pool*pool;
	unsigned bridges=0;
	uintn_t flags;
	if(allocations)*allocations=0;
	if(unlikely(!scm)||!(pool=qcom_tzmem_internal_pool(scm)))return 0;
	flags=spinlock_lock_irqsave(&pool->lock);
	for(qcom_tzmem_area*area=pool->areas;area;area=area->next)if(area->shared)bridges++;
	if(allocations)*allocations=pool->active_count;
	spinlock_unlock_irqrestore(&pool->lock,flags);
	return bridges;
}

static qcom_scm_state*qcom_tzmem_pool_acquire(qcom_tzmem_pool*pool){
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	if(!scm)return NULL;
	if(pool->scm!=scm){
		qcom_scm_state_release(scm);
		return NULL;
	}
	return scm;
}

int qcom_tzmem_pool_create(
	const qcom_tzmem_pool_config*config,qcom_tzmem_pool**out
){
	qcom_scm_state*scm;
	int r;
	if(unlikely(!out||!config))return EINVAL;
	*out=NULL;
	scm=qcom_scm_state_acquire(true);
	if(!scm)return EPROBE_DEFER;
	r=qcom_tzmem_pool_create_state(scm,config,NULL,NULL,false,true,out);
	qcom_scm_state_release(scm);
	return r;
}

int qcom_tzmem_pool_destroy(qcom_tzmem_pool*pool){
	qcom_scm_state*scm;
	int r;
	if(unlikely(!pool))return EINVAL;
	if(pool->internal)return EPERM;
	if(!(scm=qcom_tzmem_pool_acquire(pool)))return EPROBE_DEFER;
	r=qcom_tzmem_pool_destroy_state(pool);
	qcom_scm_state_release(scm);
	return r;
}

void*qcom_tzmem_alloc(qcom_tzmem_pool*pool,size_t size,bool can_sleep){
	qcom_scm_state*scm;
	void*address=NULL;
	int r;
	if(unlikely(!pool)){
		SETERR(EINVAL);
		return NULL;
	}
	if(!(scm=qcom_tzmem_pool_acquire(pool))){
		SETERR(EPROBE_DEFER);
		return NULL;
	}
	r=qcom_tzmem_alloc_state(pool,size,can_sleep,&address);
	qcom_scm_state_release(scm);
	if(r)SETERR(r);
	return address;
}

int qcom_tzmem_free(qcom_tzmem_pool*pool,void*address){
	qcom_scm_state*scm;
	int r;
	if(unlikely(!pool))return EINVAL;
	if(!(scm=qcom_tzmem_pool_acquire(pool)))return EPROBE_DEFER;
	r=qcom_tzmem_free_state(pool,address);
	qcom_scm_state_release(scm);
	return r;
}

int qcom_tzmem_to_phys(
	qcom_tzmem_pool*pool,const void*address,uint64_t*physical
){
	qcom_scm_state*scm;
	int r;
	if(unlikely(!pool))return EINVAL;
	if(!(scm=qcom_tzmem_pool_acquire(pool)))return EPROBE_DEFER;
	r=qcom_tzmem_to_phys_state(pool,address,physical);
	qcom_scm_state_release(scm);
	return r;
}

int qcom_scm_setup_tzmem_pool(qcom_scm_state*scm){
	static const qcom_tzmem_pool_config config={
		.initial_size=0,
		.policy=QCOM_TZMEM_POLICY_ON_DEMAND,
		.max_size=16U*1024U*1024U,
	};
	qcom_tzmem_pool*pool;
	return qcom_tzmem_pool_create_state(
		scm,&config,NULL,NULL,true,true,&pool
	);
}

int qcom_scm_release_tzmem_pool(qcom_scm_state*scm){
	qcom_tzmem_pool*pool;
	uintn_t flags;
	if(unlikely(!scm))return EINVAL;
	if(qcom_tzmem_state_external_count(scm))return EBUSY;
	flags=spinlock_lock_irqsave(&scm->tzmem_lock);
	pool=scm->tzmem_pool;
	spinlock_unlock_irqrestore(&scm->tzmem_lock,flags);
	if(!pool)return 0;
	return qcom_tzmem_pool_destroy_state(pool);
}

int qcom_tzmem_test_pool_create(
	device*dev,const qcom_tzmem_pool_config*config,const qcom_tzmem_ops*ops,
	void*context,qcom_tzmem_pool**out
){
	qcom_scm_state*scm;
	int r;
	if(unlikely(!dev||!config||!out||!ops||!ops->alloc||!ops->free||!ops->bridge_create||
		!ops->bridge_delete))return EINVAL;
	*out=NULL;
	scm=zalloc(sizeof(*scm));
	if(!scm)return errno?:ENOMEM;
	scm->dev=dev;
	r=qcom_tzmem_pool_create_state(scm,config,ops,context,false,false,out);
	if(r&&!*out)free(scm);
	return r;
}

int qcom_tzmem_test_pool_destroy(qcom_tzmem_pool*pool){
	qcom_scm_state*scm;
	int r;
	if(unlikely(!pool))return EINVAL;
	scm=pool->scm;
	r=qcom_tzmem_pool_destroy_state(pool);
	if(!r)free(scm);
	return r;
}

qcom_scm_state*qcom_tzmem_test_pool_state(qcom_tzmem_pool*pool){
	return pool?pool->scm:NULL;
}

void*qcom_tzmem_test_alloc(qcom_tzmem_pool*pool,size_t size,bool can_sleep){
	void*address=NULL;
	int r=qcom_tzmem_alloc_state(pool,size,can_sleep,&address);
	if(r)SETERR(r);
	return address;
}

int qcom_tzmem_test_free(qcom_tzmem_pool*pool,void*address){
	return qcom_tzmem_free_state(pool,address);
}

int qcom_tzmem_test_to_phys(
	qcom_tzmem_pool*pool,const void*address,uint64_t*physical
){
	return qcom_tzmem_to_phys_state(pool,address,physical);
}

int qcom_tzmem_test_round_size(size_t size,size_t*out){
	return qcom_tzmem_round_size(size,out);
}
