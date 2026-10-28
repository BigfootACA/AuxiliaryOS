/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#define TAG "qcom-scm"
#include"scm-state.h"
#include"tzmem.h"
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<smccc.h>

#define QCOM_SCM_SHMBRIDGE_NOT_SUPPORTED 4U

int qcom_scm_shm_bridge_enable_result(bool available,int call_error,uint64_t result){
	if(!available)return ENOTSUP;
	if(call_error)return call_error;
	if(result==QCOM_SCM_SHMBRIDGE_NOT_SUPPORTED)return ENOTSUP;
	return qcom_scm_result_status(result);
}

static int qcom_scm_shm_bridge_enable_state(qcom_scm_state*scm){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_MP,
		.cmd=QCOM_SCM_MP_SHM_BRIDGE_ENABLE,
		.arginfo=QCOM_SCM_ARGS(0),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	qcom_scm_res result={0};
	int r;
	bool available=qcom_scm_is_call_available_state(
		scm,QCOM_SCM_SVC_MP,QCOM_SCM_MP_SHM_BRIDGE_ENABLE
	);
	if(!available)return qcom_scm_shm_bridge_enable_result(false,0,0);
	r=qcom_scm_call_state(scm,&desc,&result,false,true);
	return qcom_scm_shm_bridge_enable_result(true,r,result.result[0]);
}

int qcom_scm_shm_bridge_enable(void){
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	int r;
	if(!scm)return EPROBE_DEFER;
	r=qcom_scm_shm_bridge_enable_state(scm);
	qcom_scm_state_release(scm);
	return r;
}

int qcom_scm_shm_bridge_create_state_with_transport(
	qcom_scm_state*scm,uint64_t pfn_and_ns_perm,uint64_t ipfn_and_s_perm,
	uint64_t size_and_flags,uint64_t ns_vmids,uint64_t*handle,
	const qcom_scm_test_transport*transport
){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_MP,
		.cmd=QCOM_SCM_MP_SHM_BRIDGE_CREATE,
		.arginfo=QCOM_SCM_ARGS(4,QCOM_SCM_VAL,QCOM_SCM_VAL,QCOM_SCM_VAL,QCOM_SCM_VAL),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	qcom_scm_res result={0};
	int r;
	desc.args[0]=pfn_and_ns_perm;
	desc.args[1]=ipfn_and_s_perm;
	desc.args[2]=size_and_flags;
	desc.args[3]=ns_vmids;
	if((r=qcom_scm_call_state_with_transport(
		scm,&desc,&result,false,true,transport
	))!=0)return r;
	if((r=qcom_scm_result_status(result.result[0]))!=0)return r;
	if(handle)*handle=result.result[1];
	return 0;
}

int qcom_scm_shm_bridge_create_state(
	qcom_scm_state*scm,uint64_t pfn_and_ns_perm,uint64_t ipfn_and_s_perm,
	uint64_t size_and_flags,uint64_t ns_vmids,uint64_t*handle
){
	return qcom_scm_shm_bridge_create_state_with_transport(
		scm,pfn_and_ns_perm,ipfn_and_s_perm,size_and_flags,ns_vmids,handle,NULL
	);
}

int qcom_scm_shm_bridge_encode(
	uint64_t address,size_t size,uint32_t vmid,uint64_t*pfn_and_ns_perm,
	uint64_t*ipfn_and_s_perm,uint64_t*size_and_flags,uint64_t*ns_vmids
){
	if(unlikely(!pfn_and_ns_perm||!ipfn_and_s_perm||!size_and_flags||!ns_vmids||
		!size||address>UINT64_MAX-(size-1U)||(address&(PAGE_SIZE-1U))||
		(size&(PAGE_SIZE-1U))))return EINVAL;
	*pfn_and_ns_perm=address|QCOM_SCM_PERM_RW;
	*ipfn_and_s_perm=address|QCOM_SCM_PERM_RW;
	*size_and_flags=size|BIT(QCOM_SCM_SHM_NUM_VM_SHIFT);
	*ns_vmids=vmid;
	if(vmid==QCOM_SCM_VMID_SELF_OWNER){
		*size_and_flags=size|QCOM_SCM_SHM_SELF_OWNER|
			(QCOM_SCM_PERM_RW<<QCOM_SCM_SHM_SELF_OWNER_PERM_SHIFT);
		*ns_vmids=0;
	}
	return 0;
}

int qcom_scm_shm_bridge_create(uint64_t pfn_and_ns_perm,uint64_t ipfn_and_s_perm,uint64_t size_and_flags,uint64_t ns_vmids,uint64_t*handle){
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	int r;
	if(!scm)return EPROBE_DEFER;
	r=qcom_scm_shm_bridge_create_state(scm,pfn_and_ns_perm,ipfn_and_s_perm,size_and_flags,ns_vmids,handle);
	qcom_scm_state_release(scm);
	return r;
}

int qcom_scm_shm_bridge_create_region_state(
	qcom_scm_state*scm,uint64_t address,size_t size,uint64_t*handle,
	bool*shared
){
	uint64_t pfn_and_ns_perm,ipfn_and_s_perm,size_and_flags,ns_vmids;
	int r;
	if(unlikely(!scm||!handle||!shared||!size||
		address>UINT64_MAX-(size-1U)||(address&(PAGE_SIZE-1U))||
		(size&(PAGE_SIZE-1U))))return EINVAL;
	*handle=0;
	*shared=false;
	if(!scm->shm_bridge_enabled){
		return 0;
	}
	r=qcom_scm_shm_bridge_encode(address,size,scm->shm_bridge_vmid,
		&pfn_and_ns_perm,&ipfn_and_s_perm,&size_and_flags,&ns_vmids);
	if(!r)r=qcom_scm_shm_bridge_create_state(
		scm,pfn_and_ns_perm,ipfn_and_s_perm,size_and_flags,ns_vmids,handle
	);
	if(!r)*shared=true;
	return r;
}

