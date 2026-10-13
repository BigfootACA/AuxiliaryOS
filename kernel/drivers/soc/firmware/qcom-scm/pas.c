/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#define TAG "qcom-scm"
#include"scm-state.h"
#include<errno.h>
#include<limits.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<smccc.h>

int qcom_scm_pas_context_init(qcom_scm_pas_context*context,device*dev,uint32_t pas_id,uint64_t mem_phys,size_t mem_size){
	if(unlikely(!context||!dev||!mem_size||mem_phys>UINT64_MAX-(mem_size-1U)))return EINVAL;
	memzero(context,sizeof(*context));
	context->dev=dev;
	context->pas_id=pas_id;
	context->mem_phys=mem_phys;
	context->mem_size=mem_size;
	return 0;
}

void qcom_scm_pas_metadata_release(qcom_scm_pas_context*context){
	device*dev;
	void*metadata;
	uint64_t dma;
	size_t size;
	if(!context||!context->metadata)return;
	if(context->metadata_bridged){
		int r=qcom_scm_shm_bridge_delete(context->metadata_bridge);
		if(r){
			if(context->dev)dev_error(context->dev,"failed to delete PAS metadata SHM bridge: %s",strerror(r));
			return;
		}
		context->metadata_bridged=false;
		context->metadata_bridge=0;
	}
	dev=context->metadata_dev;
	metadata=context->metadata;
	dma=context->metadata_dma;
	size=context->metadata_size;
	context->metadata_dev=NULL;
	context->metadata=NULL;
	context->metadata_dma=UINT64_MAX;
	context->metadata_size=0;
	if(dev)dma_free_coherent(dev,size,metadata,dma);
}

void qcom_scm_pas_context_cleanup(qcom_scm_pas_context*context){
	if(!context)return;
	qcom_scm_pas_metadata_release(context);
	if(context->metadata)return;
	memzero(context,sizeof(*context));
}

int qcom_scm_pas_init_image(uint32_t pas_id,const void*metadata,size_t size,qcom_scm_pas_context*context){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_PIL,
		.cmd=QCOM_SCM_PIL_PAS_INIT_IMAGE,
		.arginfo=QCOM_SCM_ARGS(2,QCOM_SCM_VAL,QCOM_SCM_RW),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	qcom_scm_res result={0};
	qcom_scm_state*scm;
	void*copy;
	dma_addr_t dma=UINT64_MAX;
	size_t allocation;
	uint64_t bridge=0;
	bool bridged=false;
	int r;
	if(unlikely(!metadata||!size))return EINVAL;
	if(context&&unlikely(context->pas_id!=pas_id||context->metadata))return context->metadata?EBUSY:EINVAL;
	if(unlikely(!(scm=qcom_scm_state_acquire(true))))return EPROBE_DEFER;
	if(context&&context->use_shm_bridge&&scm->shm_bridge_enabled){
		if(unlikely(size>SIZE_MAX-(PAGE_SIZE-1U))){
			r=EOVERFLOW;
			goto out;
		}
		allocation=round_up(size,PAGE_SIZE);
	}else allocation=size;
	copy=dma_alloc_coherent(scm->dev,allocation,&dma);
	if(unlikely(!copy)){
		r=errno?:ENOMEM;
		goto out;
	}
	memcpy(copy,metadata,size);
	dma_sync_single_for_device(scm->dev,dma,allocation,DMA_TO_DEVICE);
	if(context&&context->use_shm_bridge&&scm->shm_bridge_enabled){
		uint64_t pfn_and_ns_perm=dma|QCOM_SCM_PERM_RW;
		uint64_t ipfn_and_s_perm=dma|QCOM_SCM_PERM_RW;
		uint64_t size_and_flags=allocation|BIT(QCOM_SCM_SHM_NUM_VM_SHIFT);
		uint64_t ns_vmids=scm->shm_bridge_vmid;
		if(unlikely(dma&(PAGE_SIZE-1U))){
			r=EPROTO;
			goto free_copy;
		}
		if(scm->shm_bridge_vmid==QCOM_SCM_VMID_SELF_OWNER){
			size_and_flags=allocation|QCOM_SCM_SHM_SELF_OWNER|(QCOM_SCM_PERM_RW<<QCOM_SCM_SHM_SELF_OWNER_PERM_SHIFT);
			ns_vmids=0;
		}
		r=qcom_scm_shm_bridge_create_state(scm,pfn_and_ns_perm,ipfn_and_s_perm,size_and_flags,ns_vmids,&bridge);
		if(r)goto free_copy;
		bridged=true;
	}
	desc.args[0]=pas_id;
	desc.args[1]=dma;
	r=qcom_scm_call_state(scm,&desc,&result,false,true);
	if(!r)r=qcom_scm_result_status(result.result[0]);
	if(!r&&context){
		context->metadata_dev=scm->dev;
		context->metadata=copy;
		context->metadata_dma=dma;
		context->metadata_size=allocation;
		context->metadata_bridge=bridge;
		context->metadata_bridged=bridged;
		copy=NULL;
	}
	if(copy&&bridged){
		int cleanup=qcom_scm_shm_bridge_delete_state(scm,bridge);
		if(cleanup&&!r)r=cleanup;
		if(cleanup){
			dev_error(context?context->dev:scm->dev,"failed to delete PAS metadata SHM bridge: %s",strerror(cleanup));
			copy=NULL;
		}
	}
free_copy:
	if(copy)dma_free_coherent(scm->dev,allocation,copy,dma);
out:
	qcom_scm_state_release(scm);
	return r;
}

