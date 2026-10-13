/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#define TAG "qcom-scm"
#include"scm-state.h"
#include"scm-endian.h"
#include<errno.h>
#include<limits.h>
#include<kernel/core/kernel.h>
#include<smccc.h>

typedef struct qcom_scm_current_perm{
	uint32_t vmid;
	uint32_t perm;
	uint64_t context;
	uint32_t context_size;
	uint32_t unused;
}qcom_scm_current_perm;

typedef struct qcom_scm_mem_map{
	uint64_t address;
	uint64_t size;
}qcom_scm_mem_map;

_Static_assert(sizeof(qcom_scm_current_perm)==24,"Qualcomm SCM permission descriptor size");
_Static_assert(sizeof(qcom_scm_mem_map)==16,"Qualcomm SCM memory-map descriptor size");

static unsigned qcom_scm_weight64(uint64_t value){
	unsigned count=0;
	while(value){
		value&=value-1U;
		count++;
	}
	return count;
}

int qcom_scm_assign_mem(uint64_t address,size_t size,uint64_t*source,const qcom_scm_vmperm*destination,unsigned destination_count){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_MP,
		.cmd=QCOM_SCM_MP_ASSIGN,
		.arginfo=QCOM_SCM_ARGS(7,QCOM_SCM_RO,QCOM_SCM_VAL,QCOM_SCM_RO,QCOM_SCM_VAL,QCOM_SCM_RO,QCOM_SCM_VAL,QCOM_SCM_VAL),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	qcom_scm_res result={0};
	qcom_scm_state*scm;
	qcom_scm_current_perm*dest;
	qcom_scm_mem_map*region;
	dma_addr_t dma=UINT64_MAX;
	uint32_t*src;
	uint64_t owners,next=0;
	uint8_t*buffer;
	size_t source_size,source_span,map_span,dest_size,dest_span,total;
	unsigned source_count,index=0;
	int r;
	if(unlikely(!size||address>UINT64_MAX-(size-1U)||!source||!destination||!destination_count||destination_count>64U))return EINVAL;
	owners=*source;
	if(unlikely(!owners))return EINVAL;
	for(unsigned i=0;i<destination_count;i++){
		uint32_t vmid=destination[i].vmid;
		uint32_t perm=destination[i].perm;
		if(unlikely(vmid>=64U||!perm||(perm&~QCOM_SCM_PERM_RWX)||(next&(UINT64_C(1)<<vmid))))return EINVAL;
		next|=UINT64_C(1)<<vmid;
	}
	source_count=qcom_scm_weight64(owners);
	if(unlikely(source_count>SIZE_MAX/sizeof(*src)))return EOVERFLOW;
	source_size=(size_t)source_count*sizeof(*src);
	if(unlikely(source_size>SIZE_MAX-63U||sizeof(*region)>SIZE_MAX-63U||destination_count>SIZE_MAX/sizeof(*dest)))return EOVERFLOW;
	source_span=round_up(source_size,64U);
	map_span=round_up(sizeof(*region),64U);
	dest_size=(size_t)destination_count*sizeof(*dest);
	if(unlikely(dest_size>SIZE_MAX-63U))return EOVERFLOW;
	dest_span=round_up(dest_size,64U);
	if(unlikely(source_span>SIZE_MAX-map_span||source_span+map_span>SIZE_MAX-dest_span))return EOVERFLOW;
	total=source_span+map_span+dest_span;
	if(unlikely(!(scm=qcom_scm_state_acquire(true))))return EPROBE_DEFER;
	buffer=dma_alloc_coherent(scm->dev,total,&dma);
	if(unlikely(!buffer)){
		r=errno?:ENOMEM;
		goto release;
	}
	src=(uint32_t*)buffer;
	for(unsigned bit=0;bit<64U;bit++)if(owners&(UINT64_C(1)<<bit))src[index++]=qcom_scm_cpu_to_le32(bit);
	region=(qcom_scm_mem_map*)(buffer+source_span);
	region->address=qcom_scm_cpu_to_le64(address);
	region->size=qcom_scm_cpu_to_le64(size);
	dest=(qcom_scm_current_perm*)(buffer+source_span+map_span);
	for(unsigned i=0;i<destination_count;i++){
		dest[i].vmid=qcom_scm_cpu_to_le32(destination[i].vmid);
		dest[i].perm=qcom_scm_cpu_to_le32(destination[i].perm);
		dest[i].context=qcom_scm_cpu_to_le64(0);
		dest[i].context_size=qcom_scm_cpu_to_le32(0);
		dest[i].unused=qcom_scm_cpu_to_le32(0);
	}
	if(unlikely(index!=source_count||dma>UINT64_MAX-(total-1U))){
		r=EPROTO;
		goto free_buffer;
	}
	if(
		unlikely(
			(scm->convention==QCOM_SCM_CONVENTION_ARM_32||scm->convention==QCOM_SCM_CONVENTION_LEGACY)&&
			(dma>UINT32_MAX||total-1U>UINT32_MAX-dma)
		)
	){
		r=ERANGE;
		goto free_buffer;
	}
	dma_sync_single_for_device(scm->dev,dma,total,DMA_TO_DEVICE);
	desc.args[0]=dma+source_span;
	desc.args[1]=sizeof(*region);
	desc.args[2]=dma;
	desc.args[3]=source_size;
	desc.args[4]=dma+source_span+map_span;
	desc.args[5]=dest_size;
	desc.args[6]=0;
	r=qcom_scm_call_state(scm,&desc,&result,false,true);
	if(!r)r=qcom_scm_result_status(result.result[0]);
	if(!r)*source=next;
free_buffer:
	dma_free_coherent(scm->dev,total,buffer,dma);
release:
	qcom_scm_state_release(scm);
	return r;
}

