/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Qualcomm SCM SMCCC and legacy calling conventions, derived from Linux.
 */

#define TAG "qcom-scm-call"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<list.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/soc/dma.h>
#include<kernel/core/driver.h>
#include<platform.h>
#include<smccc.h>
#include"qcom-scm-call.h"

#define QCOM_SCM_EBUSY_WAIT_MS        30U
#define QCOM_SCM_EBUSY_MAX_RETRIES    20U
#define QCOM_SCM_EBUSY_MAX_BACKOFF_MS 1000U
#define QCOM_SCM_REG_ARGS             4U
#define QCOM_SCM_FIRST_EXT_ARG        3U
#define QCOM_SCM_EXT_ARGS             (QCOM_SCM_MAX_ARGS-QCOM_SCM_FIRST_EXT_ARG)
#define QCOM_SCM_LEGACY_ATOMIC_ARGS   5U
#define QCOM_SCM_LEGACY_CLASS_REG     (0x2U<<8)
#define QCOM_SCM_LEGACY_MASK_IRQS     BIT(5)
#define QCOM_SCM_ARGINFO_MASK          0x00ffffffU

typedef struct qcom_scm_smccc_args{
	uint64_t args[8];
}qcom_scm_smccc_args;

static mutex qcom_scm_call_lock=mutex_initiator("qcom-scm-call");