int qcom_scm_shm_bridge_create_region(uint64_t address,size_t size,uint64_t*handle){
	qcom_scm_state*scm;
	bool shared;
	int r;
	if(unlikely(!handle||!size||address>UINT64_MAX-(size-1U)||
		(address&(PAGE_SIZE-1U))||(size&(PAGE_SIZE-1U))))return EINVAL;
	if(unlikely(!(scm=qcom_scm_state_acquire(true))))return EPROBE_DEFER;
	r=qcom_scm_shm_bridge_create_region_state(scm,address,size,handle,&shared);
	qcom_scm_state_release(scm);
	return r;
}

int qcom_scm_shm_bridge_delete_state_with_transport(
	qcom_scm_state*scm,uint64_t handle,
	const qcom_scm_test_transport*transport
){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_MP,
		.cmd=QCOM_SCM_MP_SHM_BRIDGE_DELETE,
		.arginfo=QCOM_SCM_ARGS(1),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	desc.args[0]=handle;
	return qcom_scm_call_state_with_transport(scm,&desc,NULL,false,true,transport);
}

int qcom_scm_shm_bridge_delete_state(qcom_scm_state*scm,uint64_t handle){
	return qcom_scm_shm_bridge_delete_state_with_transport(scm,handle,NULL);
}

int qcom_scm_shm_bridge_delete(uint64_t handle){
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	int r;
	if(!scm)return EPROBE_DEFER;
	r=qcom_scm_shm_bridge_delete_state(scm,handle);
	qcom_scm_state_release(scm);
	return r;
}

bool qcom_scm_shm_bridge_blacklisted_tree(fdt tree){
	static const char*const compatibles[]={
		"qcom,sc7180",
		"qcom,sc8180x",
		"qcom,sdm670",
		"qcom,sdm845",
		"qcom,sm7150",
		"qcom,sm8150",
	};
	if(!tree)return false;
	for(unsigned index=0;index<ARRAY_SIZE(compatibles);index++)
		if(fdt_node_check_compatible(tree,0,compatibles[index])==0)return true;
	return false;
}

static bool qcom_scm_shm_bridge_blacklisted(qcom_scm_state*scm){
	return qcom_scm_shm_bridge_blacklisted_tree(device_get_fdt(scm->dev));
}

int qcom_scm_setup_ext_pool(qcom_scm_state*scm){
	const fdt32_t*property;
	fdt tree=device_get_fdt(scm->dev);
	uint32_t vmid=QCOM_SCM_VMID_HLOS;
	int length=0,r;
	if(QCOM_SCM_EXT_SLOT_COUNT==0)return ENOTSUP;
	property=NULL;
	if(tree)property=fdt_getprop(tree,scm->dev->of.node,"qcom,shm-bridge-vmid",&length);
	if(property){
		if(length!=(int)sizeof(*property)){
			r=EINVAL;
			goto fail;
		}
		vmid=fdt32_to_cpu(*property);
	}else if(length<0&&length!=-FDT_ERR_NOTFOUND){
		return EINVAL;
	}
	if(vmid==QCOM_SCM_VMID_SELF_OWNER||!qcom_scm_shm_bridge_blacklisted(scm)){
		r=qcom_scm_shm_bridge_enable_state(scm);
		if(r!=ENOTSUP){
			if(r)return r;
			scm->shm_bridge_enabled=true;
			scm->shm_bridge_vmid=vmid;
		}
	}
	r=qcom_tzmem_scm_alloc(scm,PAGE_SIZE,true,&scm->ext_pool);
	if(r)return r;
	if((r=qcom_tzmem_scm_to_phys(scm,scm->ext_pool,&scm->ext_pool_dma))!=0)goto fail;
	if(unlikely(scm->ext_pool_dma&(PAGE_SIZE-1U))){
		r=EPROTO;
		goto fail;
	}
	if((scm->convention==QCOM_SCM_CONVENTION_ARM_32||
		scm->convention==QCOM_SCM_CONVENTION_LEGACY)&&
		scm->ext_pool_dma>UINT32_MAX-(PAGE_SIZE-1U)){
		r=ERANGE;
		goto fail;
	}
	return 0;
fail:
	{
		int cleanup=qcom_tzmem_scm_free(scm,scm->ext_pool);
		if(cleanup)return cleanup;
	}
	scm->ext_pool=NULL;
	scm->ext_pool_dma=UINT64_MAX;
	return r;
}

int qcom_scm_release_ext_pool(qcom_scm_state*scm){
	int r;
	if(!scm->ext_pool)return 0;
	if(unlikely(scm->ext_slots))WARN_ON(true);
	r=qcom_tzmem_scm_free(scm,scm->ext_pool);
	if(r){
		dev_error(scm->dev,"failed to release extended-argument page: %s",strerror(r));
		return r;
	}
	scm->ext_pool=NULL;
	scm->ext_pool_dma=UINT64_MAX;
	return 0;
}
