/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#define TAG "qcom-scm"
#include"scm-state.h"
#include"tzmem.h"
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
	context->metadata_dma=UINT64_MAX;
	context->pas_id=pas_id;
	context->mem_phys=mem_phys;
	context->mem_size=mem_size;
	return 0;
}

static void qcom_scm_pas_dma_free(
	qcom_scm_state*scm,size_t size,void*buffer,dma_addr_t dma,
	const qcom_scm_test_transport*transport
){
	if(transport){
		if(transport->dma_free)
			transport->dma_free(transport->context,scm->dev,size,buffer,dma);
		else dma_free_coherent(scm->dev,size,buffer,dma);
	}else dma_free_coherent(scm->dev,size,buffer,dma);
}

int qcom_scm_pas_metadata_release_state_with_transport(
	qcom_scm_pas_context*context,qcom_scm_state*scm,
	const qcom_scm_test_transport*transport
){
	device*dev;
	void*metadata;
	uint64_t dma;
	size_t size;
	int r;
	if(!context)return EINVAL;
	if(!context->metadata)return 0;
	if(transport&&!scm)return EINVAL;
	if(context->metadata_bridged){
		if(scm)r=qcom_scm_shm_bridge_delete_state_with_transport(
			scm,context->metadata_bridge,transport
		);
		else r=qcom_scm_shm_bridge_delete(context->metadata_bridge);
		if(r){
			if(context->dev)
				dev_error(
					context->dev,"failed to delete PAS metadata SHM bridge: %s",
					strerror(r)
				);
			return r;
		}
		context->metadata_bridged=false;
		context->metadata_bridge=0;
	}
	dev=context->metadata_dev;
	metadata=context->metadata;
	dma=context->metadata_dma;
	size=context->metadata_size;
	if(context->metadata_tzmem){
		if(scm)r=qcom_tzmem_scm_free(scm,metadata);
		else r=qcom_tzmem_free(context->metadata_pool,metadata);
		if(r){
			if(context->dev)
				dev_error(
					context->dev,"failed to release PAS TZ metadata: %s",
					strerror(r)
				);
			return r;
		}
	}else if(dev){
		if(transport)qcom_scm_pas_dma_free(scm,size,metadata,dma,transport);
		else dma_free_coherent(dev,size,metadata,dma);
	}
	context->metadata_dev=NULL;
	context->metadata_pool=NULL;
	context->metadata=NULL;
	context->metadata_dma=UINT64_MAX;
	context->metadata_size=0;
	context->metadata_tzmem=false;
	return 0;
}

void qcom_scm_pas_metadata_release(qcom_scm_pas_context*context){
	(void)qcom_scm_pas_metadata_release_state_with_transport(context,NULL,NULL);
}

void qcom_scm_pas_context_cleanup(qcom_scm_pas_context*context){
	int r;
	if(!context)return;
	qcom_scm_pas_metadata_release(context);
	if(context->metadata)return;
	if(context->firmware_bridged){
		r=qcom_scm_shm_bridge_delete(context->firmware_bridge);
		if(r){
			if(context->dev)
				dev_error(
					context->dev,"failed to delete PAS firmware SHM bridge: %s",
					strerror(r)
				);
			return;
		}
		context->firmware_bridged=false;
		context->firmware_bridge=0;
		context->firmware_bridge_result=0;
	}
	memzero(context,sizeof(*context));
}

static void qcom_scm_pas_metadata_keep(
	qcom_scm_pas_context*context,qcom_scm_state*scm,void*metadata,
	dma_addr_t dma,size_t size,uint64_t bridge,bool bridged,bool tzmem
){
	context->metadata_dev=tzmem?NULL:scm->dev;
	context->metadata_pool=tzmem?scm->tzmem_pool:NULL;
	context->metadata=metadata;
	context->metadata_dma=dma;
	context->metadata_size=size;
	context->metadata_bridge=bridge;
	context->metadata_bridged=bridged;
	context->metadata_tzmem=tzmem;
}

