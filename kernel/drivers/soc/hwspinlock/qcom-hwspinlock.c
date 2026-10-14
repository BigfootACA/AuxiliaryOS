/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm SFPB/TCSR hardware mutexes, based on Linux qcom_hwspinlock.c.
 */

#define TAG "qcom-hwspinlock"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/regmap.h>
#include<kernel/soc/hwspinlock.h>

#define QCOM_MUTEX_APPS_PROC_ID 1U
#define QCOM_MUTEX_NUM_LOCKS    32U

typedef struct qcom_mutex_variant{
	uint32_t offset;
	uint32_t stride;
	uint32_t maximum;
	bool distributed;
}qcom_mutex_variant;

typedef struct qcom_mutex qcom_mutex;

typedef struct qcom_mutex_lock{
	qcom_mutex*mutex;
	uint32_t register_offset;
}qcom_mutex_lock;

struct qcom_mutex{
	device*dev;
	const qcom_mutex_variant*variant;
	uint8_t*base;
	size_t size;
	regmap*map;
	hwspinlock_device*bank;
	unsigned num_locks;
	qcom_mutex_lock locks[QCOM_MUTEX_NUM_LOCKS];
};

static int qcom_mutex_read(qcom_mutex_lock*lock,uint32_t*value){
	if(unlikely(!lock||!lock->mutex||!value))return EINVAL;
	if(lock->mutex->map)
		return regmap_read(lock->mutex->map,lock->register_offset,value);
	if(unlikely(!lock->mutex->base||lock->register_offset>lock->mutex->size||sizeof(uint32_t)>lock->mutex->size-lock->register_offset))return ERANGE;
	*value=mmio_read32(lock->mutex->base+lock->register_offset);
	return 0;
}

static int qcom_mutex_write(qcom_mutex_lock*lock,uint32_t value){
	if(unlikely(!lock||!lock->mutex))return EINVAL;
	if(lock->mutex->map)
		return regmap_write(lock->mutex->map,lock->register_offset,value);
	if(unlikely(!lock->mutex->base||lock->register_offset>lock->mutex->size||sizeof(uint32_t)>lock->mutex->size-lock->register_offset))return ERANGE;
	mmio_write32(lock->mutex->base+lock->register_offset,value);
	return 0;
}

static int qcom_mutex_trylock(hwspinlock*hwlock){
	qcom_mutex_lock*lock=hwlock?hwlock->priv:NULL;
	uint32_t owner;
	if(qcom_mutex_write(lock,QCOM_MUTEX_APPS_PROC_ID)!=0)return 0;
	if(qcom_mutex_read(lock,&owner)!=0)return 0;
	return owner==QCOM_MUTEX_APPS_PROC_ID;
}

static void qcom_mutex_unlock(hwspinlock*hwlock){
	qcom_mutex_lock*lock=hwlock?hwlock->priv:NULL;
	uint32_t owner;
	if(qcom_mutex_read(lock,&owner)!=0){
		if(lock&&lock->mutex)dev_err(lock->mutex->dev,"failed to read hardware mutex owner");
		return;
	}
	if(owner!=QCOM_MUTEX_APPS_PROC_ID)
		dev_warn(lock->mutex->dev,"unlocking mutex owned by processor %u",owner);
	if(qcom_mutex_write(lock,0)!=0)
		dev_err(lock->mutex->dev,"failed to release hardware mutex");
}

static int qcom_mutex_bust(hwspinlock*hwlock,unsigned id){
	qcom_mutex_lock*lock=hwlock?hwlock->priv:NULL;
	uint32_t owner;
	int r=qcom_mutex_read(lock,&owner);
	if(r)return r;
	if(owner==id)
		return qcom_mutex_write(lock,0);
	return 0;
}

static const hwspinlock_ops qcom_mutex_ops={
	.trylock=qcom_mutex_trylock,
	.unlock=qcom_mutex_unlock,
	.bust=qcom_mutex_bust,
};

static int qcom_mutex_syscon(
	qcom_mutex*mutex,uint32_t*offset,uint32_t*stride
){
	of_phandle_args args;
	int r=of_parse_phandle_with_fixed_args(&mutex->dev->of,"syscon",2,0,&args);
	if(r)return r;
	mutex->map=syscon_node_to_regmap(&args.node);
	if(!mutex->map)return errno?:EPROBE_DEFER;
	*offset=args.args[0],*stride=args.args[1];
	return *stride?0:EINVAL;
}

