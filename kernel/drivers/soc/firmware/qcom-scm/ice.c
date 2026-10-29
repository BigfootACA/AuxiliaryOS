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
#include<platform.h>
#include<smccc.h>

static void qcom_scm_secure_clear(void*buffer,size_t size){
	volatile uint8_t*bytes=buffer;
	while(size--)*bytes++=0;
	mem_barrier();
}

static void qcom_scm_ice_dma_sync(
	const qcom_scm_test_transport*transport,device*dev,dma_addr_t dma,
	size_t size,dma_direction direction,bool for_cpu
){
	if(transport&&transport->dma_sync)
		transport->dma_sync(transport->context,dev,dma,size,direction,for_cpu);
	else if(for_cpu)dma_sync_single_for_cpu(dev,dma,size,direction);
	else dma_sync_single_for_device(dev,dma,size,direction);
}

static bool qcom_scm_dma_range_supported(const qcom_scm_state*scm,dma_addr_t address,size_t size){
	if(unlikely(!scm||!size||address>UINT64_MAX-(size-1U)))return false;
	if(scm->convention!=QCOM_SCM_CONVENTION_ARM_32&&scm->convention!=QCOM_SCM_CONVENTION_LEGACY)return true;
	return address<=UINT32_MAX&&size-1U<=UINT32_MAX-address;
}

bool qcom_scm_ice_available(void){
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	bool available;
	if(!scm)return false;
	available=qcom_scm_is_call_available_state(scm,QCOM_SCM_SVC_ES,QCOM_SCM_ES_INVALIDATE_ICE_KEY)&&
		qcom_scm_is_call_available_state(scm,QCOM_SCM_SVC_ES,QCOM_SCM_ES_CONFIG_SET_ICE_KEY);
	qcom_scm_state_release(scm);
	return available;
}

int qcom_scm_ice_invalidate_key(uint32_t index){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_ES,
		.cmd=QCOM_SCM_ES_INVALIDATE_ICE_KEY,
		.arginfo=QCOM_SCM_ARGS(1,QCOM_SCM_VAL),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	desc.args[0]=index;
	return qcom_scm_call(&desc,NULL);
}

int qcom_scm_ice_set_key_state_with_transport(
	qcom_scm_state*scm,uint32_t index,const uint8_t*key,size_t key_size,
	qcom_scm_ice_cipher cipher,uint32_t data_unit_size,
	const qcom_scm_test_transport*transport
){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_ES,
		.cmd=QCOM_SCM_ES_CONFIG_SET_ICE_KEY,
		.arginfo=QCOM_SCM_ARGS(5,QCOM_SCM_VAL,QCOM_SCM_RW,QCOM_SCM_VAL,QCOM_SCM_VAL,QCOM_SCM_VAL),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	dma_addr_t key_dma=UINT64_MAX;
	uint8_t*copy;
	bool acquired=false;
	int r;
	if(unlikely(!key||!key_size||key_size>UINT32_MAX||!data_unit_size))return EINVAL;
	switch(cipher){
		case QCOM_SCM_ICE_CIPHER_AES_128_XTS:
		case QCOM_SCM_ICE_CIPHER_AES_128_CBC:
		case QCOM_SCM_ICE_CIPHER_AES_256_XTS:
		case QCOM_SCM_ICE_CIPHER_AES_256_CBC:break;
		default:return EINVAL;
	}
	if(!scm){
		if(unlikely(!(scm=qcom_scm_state_acquire(true))))return EPROBE_DEFER;
		acquired=true;
	}
	if((r=qcom_tzmem_scm_alloc(scm,key_size,true,(void**)&copy))!=0)goto release;
	if((r=qcom_tzmem_scm_to_phys(scm,copy,&key_dma))!=0)goto free_copy;
	if(!qcom_scm_dma_range_supported(scm,key_dma,key_size)){
		r=ERANGE;
		goto free_copy;
	}
	memcpy(copy,key,key_size);
	qcom_scm_ice_dma_sync(
		transport,scm->dev,key_dma,key_size,DMA_TO_DEVICE,false
	);
	desc.args[0]=index;
	desc.args[1]=key_dma;
	desc.args[2]=key_size;
	desc.args[3]=cipher;
	desc.args[4]=data_unit_size;
	r=qcom_scm_call_state_with_transport(scm,&desc,NULL,false,true,transport);
free_copy:
	qcom_scm_secure_clear(copy,key_size);
	if(key_dma!=UINT64_MAX)
		qcom_scm_ice_dma_sync(
			transport,scm->dev,key_dma,key_size,DMA_TO_DEVICE,false
		);
	{
		int cleanup=qcom_tzmem_scm_free(scm,copy);
		if(cleanup){
			dev_error(
				scm->dev,"failed to release ICE key buffer: %s",
				strerror(cleanup)
			);
			if(!r)r=cleanup;
		}
	}
release:
	if(acquired)qcom_scm_state_release(scm);
	return r;
}

int qcom_scm_ice_set_key(
	uint32_t index,const uint8_t*key,size_t key_size,
	qcom_scm_ice_cipher cipher,uint32_t data_unit_size
){
	return qcom_scm_ice_set_key_state_with_transport(
		NULL,index,key,key_size,cipher,data_unit_size,NULL
	);
}