int qcom_scm_pas_init_image_state_with_transport(
	qcom_scm_state*scm,uint32_t pas_id,const void*metadata,size_t size,
	qcom_scm_pas_context*context,const qcom_scm_test_transport*transport
){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_PIL,
		.cmd=QCOM_SCM_PIL_PAS_INIT_IMAGE,
		.arginfo=QCOM_SCM_ARGS(2,QCOM_SCM_VAL,QCOM_SCM_RW),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	qcom_scm_res result={0};
	void*copy=NULL;
	dma_addr_t dma=UINT64_MAX;
	size_t allocation;
	uint64_t bridge=0;
	bool bridged=false,tzmem=false,acquired=false;
	int r;
	if(unlikely(!metadata||!size))return EINVAL;
	if(context&&unlikely(
		context->pas_id!=pas_id||context->metadata||context->firmware_bridged
	))return context->metadata||context->firmware_bridged?EBUSY:EINVAL;
	if(!scm){
		if(unlikely(!(scm=qcom_scm_state_acquire(true))))return EPROBE_DEFER;
		acquired=true;
	}
	tzmem=context&&context->use_tzmem;
	if(context&&context->use_shm_bridge&&scm->shm_bridge_enabled&&!tzmem){
		if(unlikely(size>SIZE_MAX-(PAGE_SIZE-1U))){
			r=EOVERFLOW;
			goto out;
		}
		allocation=round_up(size,PAGE_SIZE);
	}else allocation=size;
	if(tzmem){
		r=qcom_tzmem_scm_alloc(scm,size,true,&copy);
		if(r)goto out;
		r=qcom_tzmem_scm_to_phys(scm,copy,&dma);
		if(r)goto free_copy;
	}else{
		if(transport){
			if(!transport->dma_alloc||!transport->dma_free){
				r=EINVAL;
				goto out;
			}
			r=transport->dma_alloc(transport->context,scm->dev,allocation,&copy,&dma);
			if(r)goto out;
		}else copy=dma_alloc_coherent(scm->dev,allocation,&dma);
		if(unlikely(!copy)){
			r=errno?:ENOMEM;
			goto out;
		}
	}
	memcpy(copy,metadata,size);
	if(transport&&transport->dma_sync)
		transport->dma_sync(
			transport->context,scm->dev,dma,tzmem?size:allocation,
			DMA_TO_DEVICE,false
		);
	else dma_sync_single_for_device(scm->dev,dma,tzmem?size:allocation,DMA_TO_DEVICE);
	if(context&&context->use_shm_bridge&&scm->shm_bridge_enabled&&!tzmem){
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
		r=qcom_scm_shm_bridge_create_state_with_transport(
			scm,pfn_and_ns_perm,ipfn_and_s_perm,size_and_flags,ns_vmids,
			&bridge,transport
		);
		if(r)goto free_copy;
		bridged=true;
	}
	desc.args[0]=pas_id;
	desc.args[1]=dma;
	r=qcom_scm_call_state_with_transport(scm,&desc,&result,false,true,transport);
	if(!r)r=qcom_scm_result_status(result.result[0]);
	if(!r&&context){
		qcom_scm_pas_metadata_keep(context,scm,copy,dma,allocation,bridge,bridged,tzmem);
		copy=NULL;
	}
	if(copy&&bridged){
		int cleanup=qcom_scm_shm_bridge_delete_state_with_transport(scm,bridge,transport);
		if(cleanup&&!r)r=cleanup;
		if(cleanup){
			dev_error(
				context?context->dev:scm->dev,
				"failed to delete PAS metadata SHM bridge: %s",
				strerror(cleanup)
			);
			if(context){
				qcom_scm_pas_metadata_keep(
					context,scm,copy,dma,allocation,bridge,true,tzmem
				);
				copy=NULL;
			}
		}
	}
free_copy:
	if(copy){
		if(tzmem){
			int cleanup=qcom_tzmem_scm_free(scm,copy);
			if(cleanup){
				dev_error(
					scm->dev,"failed to release PAS TZ metadata: %s",
					strerror(cleanup)
				);
				if(context){
					qcom_scm_pas_metadata_keep(
						context,scm,copy,dma,size,0,false,true
					);
					copy=NULL;
				}
				if(!r)r=cleanup;
			}
		}else qcom_scm_pas_dma_free(scm,allocation,copy,dma,transport);
	}
out:
	if(acquired)qcom_scm_state_release(scm);
	return r;
}

int qcom_scm_pas_init_image(
	uint32_t pas_id,const void*metadata,size_t size,
	qcom_scm_pas_context*context
){
	return qcom_scm_pas_init_image_state_with_transport(
		NULL,pas_id,metadata,size,context,NULL
	);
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

static int qcom_scm_pas_auth_and_reset_state_with_transport(
	qcom_scm_state*scm,uint32_t pas_id,const qcom_scm_test_transport*transport
){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_PIL,
		.cmd=QCOM_SCM_PIL_PAS_AUTH_AND_RESET,
		.arginfo=QCOM_SCM_ARGS(1),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	qcom_scm_res result={0};
	int r;
	desc.args[0]=pas_id;
	r=qcom_scm_call_state_with_transport(scm,&desc,&result,false,true,transport);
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
	return qcom_scm_pas_prepare_and_auth_reset_state_with_transport(NULL,context,NULL);
}

int qcom_scm_pas_prepare_and_auth_reset_state_with_transport(
	qcom_scm_state*scm,qcom_scm_pas_context*context,
	const qcom_scm_test_transport*transport
){
	uint64_t pfn_and_ns_perm,ipfn_and_s_perm,size_and_flags,ns_vmids;
	uint64_t handle=0;
	bool acquired=false;
	int cleanup,r;
	if(unlikely(!context||!context->dev||!context->mem_size||context->mem_phys>UINT64_MAX-(context->mem_size-1U)))return EINVAL;
	if(!scm){
		if(unlikely(!(scm=qcom_scm_state_acquire(true))))return EPROBE_DEFER;
		acquired=true;
	}
	if(context->firmware_bridged){
		r=context->firmware_bridge_result;
		cleanup=qcom_scm_shm_bridge_delete_state_with_transport(
			scm,context->firmware_bridge,transport
		);
		if(cleanup){
			if(!r)r=cleanup;
			goto out;
		}
		context->firmware_bridged=false;
		context->firmware_bridge=0;
		context->firmware_bridge_result=0;
		goto out;
	}
	if(!context->use_shm_bridge||!scm->shm_bridge_enabled){
		r=qcom_scm_pas_auth_and_reset_state_with_transport(scm,context->pas_id,transport);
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
	if((r=qcom_scm_shm_bridge_create_state_with_transport(
		scm,pfn_and_ns_perm,ipfn_and_s_perm,size_and_flags,ns_vmids,
		&handle,transport
	))!=0)goto out;
	r=qcom_scm_pas_auth_and_reset_state_with_transport(scm,context->pas_id,transport);
	cleanup=qcom_scm_shm_bridge_delete_state_with_transport(scm,handle,transport);
	if(cleanup){
		context->firmware_bridge=handle;
		context->firmware_bridge_result=r;
		context->firmware_bridged=true;
		dev_error(context->dev,"failed to delete PAS firmware SHM bridge: %s",strerror(cleanup));
		if(!r)r=cleanup;
	}
out:
	if(acquired)qcom_scm_state_release(scm);
	return r;
}