static uint32_t qcom_scm_get_le32(const void*pointer){
	const uint8_t*p=pointer;
	return (uint32_t)p[0]|((uint32_t)p[1]<<8)|
		((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}

static void qcom_scm_put_le32(void*pointer,uint32_t value){
	uint8_t*p=pointer;
	p[0]=(uint8_t)value,p[1]=(uint8_t)(value>>8);
	p[2]=(uint8_t)(value>>16),p[3]=(uint8_t)(value>>24);
}

static void qcom_scm_put_le64(void*pointer,uint64_t value){
	qcom_scm_put_le32(pointer,(uint32_t)value);
	qcom_scm_put_le32((uint8_t*)pointer+4,(uint32_t)(value>>32));
}

int qcom_scm_remap_error(int64_t error){
	switch(error){
		case 0:return 0;
		case QCOM_SCM_ERROR:return EIO;
		case QCOM_SCM_EINVAL_ADDR:
		case QCOM_SCM_EINVAL_ARG:return EINVAL;
		case QCOM_SCM_EOPNOTSUPP:return ENOTSUP;
		case QCOM_SCM_ENOMEM:return ENOMEM;
		case QCOM_SCM_V2_EBUSY:return EBUSY;
		default:return EINVAL;
	}
}

static void qcom_scm_smccc_invoke(
	const qcom_scm_smccc_args*call,arm_smccc_res*result,
	const qcom_scm_test_transport*transport
){
	qcom_scm_smccc_args current=*call;
	arm_smccc_quirk quirk={.id=ARM_SMCCC_QUIRK_QCOM_A6};
	quirk.state.a6=0;
	do{
		if(transport){
			uint64_t values[4]={0};
			transport->smc(transport->context,current.args,values);
			result->a0=values[0],result->a1=values[1];
			result->a2=values[2],result->a3=values[3];
		}else arm_smccc_smc_quirk(
			current.args[0],current.args[1],current.args[2],current.args[3],
			current.args[4],current.args[5],quirk.state.a6,current.args[7],result,&quirk
		);
		if((int64_t)result->a0==QCOM_SCM_INTERRUPTED)
			current.args[0]=result->a0;
	}while((int64_t)result->a0==QCOM_SCM_INTERRUPTED);
}

static void qcom_scm_fill_resume(qcom_scm_smccc_args*resume,uint32_t call_context){
	memzero(resume,sizeof(*resume));
	resume->args[0]=ARM_SMCCC_CALL_VAL(
		ARM_SMCCC_STD_CALL,ARM_SMCCC_SMC_64,ARM_SMCCC_OWNER_SIP,QCOM_SCM_SMC_FNID(QCOM_SCM_SVC_WAITQ,QCOM_SCM_WAITQ_RESUME)
	);
	resume->args[1]=QCOM_SCM_ARGS(1);
	resume->args[2]=call_context;
}

static int qcom_scm_smccc_do(
	qcom_scm_smccc_args*call,arm_smccc_res*result,bool atomic,
	bool no_retry,const qcom_scm_test_transport*transport
){
	qcom_scm_smccc_args resume;
	qcom_scm_smccc_args*current=call;
	unsigned retry=0;
	int r=0;
	if(atomic){
		qcom_scm_smccc_invoke(call,result,transport);
		return 0;
	}
	do{
		if((r=mutex_lock(&qcom_scm_call_lock))!=0)return r;
		current=call;
		r=0;
		do{
			qcom_scm_smccc_invoke(current,result,transport);
			if((int64_t)result->a0!=QCOM_SCM_WAITQ_SLEEP)break;
			if(transport){
				if(!transport->wait){r=ENOTSUP;break;}
				r=transport->wait(transport->context,(uint32_t)result->a1);
			}else r=qcom_scm_wait_for_wq_completion((uint32_t)result->a1);
			if(r)break;
			qcom_scm_fill_resume(&resume,(uint32_t)result->a2);
			current=&resume;
		}while(true);
		mutex_unlock(&qcom_scm_call_lock);
		if(r)return r;
		if((int64_t)result->a0!=QCOM_SCM_V2_EBUSY)break;
		if(no_retry)break;
		if(retry++>=QCOM_SCM_EBUSY_MAX_RETRIES){
			log_error("SCM call remained busy after %u retries",retry);
			break;
		}
		unsigned delay=QCOM_SCM_EBUSY_WAIT_MS<<MIN(retry-1U,5U);
		if(retry>6U||delay>QCOM_SCM_EBUSY_MAX_BACKOFF_MS)
			delay=QCOM_SCM_EBUSY_MAX_BACKOFF_MS;
		if(transport){
			if(!transport->sleep)return ENOTSUP;
			transport->sleep(transport->context,delay);
		}else msleep(delay);
	}while(true);
	return 0;
}

int qcom_scm_smc_call_with_transport(
	device*dev,const qcom_scm_desc*desc,qcom_scm_convention convention,
	qcom_scm_res*res,bool atomic,const qcom_scm_test_transport*transport
){
	qcom_scm_smccc_args call={0};
	arm_smccc_res smc_result={0};
	dma_addr_t extended_dma=UINT64_MAX;
	void*extended=NULL;
	unsigned arg_count,index,word_size;
	uint32_t call_type,call_width;
	size_t extended_size;
	int r;
	if(transport&&!transport->smc)return EINVAL;
	if(unlikely(!desc||desc->owner>ARM_SMCCC_OWNER_MASK))return EINVAL;
	if(unlikely(desc->svc>0xffU||desc->cmd>0xffU||(desc->arginfo&~QCOM_SCM_ARGINFO_MASK)))return EINVAL;
	arg_count=desc->arginfo&0xfU;
	if(unlikely(arg_count>QCOM_SCM_MAX_ARGS))return E2BIG;
	if(convention!=QCOM_SCM_CONVENTION_ARM_32&&convention!=QCOM_SCM_CONVENTION_ARM_64)return EINVAL;
	call_type=atomic?ARM_SMCCC_FAST_CALL:ARM_SMCCC_STD_CALL;
	call_width=convention==QCOM_SCM_CONVENTION_ARM_32?
		ARM_SMCCC_SMC_32:ARM_SMCCC_SMC_64;
	call.args[0]=ARM_SMCCC_CALL_VAL(call_type,call_width,desc->owner,QCOM_SCM_SMC_FNID(desc->svc,desc->cmd));
	call.args[1]=desc->arginfo;
	for(index=0;index<QCOM_SCM_REG_ARGS;index++)
		call.args[index+2U]=desc->args[index];
	if(arg_count>QCOM_SCM_REG_ARGS){
		word_size=call_width==ARM_SMCCC_SMC_32?4U:8U;
		extended_size=QCOM_SCM_EXT_ARGS*word_size;
		if(unlikely(!dev))return EINVAL;
		if(transport){
			if(!transport->ext_acquire||!transport->ext_release||!transport->dma_sync)return EINVAL;
			r=transport->ext_acquire(transport->context,dev,&extended,&extended_dma);
		}else r=qcom_scm_ext_args_acquire(dev,&extended,&extended_dma);
		if(r)
			return r;
		if(call_width==ARM_SMCCC_SMC_32&&extended_dma>UINT32_MAX){
			r=ERANGE;
			goto out;
		}
		for(index=0;index<QCOM_SCM_EXT_ARGS;index++){
			uint64_t value=desc->args[index+QCOM_SCM_FIRST_EXT_ARG];
			if(word_size==4U)qcom_scm_put_le32((uint8_t*)extended+index*4U,(uint32_t)value);
			else qcom_scm_put_le64((uint8_t*)extended+index*8U,value);
		}
		if(transport)transport->dma_sync(transport->context,dev,extended_dma,
			extended_size,DMA_TO_DEVICE,false);
		else dma_sync_single_for_device(dev,extended_dma,extended_size,DMA_TO_DEVICE);
		call.args[5]=extended_dma;
	}
	r=qcom_scm_smccc_do(&call,&smc_result,atomic,desc->no_retry,transport);
	if(r)goto out;
	if(res){
		res->result[0]=smc_result.a1;
		res->result[1]=smc_result.a2;
		res->result[2]=smc_result.a3;
	}
	if((int64_t)smc_result.a0)
		r=qcom_scm_remap_error((int64_t)smc_result.a0);
	else r=0;
out:
	if(extended){
		if(transport)transport->ext_release(transport->context,dev,extended,extended_dma);
		else qcom_scm_ext_args_release(dev,extended,extended_dma);
	}
	return r;
}

int qcom_scm_smc_call(device*dev,const qcom_scm_desc*desc,qcom_scm_convention convention,qcom_scm_res*res,bool atomic){
	return qcom_scm_smc_call_with_transport(dev,desc,convention,res,atomic,NULL);
}

int qcom_scm_smc_get_waitq_with_transport(
	uint32_t*wq_ctx,uint32_t*flags,uint32_t*more_pending,
	const qcom_scm_test_transport*transport
){
	qcom_scm_smccc_args call={0};
	arm_smccc_res result={0};
	if(unlikely(!wq_ctx||!flags||!more_pending))return EINVAL;
	if(transport&&!transport->smc)return EINVAL;
	call.args[0]=ARM_SMCCC_CALL_VAL(
		ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_64,ARM_SMCCC_OWNER_SIP,QCOM_SCM_SMC_FNID(QCOM_SCM_SVC_WAITQ,QCOM_SCM_WAITQ_GET_WQ_CTX)
	);
	qcom_scm_smccc_invoke(&call,&result,transport);
	if((int64_t)result.a0)
		return qcom_scm_remap_error((int64_t)result.a0);
	*wq_ctx=(uint32_t)result.a1;
	*flags=(uint32_t)result.a2;
	*more_pending=(uint32_t)result.a3;
	return 0;
}

int qcom_scm_smc_get_waitq(uint32_t*wq_ctx,uint32_t*flags,uint32_t*more_pending){
	return qcom_scm_smc_get_waitq_with_transport(wq_ctx,flags,more_pending,NULL);
}

static uint32_t qcom_scm_legacy_atomic_id(const qcom_scm_desc*desc,unsigned count){
	return (QCOM_SCM_LEGACY_FNID(desc->svc,desc->cmd)<<12)|
		QCOM_SCM_LEGACY_CLASS_REG|QCOM_SCM_LEGACY_MASK_IRQS|(count&0xfU);
}

static void qcom_scm_legacy_smc_once(
	const qcom_scm_smccc_args*call,arm_smccc_res*result,
	const qcom_scm_test_transport*transport
){
	if(transport){
		uint64_t values[4]={0};
		transport->smc(transport->context,call->args,values);
		result->a0=values[0],result->a1=values[1];
		result->a2=values[2],result->a3=values[3];
	}else arm_smccc_smc(
		call->args[0],call->args[1],call->args[2],call->args[3],
		call->args[4],call->args[5],call->args[6],call->args[7],result
	);
}

static int qcom_scm_legacy_atomic(
	const qcom_scm_desc*desc,qcom_scm_res*res,
	const qcom_scm_test_transport*transport
){
	qcom_scm_smccc_args call={0};
	arm_smccc_res result={0};
	unsigned count=desc->arginfo&0xfU;
	int context=0;
	if(unlikely(desc->svc>0x3fU||desc->cmd>0x3ffU||(desc->arginfo&~QCOM_SCM_ARGINFO_MASK)))return EINVAL;
	if(count>QCOM_SCM_LEGACY_ATOMIC_ARGS)return E2BIG;
	call.args[0]=qcom_scm_legacy_atomic_id(desc,count);
	call.args[1]=(uint64_t)(uintptr_t)&context;
	for(unsigned index=0;index<QCOM_SCM_LEGACY_ATOMIC_ARGS;index++)
		call.args[index+2U]=desc->args[index];
	if(transport)qcom_scm_legacy_smc_once(&call,&result,transport);
	else qcom_scm_legacy_smc_once(&call,&result,NULL);
	if(res){
		res->result[0]=result.a1;
		res->result[1]=result.a2;
		res->result[2]=result.a3;
	}
	if((int64_t)result.a0)
		return qcom_scm_remap_error((int64_t)result.a0);
	return 0;
}

static void qcom_scm_legacy_invoke(
	const qcom_scm_smccc_args*call,arm_smccc_res*result,
	const qcom_scm_test_transport*transport
){
	do{
		qcom_scm_legacy_smc_once(call,result,transport);
	}while((int64_t)result->a0==QCOM_SCM_INTERRUPTED);
}

static int qcom_scm_legacy_normal(
	device*dev,const qcom_scm_desc*desc,qcom_scm_res*res,
	const qcom_scm_test_transport*transport
){
	qcom_scm_smccc_args call={0};
	arm_smccc_res result={0};
	qcom_scm_legacy_command*command;
	qcom_scm_legacy_response*response;
	dma_addr_t command_dma=UINT64_MAX;
	uint8_t*arguments,*returns;
	unsigned count,index;
	size_t command_bytes,response_bytes,response_offset,return_offset,total;
	bool invalid_response;
	int context=0,r;
	if(unlikely(!dev))return EINVAL;
	if(unlikely(desc->svc>0x3fU||desc->cmd>0x3ffU||(desc->arginfo&~QCOM_SCM_ARGINFO_MASK)))return EINVAL;
	count=desc->arginfo&0xfU;
	if(count>QCOM_SCM_MAX_ARGS)return E2BIG;
	command_bytes=count*sizeof(uint32_t);
	response_bytes=QCOM_SCM_MAX_RETS*sizeof(uint32_t);
	total=sizeof(*command)+command_bytes+sizeof(*response)+response_bytes;
	if(transport){
		if(!transport->dma_alloc||!transport->dma_free||!transport->dma_sync)return EINVAL;
		r=transport->dma_alloc(transport->context,dev,total,(void**)&command,&command_dma);
		if(r)return r;
	}else command=dma_alloc_coherent(dev,total,&command_dma);
	if(!command)return transport?ENOMEM:(errno?:ENOMEM);
	if(command_dma>UINT32_MAX){
		r=ERANGE;
		goto out;
	}
	qcom_scm_put_le32(&command->length,(uint32_t)total);
	qcom_scm_put_le32(&command->buffer_offset,(uint32_t)sizeof(*command));
	qcom_scm_put_le32(&command->response_offset,(uint32_t)(sizeof(*command)+command_bytes));
	qcom_scm_put_le32(&command->id,QCOM_SCM_LEGACY_FNID(desc->svc,desc->cmd));
	arguments=command->buffer;
	for(index=0;index<count;index++)
		qcom_scm_put_le32(arguments+index*4U,(uint32_t)desc->args[index]);
	response_offset=sizeof(*command)+command_bytes;
	response=(qcom_scm_legacy_response*)((uint8_t*)command+response_offset);
	if(transport)transport->dma_sync(transport->context,dev,command_dma,total,DMA_BIDIRECTIONAL,false);
	else dma_sync_single_for_device(dev,command_dma,total,DMA_BIDIRECTIONAL);
	call.args[0]=1;
	call.args[1]=(uint64_t)(uintptr_t)&context;
	call.args[2]=command_dma;
	if((r=mutex_lock(&qcom_scm_call_lock))!=0)goto out;
	qcom_scm_legacy_invoke(&call,&result,transport);
	mutex_unlock(&qcom_scm_call_lock);
	if((int64_t)result.a0){
		r=qcom_scm_remap_error((int64_t)result.a0);
		goto out;
	}
	while(true){
		if(transport)transport->dma_sync(transport->context,dev,command_dma,total,DMA_FROM_DEVICE,true);
		else dma_sync_single_for_cpu(dev,command_dma,total,DMA_FROM_DEVICE);
		if(qcom_scm_get_le32(&response->complete))break;
		cpu_relax();
	}
	return_offset=qcom_scm_get_le32(&response->buffer_offset);
	invalid_response=response_offset>total||total-response_offset<sizeof(*response)+response_bytes||return_offset<sizeof(*response)||
		return_offset>total-response_offset-response_bytes;
	if(unlikely(invalid_response)){
		r=EPROTO;
		goto out;
	}
	returns=(uint8_t*)response+return_offset;
	if(res)for(index=0;index<QCOM_SCM_MAX_RETS;index++)
		res->result[index]=qcom_scm_get_le32(returns+index*4U);
	r=0;
out:
	if(transport)transport->dma_free(transport->context,dev,total,command,command_dma);
	else dma_free_coherent(dev,total,command,command_dma);
	return r;
}

int qcom_scm_legacy_call_with_transport(
	device*dev,const qcom_scm_desc*desc,qcom_scm_res*res,bool atomic,
	const qcom_scm_test_transport*transport
){
	if(unlikely(!desc))return EINVAL;
	if(transport&&!transport->smc)return EINVAL;
	if(atomic)
		return qcom_scm_legacy_atomic(desc,res,transport);
	return qcom_scm_legacy_normal(dev,desc,res,transport);
}

int qcom_scm_legacy_call(device*dev,const qcom_scm_desc*desc,qcom_scm_res*res,bool atomic){
	return qcom_scm_legacy_call_with_transport(dev,desc,res,atomic,NULL);
}