bool qcom_scm_has_wrapped_key_support(void){
	static const uint32_t commands[]={
		QCOM_SCM_ES_DERIVE_SW_SECRET,
		QCOM_SCM_ES_GENERATE_ICE_KEY,
		QCOM_SCM_ES_PREPARE_ICE_KEY,
		QCOM_SCM_ES_IMPORT_ICE_KEY,
	};
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	bool available=true;
	if(!scm)return false;
	for(unsigned i=0;i<ARRAY_SIZE(commands);i++)if(!qcom_scm_is_call_available_state(scm,QCOM_SCM_SVC_ES,commands[i])){
		available=false;
		break;
	}
	qcom_scm_state_release(scm);
	return available;
}

int qcom_scm_ice_transform_state_with_transport(
	qcom_scm_state*scm,uint32_t command,qcom_scm_arg_type input_type,
	const uint8_t*input,size_t input_size,uint8_t*output,size_t output_size,
	const qcom_scm_test_transport*transport
){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_ES,
		.cmd=command,
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	dma_addr_t buffer_dma=UINT64_MAX,output_dma;
	uint8_t*buffer;
	size_t input_span,total;
	bool acquired=false;
	int r;
	if(unlikely(!output||!output_size||output_size>UINT32_MAX||(!!input!=!!input_size)||input_size>UINT32_MAX))return EINVAL;
	if(input_size>SIZE_MAX-63U)return EOVERFLOW;
	input_span=input_size?round_up(input_size,64U):0;
	if(input_span>SIZE_MAX-output_size)return EOVERFLOW;
	total=input_span+output_size;
	if(!scm){
		if(unlikely(!(scm=qcom_scm_state_acquire(true))))return EPROBE_DEFER;
		acquired=true;
	}
	if((r=qcom_tzmem_scm_alloc(scm,total,true,(void**)&buffer))!=0)goto release;
	if((r=qcom_tzmem_scm_to_phys(scm,buffer,&buffer_dma))!=0)goto free_buffer;
	if(!qcom_scm_dma_range_supported(scm,buffer_dma,total)){
		r=ERANGE;
		goto free_buffer;
	}
	output_dma=buffer_dma+input_span;
	if(input_size){
		memcpy(buffer,input,input_size);
		desc.arginfo=QCOM_SCM_ARGS(4,input_type,QCOM_SCM_VAL,QCOM_SCM_RW,QCOM_SCM_VAL);
		desc.args[0]=buffer_dma;
		desc.args[1]=input_size;
		desc.args[2]=output_dma;
		desc.args[3]=output_size;
	}else{
		desc.arginfo=QCOM_SCM_ARGS(2,QCOM_SCM_RW,QCOM_SCM_VAL);
		desc.args[0]=output_dma;
		desc.args[1]=output_size;
	}
	qcom_scm_ice_dma_sync(
		transport,scm->dev,buffer_dma,total,DMA_BIDIRECTIONAL,false
	);
	r=qcom_scm_call_state_with_transport(scm,&desc,NULL,false,true,transport);
	if(!r){
		qcom_scm_ice_dma_sync(
			transport,scm->dev,output_dma,output_size,DMA_FROM_DEVICE,true
		);
		memcpy(output,buffer+input_span,output_size);
	}
free_buffer:
	qcom_scm_secure_clear(buffer,total);
	if(buffer_dma!=UINT64_MAX)
		qcom_scm_ice_dma_sync(
			transport,scm->dev,buffer_dma,total,DMA_TO_DEVICE,false
		);
	{
		int cleanup=qcom_tzmem_scm_free(scm,buffer);
		if(cleanup){
			dev_error(
				scm->dev,"failed to release ICE transform buffer: %s",
				strerror(cleanup)
			);
			if(!r)r=cleanup;
		}
	}
release:
	if(acquired)qcom_scm_state_release(scm);
	return r;
}

int qcom_scm_derive_sw_secret(const uint8_t*ephemeral_key,size_t ephemeral_key_size,uint8_t*secret,size_t secret_size){
	return qcom_scm_ice_transform_state_with_transport(
		NULL,QCOM_SCM_ES_DERIVE_SW_SECRET,QCOM_SCM_RW,ephemeral_key,
		ephemeral_key_size,secret,secret_size,NULL
	);
}

int qcom_scm_generate_ice_key(uint8_t*long_term_key,size_t long_term_key_size){
	return qcom_scm_ice_transform_state_with_transport(
		NULL,QCOM_SCM_ES_GENERATE_ICE_KEY,QCOM_SCM_VAL,NULL,0,long_term_key,
		long_term_key_size,NULL
	);
}

int qcom_scm_prepare_ice_key(const uint8_t*long_term_key,size_t long_term_key_size,uint8_t*ephemeral_key,size_t ephemeral_key_size){
	return qcom_scm_ice_transform_state_with_transport(
		NULL,QCOM_SCM_ES_PREPARE_ICE_KEY,QCOM_SCM_RO,long_term_key,
		long_term_key_size,ephemeral_key,ephemeral_key_size,NULL
	);
}

int qcom_scm_import_ice_key(const uint8_t*raw_key,size_t raw_key_size,uint8_t*long_term_key,size_t long_term_key_size){
	return qcom_scm_ice_transform_state_with_transport(
		NULL,QCOM_SCM_ES_IMPORT_ICE_KEY,QCOM_SCM_RO,raw_key,raw_key_size,
		long_term_key,long_term_key_size,NULL
	);
}
