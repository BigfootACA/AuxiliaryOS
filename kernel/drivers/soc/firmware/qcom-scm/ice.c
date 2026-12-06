/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#define TAG "qcom-scm"
#include"scm-state.h"
#include"tzmem.h"
#include"wrapped-key.h"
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

bool qcom_scm_has_wrapped_key_support(void){
	return qcom_scm_is_call_available(QCOM_SCM_SVC_ES, QCOM_SCM_ES_DERIVE_SW_SECRET);
}

int qcom_scm_derive_sw_secret_state_with_transport(
	qcom_scm_state*scm,
	const uint8_t*input,size_t input_size,uint8_t*output,size_t output_size,
	const qcom_scm_test_transport*transport
){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_ES,
		.cmd = QCOM_SCM_ES_DERIVE_SW_SECRET,
		.arginfo = QCOM_SCM_ARGS(4, QCOM_SCM_RW, QCOM_SCM_VAL, QCOM_SCM_RW, QCOM_SCM_VAL),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	dma_addr_t buffer_dma=UINT64_MAX,output_dma;
	uint8_t*buffer;
	size_t input_span,total;
	bool acquired=false;
	int r;
	if (!output || output_size != QCOM_SCM_SW_SECRET_SIZE)
		return EINVAL;
	qcom_scm_secure_clear(output, output_size);
	if (!input || input_size != QCOM_SCM_WRAPPED_KEY_SIZE)
		return EINVAL;
	input_span = round_up(input_size, 64U);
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
	memcpy(buffer, input, input_size);
	desc.args[0] = buffer_dma;
	desc.args[1] = input_size;
	desc.args[2] = output_dma;
	desc.args[3] = output_size;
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
	if (r)
		qcom_scm_secure_clear(output, output_size);
	return r;
}

int qcom_scm_derive_sw_secret(const uint8_t*ephemeral_key,size_t ephemeral_key_size,uint8_t*secret,size_t secret_size){
	return qcom_scm_derive_sw_secret_state_with_transport(NULL, ephemeral_key,
		ephemeral_key_size, secret, secret_size, NULL);
}