static int qcom_mutex_probe(device*dev){
	qcom_mutex*mutex;
	const qcom_mutex_variant*variant;
	uint32_t offset,stride,last,num_locks=QCOM_MUTEX_NUM_LOCKS;
	uint32_t requested_locks;
	int r;
	if(unlikely(!dev||!(mutex=dev->data)||!dev->of.match))return EINVAL;
	variant=dev->of.match->data;
	if(unlikely(!variant))return EINVAL;
	mutex->dev=dev,mutex->variant=variant;
	r = of_read_u32(&dev->of, "qcom,num-locks", &requested_locks);
	if (!r)
		num_locks = requested_locks;
	else if (r != -FDT_ERR_NOTFOUND)
		return EINVAL;
	if(!num_locks||num_locks>QCOM_MUTEX_NUM_LOCKS)return ERANGE;
	r=qcom_mutex_syscon(mutex,&offset,&stride);
	if(r==ENOENT||r==-FDT_ERR_NOTFOUND){
		offset=variant->offset,stride=variant->stride;
		if(unlikely(!dev->res||!dev->res->length||dev->res->length>SIZE_MAX))return ENODEV;
		mutex->base=(uint8_t*)(uintptr_t)dev->res->base;
		mutex->size=(size_t)dev->res->length;
	}else if(r)return r;
	if(variant->distributed){
		if(mutex->map||mutex->size%num_locks)return EINVAL;
		stride=(uint32_t)(mutex->size/num_locks);
	}
	if(!stride||offset>UINT32_MAX-(num_locks-1U)*stride)
		return ERANGE;
	last=offset+(num_locks-1U)*stride;
	if(!mutex->map&&(last>variant->maximum||last>mutex->size||
	sizeof(uint32_t)>mutex->size-last))return ERANGE;
	mutex->bank=zalloc(sizeof(*mutex->bank)+num_locks*sizeof(mutex->bank->lock[0]));
	if(!mutex->bank)return ENOMEM;
	mutex->num_locks=num_locks;
	for(unsigned i=0;i<mutex->num_locks;i++){
		mutex->locks[i]=(qcom_mutex_lock){
			.mutex=mutex,
			.register_offset=offset+i*stride,
		};
		mutex->bank->lock[i].priv=&mutex->locks[i];
	}
	if((r=hwspin_lock_register(mutex->bank,dev,&qcom_mutex_ops,0,mutex->num_locks))!=0){
		free(mutex->bank),mutex->bank=NULL;
		return r;
	}
	dev_info(dev,"registered %u Qualcomm hardware mutexes (stride %#x)",mutex->num_locks,stride);
	return 0;
}

static int qcom_mutex_remove(device*dev){
	qcom_mutex*mutex=dev?dev->data:NULL;
	int r;
	if(!mutex)return EINVAL;
	if(!mutex->bank)return 0;
	r=hwspin_lock_unregister(mutex->bank);
	if(r)return r;
	free(mutex->bank),mutex->bank=NULL;
	return 0;
}

static const qcom_mutex_variant sfpb_variant={
	.offset=0x4,
	.stride=0x4,
	.maximum=0x100,
};
static const qcom_mutex_variant tcsr_variant={
	.offset=0,
	.stride=0x1000,
	.maximum=0x20000,
};
static const qcom_mutex_variant old_tcsr_variant={
	.offset=0,
	.stride=0x80,
	.maximum=0x1000,
};
static const qcom_mutex_variant legacy_sfpb_variant={
	.maximum=UINT32_MAX,
	.distributed=true,
};

static of_match qcom_mutex_matches[]={
	{"qcom,sfpb-mutex",&sfpb_variant},
	{"qcom,tcsr-mutex",&tcsr_variant},
	{"qcom,apq8084-tcsr-mutex",&old_tcsr_variant},
	{"qcom,ipq6018-tcsr-mutex",&old_tcsr_variant},
	{"qcom,msm8226-tcsr-mutex",&old_tcsr_variant},
	{"qcom,msm8974-tcsr-mutex",&old_tcsr_variant},
	{"qcom,msm8994-tcsr-mutex",&old_tcsr_variant},
	{"qcom,ipc-spinlock-sfpb",&legacy_sfpb_variant},
	{NULL,NULL},
};

static driver qcom_mutex_driver={
	.id="qcom-hwspinlock",
	.name="Qualcomm hardware mutex",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_mutex),
	.probe=qcom_mutex_probe,
	.remove=qcom_mutex_remove,
	.of=qcom_mutex_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(qcom_mutex_driver);
