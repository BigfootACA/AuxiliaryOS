/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-scm-ice"
#include"scm-state.h"
#include"wrapped-key.h"
#include<kernel/crypt/crypto.h>
#include<smccc.h>

int qcom_scm_wrapped_program(const qcom_scm_wrapped_ops*ops,void*data,uint32_t index,
	const uint8_t*key,size_t size,bool*retained){
	qcom_scm_wrapped_buffer buffer={0};
	qcom_scm_desc desc={
		.owner=ARM_SMCCC_OWNER_SIP,.svc=QCOM_SCM_SVC_ES,.cmd=QCOM_SCM_ES_CONFIG_SET_ICE_KEY_V2,
		.arginfo=QCOM_SCM_ARGS(6,QCOM_SCM_VAL,QCOM_SCM_RW,QCOM_SCM_VAL,QCOM_SCM_VAL,QCOM_SCM_VAL,QCOM_SCM_VAL),
		.no_retry=true,
	};
	int r,cleanup;
	if(!retained)return EINVAL;
	*retained=false;
	if(!ops||!ops->alloc||!ops->share||!ops->call||!ops->unshare||!ops->sync||!ops->free||
		!key||size!=QCOM_SCM_WRAPPED_KEY_SIZE)return EINVAL;
	if((r=ops->alloc(data,&buffer)))return r;
	if(!buffer.data||buffer.size!=QCOM_SCM_WRAPPED_BUFFER_SIZE||
		(buffer.address&(QCOM_SCM_WRAPPED_BUFFER_SIZE-1U))||
		buffer.address>UINT64_MAX-(QCOM_SCM_WRAPPED_BUFFER_SIZE-1U)){r=ERANGE;goto free;}
	memset(buffer.data,0,buffer.size);
	memcpy(buffer.data,key,size);
	if((r=ops->share(data,&buffer)))goto free;
	buffer.shared=true;
	ops->sync(data,&buffer);
	desc.args[0]=index,desc.args[1]=buffer.address,desc.args[2]=size;
	r=ops->call(data,&desc);
	cleanup=ops->unshare(data,&buffer);
	if(cleanup){
		*retained=true;
		log_error("retaining wrapped-key DMA bridge; revoke_r=%d program_r=%d",cleanup,r);
		return r?:cleanup;
	}
free:
	if(buffer.data){crypto_memzero(buffer.data,buffer.size);ops->sync(data,&buffer);}
	ops->free(data,&buffer);
	return r;
}

int qcom_scm_wrapped_clear(const qcom_scm_wrapped_ops*ops,void*data,uint32_t index){
	qcom_scm_desc desc={
		.owner=ARM_SMCCC_OWNER_SIP,.svc=QCOM_SCM_SVC_ES,.cmd=QCOM_SCM_ES_CLEAR_ICE_KEY,
		.arginfo=QCOM_SCM_ARGS(2,QCOM_SCM_VAL,QCOM_SCM_VAL),
		.args={index,0},.no_retry=true,
	};
	if(!ops||!ops->call)return EINVAL;
	return ops->call(data,&desc);
}

static int native_alloc(void*data,qcom_scm_wrapped_buffer*buffer){
	qcom_scm_state*scm=data;
	dma_addr_t address;
	buffer->size=QCOM_SCM_WRAPPED_BUFFER_SIZE;
	buffer->data=dma_alloc_coherent(scm->dev,buffer->size,&address);
	if(!buffer->data)return errno?:ENOMEM;
	buffer->address=address;
	return 0;
}

static int native_share(void*data,qcom_scm_wrapped_buffer*buffer){
	qcom_scm_state*scm=data;
	if(scm->convention==QCOM_SCM_CONVENTION_ARM_32&&buffer->address>UINT32_MAX-(buffer->size-1U))return ERANGE;
	return qcom_scm_shm_bridge_create_region(buffer->address,buffer->size,&buffer->bridge);
}

static int native_call(void*data,const qcom_scm_desc*desc){
	return qcom_scm_call_state(data,desc,NULL,false,true);
}

static int native_unshare(void*data,qcom_scm_wrapped_buffer*buffer){
	return qcom_scm_shm_bridge_delete_state(data,buffer->bridge);
}

static void native_sync(void*data,qcom_scm_wrapped_buffer*buffer){
	qcom_scm_state*scm=data;
	dma_sync_single_for_device(scm->dev,buffer->address,buffer->size,DMA_TO_DEVICE);
}

static void native_free(void*data,qcom_scm_wrapped_buffer*buffer){
	qcom_scm_state*scm=data;
	if(buffer->data)dma_free_coherent(scm->dev,buffer->size,buffer->data,buffer->address);
}

static const qcom_scm_wrapped_ops native_ops={
	.alloc=native_alloc,.share=native_share,.call=native_call,.unshare=native_unshare,
	.sync=native_sync,.free=native_free,
};

bool qcom_scm_ice_wrapped_available(void){
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	bool available;
	if(!scm)return false;
	available=qcom_scm_is_call_available_state(scm,QCOM_SCM_SVC_ES,QCOM_SCM_ES_CONFIG_SET_ICE_KEY_V2)&&
		qcom_scm_is_call_available_state(scm,QCOM_SCM_SVC_ES,QCOM_SCM_ES_CLEAR_ICE_KEY);
	qcom_scm_state_release(scm);
	return available;
}

int qcom_scm_ice_set_wrapped_key(uint32_t index,const uint8_t*key,size_t size,bool*retained){
	qcom_scm_state*scm;
	int r;
	if(!retained)return EINVAL;
	*retained=false;
	if(!(scm=qcom_scm_state_acquire(true)))return EPROBE_DEFER;
	if(!scm->shm_bridge_enabled||
		(scm->convention!=QCOM_SCM_CONVENTION_ARM_64&&scm->convention!=QCOM_SCM_CONVENTION_ARM_32))r=ENOTSUP;
	else r=qcom_scm_wrapped_program(&native_ops,scm,index,key,size,retained);
	if(!*retained)qcom_scm_state_release(scm);
	return r;
}

int qcom_scm_ice_clear_wrapped_key(uint32_t index){
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	int r;
	if(!scm)return EPROBE_DEFER;
	if(scm->convention!=QCOM_SCM_CONVENTION_ARM_64&&scm->convention!=QCOM_SCM_CONVENTION_ARM_32)r=ENOTSUP;
	else r=qcom_scm_wrapped_clear(&native_ops,scm,index);
	qcom_scm_state_release(scm);
	return r;
}