int qcom_scm_pas_mem_setup(uint32_t pas_id,uint64_t address,uint64_t size){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_PIL,
		.cmd=QCOM_SCM_PIL_PAS_MEM_SETUP,
		.arginfo=QCOM_SCM_ARGS(3),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	qcom_scm_res result={0};
	int r;
	desc.args[0]=pas_id;
	desc.args[1]=address;
	desc.args[2]=size;
	r=qcom_scm_call(&desc,&result);
	if(r)return r;
	return qcom_scm_result_status(result.result[0]);
}

int qcom_scm_pas_auth_and_reset_state(qcom_scm_state*scm,uint32_t pas_id){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_PIL,
		.cmd=QCOM_SCM_PIL_PAS_AUTH_AND_RESET,
		.arginfo=QCOM_SCM_ARGS(1),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	qcom_scm_res result={0};
	int r;
	desc.args[0]=pas_id;
	r=qcom_scm_call_state(scm,&desc,&result,false,true);
	if(r)return r;
	return qcom_scm_result_status(result.result[0]);
}

int qcom_scm_pas_auth_and_reset(uint32_t pas_id){
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	int r;
	if(!scm)return EPROBE_DEFER;
	r=qcom_scm_pas_auth_and_reset_state(scm,pas_id);
	qcom_scm_state_release(scm);
	return r;
}

int qcom_scm_pas_shutdown(uint32_t pas_id){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_PIL,
		.cmd=QCOM_SCM_PIL_PAS_SHUTDOWN,
		.arginfo=QCOM_SCM_ARGS(1),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	qcom_scm_res result={0};
	int r;
	desc.args[0]=pas_id;
	r=qcom_scm_call(&desc,&result);
	if(r)return r;
	return qcom_scm_result_status(result.result[0]);
}

bool qcom_scm_pas_supported(uint32_t pas_id){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_PIL,
		.cmd=QCOM_SCM_PIL_PAS_IS_SUPPORTED,
		.arginfo=QCOM_SCM_ARGS(1),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	qcom_scm_res result={0};
	desc.args[0]=pas_id;
	return qcom_scm_call(&desc,&result)==0&&result.result[0]!=0;
}

int qcom_scm_pas_prepare_and_auth_reset(qcom_scm_pas_context*context){
	qcom_scm_state*scm;
	uint64_t pfn_and_ns_perm,ipfn_and_s_perm,size_and_flags,ns_vmids;
	uint64_t handle=0;
	int cleanup,r;
	if(unlikely(!context||!context->dev||!context->mem_size||context->mem_phys>UINT64_MAX-(context->mem_size-1U)))return EINVAL;
	if(unlikely(!(scm=qcom_scm_state_acquire(true))))return EPROBE_DEFER;
	if(!context->use_shm_bridge||!scm->shm_bridge_enabled){
		r=qcom_scm_pas_auth_and_reset_state(scm,context->pas_id);
		goto out;
	}
	if(unlikely((context->mem_phys&(PAGE_SIZE-1U))||(context->mem_size&(PAGE_SIZE-1U)))){
		r=EINVAL;
		goto out;
	}
	pfn_and_ns_perm=context->mem_phys|QCOM_SCM_PERM_RW;
	ipfn_and_s_perm=context->mem_phys|QCOM_SCM_PERM_RW;
	size_and_flags=context->mem_size|BIT(QCOM_SCM_SHM_NUM_VM_SHIFT);
	ns_vmids=scm->shm_bridge_vmid;
	if(scm->shm_bridge_vmid==QCOM_SCM_VMID_SELF_OWNER){
		size_and_flags=context->mem_size|QCOM_SCM_SHM_SELF_OWNER|(QCOM_SCM_PERM_RW<<QCOM_SCM_SHM_SELF_OWNER_PERM_SHIFT);
		ns_vmids=0;
	}
	if((r=qcom_scm_shm_bridge_create_state(scm,pfn_and_ns_perm,ipfn_and_s_perm,size_and_flags,ns_vmids,&handle))!=0)goto out;
	r=qcom_scm_pas_auth_and_reset_state(scm,context->pas_id);
	cleanup=qcom_scm_shm_bridge_delete_state(scm,handle);
	if(cleanup){
		dev_error(context->dev,"failed to delete PAS firmware SHM bridge: %s",strerror(cleanup));
		if(!r)r=cleanup;
	}
out:
	qcom_scm_state_release(scm);
	return r;
}