bool qcom_scm_restore_sec_cfg_available(void){
	return qcom_scm_is_call_available(QCOM_SCM_SVC_MP,QCOM_SCM_MP_RESTORE_SEC_CFG);
}

int qcom_scm_restore_sec_cfg(uint32_t device_id,uint32_t spare){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_MP,
		.cmd=QCOM_SCM_MP_RESTORE_SEC_CFG,
		.arginfo=QCOM_SCM_ARGS(2),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	qcom_scm_res result={0};
	int r;
	desc.args[0]=device_id;
	desc.args[1]=spare;
	r=qcom_scm_call(&desc,&result);
	if(r)return r;
	return qcom_scm_result_status(result.result[0]);
}

int qcom_scm_set_gpu_smmu_aperture(unsigned context_bank){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_MP,
		.cmd=QCOM_SCM_MP_CP_SMMU_APERTURE_ID,
		.arginfo=QCOM_SCM_ARGS(4),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	if(context_bank>UINT8_MAX)return ERANGE;
	desc.args[0]=0xffff0000U|context_bank;
	desc.args[1]=UINT32_MAX;
	desc.args[2]=UINT32_MAX;
	desc.args[3]=UINT32_MAX;
	return qcom_scm_call(&desc,NULL);
}

int qcom_scm_iommu_secure_ptbl_size(uint32_t spare,size_t*size){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_MP,
		.cmd=QCOM_SCM_MP_IOMMU_SECURE_PTBL_SIZE,
		.arginfo=QCOM_SCM_ARGS(1),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	qcom_scm_res result={0};
	int r;
	desc.args[0]=spare;
	if((r=qcom_scm_call(&desc,&result))!=0)return r;
	if(result.result[0]>SIZE_MAX)return EOVERFLOW;
	if(size)*size=(size_t)result.result[0];
	return qcom_scm_result_status(result.result[1]);
}

int qcom_scm_iommu_secure_ptbl_init(uint64_t address,uint32_t size,uint32_t spare){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_MP,
		.cmd=QCOM_SCM_MP_IOMMU_SECURE_PTBL_INIT,
		.arginfo=QCOM_SCM_ARGS(3,QCOM_SCM_RW,QCOM_SCM_VAL,QCOM_SCM_VAL),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	desc.args[0]=address;
	desc.args[1]=size;
	desc.args[2]=spare;
	return qcom_scm_call(&desc,NULL);
}

int qcom_scm_iommu_set_cp_pool_size(uint32_t spare,uint32_t size){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_MP,
		.cmd=QCOM_SCM_MP_IOMMU_SET_CP_POOL_SIZE,
		.arginfo=QCOM_SCM_ARGS(2),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	desc.args[0]=size;
	desc.args[1]=spare;
	return qcom_scm_call(&desc,NULL);
}

int qcom_scm_iommu_set_pt_format(uint32_t secure_id,uint32_t context,uint32_t format){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_SMMU_PROGRAM,
		.cmd=QCOM_SCM_SMMU_PT_FORMAT,
		.arginfo=QCOM_SCM_ARGS(3),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	desc.args[0]=secure_id;
	desc.args[1]=context;
	desc.args[2]=format;
	return qcom_scm_call(&desc,NULL);
}

int qcom_scm_qsmmu500_wait_safe_toggle(bool enable){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_SMMU_PROGRAM,
		.cmd=QCOM_SCM_SMMU_CONFIG_ERRATA1,
		.arginfo=QCOM_SCM_ARGS(2),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	desc.args[0]=QCOM_SCM_SMMU_CONFIG_ERRATA1_ALL;
	desc.args[1]=enable;
	return qcom_scm_call_atomic_early(&desc,NULL);
}
