// SPDX-License-Identifier: GPL-2.0-only
#include"../../drivers/soc/firmware/qcom-scm/scm-state.h"
#include"../../drivers/soc/firmware/qcom-scm/tzmem.h"
#include<kernel/tests/selftest.h>
#include<kernel/mm/memory.h>
#include<errno.h>
#include<limits.h>
#include<string.h>
#include<smccc.h>

#define QCOM_SCM_TEST_EBUSY_WAIT_MS    30U
#define QCOM_SCM_TEST_EBUSY_MAX_RETRIES 20U

typedef struct qcom_scm_test_fixture{
	device dev;
	qcom_scm_test_transport transport;
	uint8_t ext[QCOM_SCM_EXT_SLOT_SIZE];
	uint8_t legacy[256];
	uint8_t observed[256];
	uint8_t write_data[64];
	void*tz_area;
	uint64_t calls[16][8];
	uint64_t replies[16][4];
	dma_addr_t ext_dma,legacy_dma,freed_dma,tz_dma;
	size_t legacy_size,freed_size,tz_size,observed_size,observed_fixed_size,write_size;
	unsigned smc_count,reply_count,wait_count,sleep_count;
	unsigned ext_acquires,ext_releases,dma_allocs,dma_frees;
	unsigned tz_allocs,tz_frees,tz_bridge_creates,tz_bridge_deletes;
	unsigned sleep_values[QCOM_SCM_TEST_EBUSY_MAX_RETRIES];
	unsigned observed_dma_arg,observed_size_arg,write_dma_arg,write_size_arg;
	unsigned sync_device,sync_cpu,tz_syncs,tz_sync_cpu;
	uint32_t waited_context;
	unsigned slept_ms;
	uint32_t legacy_return_offset;
	int wait_error,ext_error,dma_error;
	bool legacy_reply;
	bool always_busy;
}qcom_scm_test_fixture;

static uint32_t qcom_scm_test_get_le32(const void*data){
	const uint8_t*p=data;
	return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}

static uint64_t qcom_scm_test_get_le64(const void*data){
	return qcom_scm_test_get_le32(data)|((uint64_t)qcom_scm_test_get_le32((const uint8_t*)data+4)<<32);
}

static void qcom_scm_test_put_le32(void*data,uint32_t value){
	uint8_t*p=data;
	p[0]=(uint8_t)value,p[1]=(uint8_t)(value>>8);
	p[2]=(uint8_t)(value>>16),p[3]=(uint8_t)(value>>24);
}

static void qcom_scm_test_legacy_reply(qcom_scm_test_fixture*test){
	qcom_scm_legacy_command*command=(void*)test->legacy;
	uint32_t offset=qcom_scm_test_get_le32(&command->response_offset);
	qcom_scm_legacy_response*response;
	uint32_t ret_offset=test->legacy_return_offset;
	if(offset>test->legacy_size||test->legacy_size-offset<sizeof(*response))return;
	response=(void*)(test->legacy+offset);
	qcom_scm_test_put_le32(&response->buffer_offset,ret_offset);
	qcom_scm_test_put_le32(&response->complete,1U);
	if(ret_offset>test->legacy_size-offset||
		test->legacy_size-offset-ret_offset<QCOM_SCM_MAX_RETS*sizeof(uint32_t))return;
	qcom_scm_test_put_le32((uint8_t*)response+ret_offset,0x11223344U);
	qcom_scm_test_put_le32((uint8_t*)response+ret_offset+4U,0x55667788U);
	qcom_scm_test_put_le32((uint8_t*)response+ret_offset+8U,0x99aabbccU);
}

static void*qcom_scm_test_dma_cpu(qcom_scm_test_fixture*test,dma_addr_t dma,size_t size){
	if(test->tz_area&&dma>=test->tz_dma&&dma-test->tz_dma<=test->tz_size&&
		size<=test->tz_size-(size_t)(dma-test->tz_dma))
		return (uint8_t*)test->tz_area+(size_t)(dma-test->tz_dma);
	if(dma==test->legacy_dma&&size<=test->legacy_size)return test->legacy;
	return NULL;
}

static void qcom_scm_test_smc(void*context,const uint64_t args[8],uint64_t result[4]){
	qcom_scm_test_fixture*test=context;
	unsigned index=test->smc_count++;
	memzero(result,sizeof(uint64_t)*4U);
	if(index<ARRAY_SIZE(test->calls))memcpy(test->calls[index],args,sizeof(test->calls[index]));
	if(index<test->reply_count)memcpy(result,test->replies[index],sizeof(test->replies[index]));
	else result[1]=0x1111U,result[2]=0x2222U,result[3]=0x3333U;
	if(test->always_busy)result[0]=QCOM_SCM_V2_EBUSY;
	if(test->observed_dma_arg<8U){
		dma_addr_t dma=args[test->observed_dma_arg];
		size_t size=test->observed_fixed_size?:args[test->observed_size_arg];
		void*data=qcom_scm_test_dma_cpu(test,dma,size);
		if(data&&size<=sizeof(test->observed))
			memcpy(test->observed,data,size),test->observed_size=size;
	}
	if(test->write_size&&test->write_dma_arg<8U){
		dma_addr_t dma=args[test->write_dma_arg];
		size_t size=test->write_size_arg<8U?args[test->write_size_arg]:test->write_size;
		void*data=qcom_scm_test_dma_cpu(test,dma,size);
		if(data&&size<=test->write_size)memcpy(data,test->write_data,size);
	}
	if(test->legacy_reply&&args[0]==1U&&args[2]==test->legacy_dma&&!result[0])
		qcom_scm_test_legacy_reply(test);
}

static int qcom_scm_test_wait(void*context,uint32_t wq_ctx){
	qcom_scm_test_fixture*test=context;
	test->wait_count++;
	test->waited_context=wq_ctx;
	return test->wait_error;
}

static void qcom_scm_test_sleep(void*context,unsigned milliseconds){
	qcom_scm_test_fixture*test=context;
	test->sleep_count++;
	test->slept_ms=milliseconds;
	if(test->sleep_count<=ARRAY_SIZE(test->sleep_values))
		test->sleep_values[test->sleep_count-1U]=milliseconds;
}

static int qcom_scm_test_ext_acquire(void*context,device*dev,void**cpu,dma_addr_t*dma){
	qcom_scm_test_fixture*test=context;
	(void)dev;
	test->ext_acquires++;
	if(test->ext_error)return test->ext_error;
	memzero(test->ext,sizeof(test->ext));
	*cpu=test->ext,*dma=test->ext_dma;
	return 0;
}

static void qcom_scm_test_ext_release(void*context,device*dev,void*cpu,dma_addr_t dma){
	qcom_scm_test_fixture*test=context;
	(void)dev;
	if(cpu==test->ext&&dma==test->ext_dma)test->ext_releases++;
}

static int qcom_scm_test_dma_alloc(
	void*context,device*dev,size_t size,void**cpu,dma_addr_t*dma
){
	qcom_scm_test_fixture*test=context;
	(void)dev;
	if(test->dma_error)return test->dma_error;
	if(size>sizeof(test->legacy))return E2BIG;
	memzero(test->legacy,sizeof(test->legacy));
	test->dma_allocs++,test->legacy_size=size;
	*cpu=test->legacy,*dma=test->legacy_dma;
	return 0;
}

static void qcom_scm_test_dma_free(
	void*context,device*dev,size_t size,void*cpu,dma_addr_t dma
){
	qcom_scm_test_fixture*test=context;
	(void)dev;
	if(cpu==test->legacy)test->dma_frees++;
	test->freed_size=size,test->freed_dma=dma;
}

static void qcom_scm_test_dma_sync(
	void*context,device*dev,dma_addr_t dma,size_t size,
	dma_direction direction,bool for_cpu
){
	qcom_scm_test_fixture*test=context;
	(void)dev;
	(void)size;
	if(dma>=test->tz_dma&&dma-test->tz_dma<test->tz_size){
		if(for_cpu&&direction==DMA_FROM_DEVICE)test->tz_sync_cpu++;
		else if(!for_cpu&&(direction==DMA_BIDIRECTIONAL||
			direction==DMA_TO_DEVICE))test->tz_syncs++;
	}
	if(for_cpu&&direction==DMA_FROM_DEVICE)test->sync_cpu++;
	else if(!for_cpu&&direction==DMA_BIDIRECTIONAL)test->sync_device++;
	else if(!for_cpu&&direction==DMA_TO_DEVICE)test->sync_device++;
}

static int qcom_scm_test_tz_alloc(
	void*context,device*dev,size_t size,void**cpu,dma_addr_t*dma
){
	qcom_scm_test_fixture*test=context;
	(void)dev;
	if(test->tz_area)return EBUSY;
	test->tz_area=mm_mem_alloc_align(PAGE_SIZE,size);
	if(!test->tz_area)return errno?:ENOMEM;
	test->tz_size=size,test->tz_dma=0x34567000U;
	test->tz_allocs++;
	*cpu=test->tz_area,*dma=test->tz_dma;
	return 0;
}

static int qcom_scm_test_tz_free(
	void*context,device*dev,size_t size,void*cpu,dma_addr_t dma
){
	qcom_scm_test_fixture*test=context;
	(void)dev;
	if(!test->tz_area||cpu!=test->tz_area||dma!=test->tz_dma||size!=test->tz_size)return EINVAL;
	mm_mem_free(test->tz_area);
	test->tz_area=NULL,test->tz_size=0;
	test->tz_frees++;
	return 0;
}

static int qcom_scm_test_tz_bridge_create(
	void*context,qcom_scm_state*scm,uint64_t address,size_t size,
	uint64_t*handle,bool*shared
){
	qcom_scm_test_fixture*test=context;
	(void)scm,(void)address,(void)size;
	test->tz_bridge_creates++;
	*handle=0x7000U+test->tz_bridge_creates,*shared=true;
	return 0;
}

static int qcom_scm_test_tz_bridge_delete(
	void*context,qcom_scm_state*scm,uint64_t handle
){
	qcom_scm_test_fixture*test=context;
	(void)scm,(void)handle;
	test->tz_bridge_deletes++;
	return 0;
}

static const qcom_tzmem_ops qcom_scm_test_tzmem_ops={
	.alloc=qcom_scm_test_tz_alloc,.free=qcom_scm_test_tz_free,
	.bridge_create=qcom_scm_test_tz_bridge_create,
	.bridge_delete=qcom_scm_test_tz_bridge_delete,
};

static qcom_scm_test_fixture*qcom_scm_test_fixture_new(void){
	qcom_scm_test_fixture*test=zalloc(sizeof(*test));
	if(!test)return NULL;
	test->ext_dma=0x12345000U;
	test->legacy_dma=0x23456000U;
	test->observed_dma_arg=UINT_MAX,test->observed_size_arg=UINT_MAX;
	test->write_dma_arg=UINT_MAX,test->write_size_arg=UINT_MAX;
	test->legacy_return_offset=sizeof(qcom_scm_legacy_response);
	test->transport=(qcom_scm_test_transport){
		.context=test,.smc=qcom_scm_test_smc,.wait=qcom_scm_test_wait,
		.sleep=qcom_scm_test_sleep,.ext_acquire=qcom_scm_test_ext_acquire,
		.ext_release=qcom_scm_test_ext_release,.dma_alloc=qcom_scm_test_dma_alloc,
		.dma_free=qcom_scm_test_dma_free,.dma_sync=qcom_scm_test_dma_sync,
	};
	return test;
}

static qcom_scm_desc qcom_scm_test_desc(unsigned count){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_MP,.cmd=QCOM_SCM_MP_IOMMU_SECURE_PTBL_INIT,
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	for(unsigned index=0;index<QCOM_SCM_MAX_ARGS;index++)
		desc.args[index]=0x100U+index;
	if(count==0)desc.arginfo=QCOM_SCM_ARGS(0);
	else if(count==4)desc.arginfo=QCOM_SCM_ARGS(4,QCOM_SCM_VAL,QCOM_SCM_RO,QCOM_SCM_RW,QCOM_SCM_BUFVAL);
	else desc.arginfo=QCOM_SCM_ARGS(10,QCOM_SCM_VAL,QCOM_SCM_RO,QCOM_SCM_RW,QCOM_SCM_BUFVAL,
		QCOM_SCM_VAL,QCOM_SCM_RO,QCOM_SCM_RW,QCOM_SCM_BUFVAL,QCOM_SCM_VAL,QCOM_SCM_RO);
	return desc;
}

static uint64_t qcom_scm_test_smc_id(
	bool atomic,qcom_scm_convention convention,uint32_t owner,uint32_t service,uint32_t command
){
	return ARM_SMCCC_CALL_VAL(atomic?ARM_SMCCC_FAST_CALL:ARM_SMCCC_STD_CALL,
		convention==QCOM_SCM_CONVENTION_ARM_32?ARM_SMCCC_SMC_32:ARM_SMCCC_SMC_64,
		owner,QCOM_SCM_SMC_FNID(service,command));
}

static __attribute__((noinline)) int qcom_scm_test_smc_packing(void){
	qcom_scm_test_fixture*test=qcom_scm_test_fixture_new();
	qcom_scm_desc desc=qcom_scm_test_desc(0);
	qcom_scm_res res={0};
	int r=EIO;
	if(!test)return ENOMEM;
	if(qcom_scm_smc_call_with_transport(&test->dev,&desc,QCOM_SCM_CONVENTION_ARM_64,
		&res,true,&test->transport)||test->smc_count!=1U||
		desc.svc!=QCOM_SCM_SVC_MP||desc.cmd!=QCOM_SCM_MP_IOMMU_SECURE_PTBL_INIT||
		test->calls[0][0]!=qcom_scm_test_smc_id(true,QCOM_SCM_CONVENTION_ARM_64,
		desc.owner,desc.svc,desc.cmd)||test->calls[0][1]!=desc.arginfo||
		res.result[0]!=0x1111U||res.result[1]!=0x2222U||res.result[2]!=0x3333U)goto out;
	desc=qcom_scm_test_desc(4);
	if(qcom_scm_smc_call_with_transport(&test->dev,&desc,QCOM_SCM_CONVENTION_ARM_64,
		&res,false,&test->transport)||test->smc_count!=2U||
		test->calls[1][0]!=qcom_scm_test_smc_id(false,QCOM_SCM_CONVENTION_ARM_64,
		desc.owner,desc.svc,desc.cmd)||test->calls[1][1]!=desc.arginfo||
		test->calls[1][2]!=desc.args[0]||test->calls[1][3]!=desc.args[1]||
		test->calls[1][4]!=desc.args[2]||test->calls[1][5]!=desc.args[3])goto out;
	desc=qcom_scm_test_desc(10);
	if(qcom_scm_smc_call_with_transport(&test->dev,&desc,QCOM_SCM_CONVENTION_ARM_64,
		&res,false,&test->transport)||test->smc_count!=3U||
		test->calls[2][0]!=qcom_scm_test_smc_id(false,QCOM_SCM_CONVENTION_ARM_64,
		desc.owner,desc.svc,desc.cmd)||test->calls[2][1]!=desc.arginfo||
		test->calls[2][2]!=desc.args[0]||test->calls[2][3]!=desc.args[1]||
		test->calls[2][4]!=desc.args[2]||test->calls[2][5]!=test->ext_dma)goto out;
	for(unsigned index=0;index<QCOM_SCM_MAX_ARGS-3U;index++)
		if(qcom_scm_test_get_le64(test->ext+index*8U)!=desc.args[index+3U])goto out;
	if(test->ext_acquires!=1U||test->ext_releases!=1U||test->sync_device!=1U)goto out;
	test->ext_dma=(dma_addr_t)UINT32_MAX+1U;
	if(qcom_scm_smc_call_with_transport(&test->dev,&desc,QCOM_SCM_CONVENTION_ARM_32,
		&res,false,&test->transport)!=ERANGE||test->smc_count!=3U||
		test->ext_acquires!=2U||test->ext_releases!=2U)goto out;
	test->ext_dma=0x3000U;
	if(qcom_scm_smc_call_with_transport(&test->dev,&desc,QCOM_SCM_CONVENTION_ARM_32,
		&res,false,&test->transport)||test->smc_count!=4U||
	test->calls[3][0]!=qcom_scm_test_smc_id(false,QCOM_SCM_CONVENTION_ARM_32,
		desc.owner,desc.svc,desc.cmd)||test->calls[3][5]!=test->ext_dma)goto out;
	for(unsigned index=0;index<QCOM_SCM_MAX_ARGS-3U;index++)
		if(qcom_scm_test_get_le32(test->ext+index*4U)!=desc.args[index+3U])goto out;
	r=0;
out:
	free(test);
	return r;
}

static __attribute__((noinline)) int qcom_scm_test_waitq_transport(void){
	qcom_scm_test_fixture*test=qcom_scm_test_fixture_new();
	qcom_scm_desc desc=qcom_scm_test_desc(0);
	qcom_scm_res res={0};
	uint32_t context,flags,pending;
	int r=EIO;
	if(!test)return ENOMEM;
	test->reply_count=4;
	test->replies[0][0]=QCOM_SCM_INTERRUPTED;
	test->replies[1][0]=QCOM_SCM_WAITQ_SLEEP;
	test->replies[1][1]=7U,test->replies[1][2]=0x12345678U;
	test->replies[2][0]=QCOM_SCM_V2_EBUSY;
	test->replies[3][1]=0xaaaaU,test->replies[3][2]=0xbbbbU,test->replies[3][3]=0xccccU;
	{
		int first_result=qcom_scm_smc_call_with_transport(&test->dev,&desc,
			QCOM_SCM_CONVENTION_ARM_64,&res,false,&test->transport);
		if(first_result||test->smc_count!=4U||test->wait_count!=1U||
			test->waited_context!=7U||test->sleep_count!=1U||test->slept_ms!=30U||
			test->calls[1][0]!=QCOM_SCM_INTERRUPTED||
			test->calls[2][0]!=ARM_SMCCC_CALL_VAL(ARM_SMCCC_STD_CALL,ARM_SMCCC_SMC_64,
			ARM_SMCCC_OWNER_SIP,QCOM_SCM_SMC_FNID(QCOM_SCM_SVC_WAITQ,QCOM_SCM_WAITQ_RESUME))||
			test->calls[2][1]!=QCOM_SCM_ARGS(1)||test->calls[2][2]!=0x12345678U||
			test->calls[3][0]!=test->calls[0][0]||res.result[0]!=0xaaaaU||
			res.result[1]!=0xbbbbU||res.result[2]!=0xccccU){
			goto out;
		}
	}
	memzero(test->replies,sizeof(test->replies));
	test->smc_count=0,test->sleep_count=0,test->slept_ms=0,test->always_busy=true;
	{
		int busy_result=qcom_scm_smc_call_with_transport(&test->dev,&desc,
			QCOM_SCM_CONVENTION_ARM_64,&res,false,&test->transport);
		if(busy_result!=EBUSY||test->smc_count!=QCOM_SCM_TEST_EBUSY_MAX_RETRIES+1U||
			test->sleep_count!=QCOM_SCM_TEST_EBUSY_MAX_RETRIES||test->slept_ms!=1000U){
			goto out;
		}
	}
	for(unsigned index=0;index<QCOM_SCM_TEST_EBUSY_MAX_RETRIES;index++){
		unsigned expected=index<6U?QCOM_SCM_TEST_EBUSY_WAIT_MS<<index:1000U;
		if(test->sleep_values[index]!=expected)goto out;
	}
	test->always_busy=false;
	memzero(test->replies,sizeof(test->replies));
	test->smc_count=0,test->sleep_count=0,test->slept_ms=0,test->reply_count=1;
	test->replies[0][0]=QCOM_SCM_WAITQ_SLEEP;
	if(qcom_scm_smc_call_with_transport(&test->dev,&desc,QCOM_SCM_CONVENTION_ARM_64,
		&res,true,&test->transport)!=EINVAL||test->smc_count!=1U||
		test->wait_count!=1U||test->sleep_count!=0U)goto out;
	test->smc_count=0,test->reply_count=1;
	test->replies[0][0]=0,test->replies[0][1]=3U;
	test->replies[0][2]=1U,test->replies[0][3]=2U;
	if(qcom_scm_smc_get_waitq_with_transport(&context,&flags,&pending,
		&test->transport)||context!=3U||flags!=1U||pending!=2U||
		test->calls[0][0]!=ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_64,
		ARM_SMCCC_OWNER_SIP,QCOM_SCM_SMC_FNID(QCOM_SCM_SVC_WAITQ,QCOM_SCM_WAITQ_GET_WQ_CTX)))goto out;
	if(qcom_scm_smc_get_waitq_with_transport(NULL,&flags,&pending,&test->transport)!=EINVAL)goto out;
	r=0;
out:
	free(test);
	return r;
}

static __attribute__((noinline)) int qcom_scm_test_legacy_transport(void){
	qcom_scm_test_fixture*test=qcom_scm_test_fixture_new();
	qcom_scm_desc desc=qcom_scm_test_desc(4);
	qcom_scm_res res={0};
	qcom_scm_legacy_command*command;
	uint8_t*args;
	size_t response_offset,total;
	int r=EIO;
	if(!test)return ENOMEM;
	test->legacy_reply=true;
	if(qcom_scm_legacy_call_with_transport(&test->dev,&desc,&res,false,
		&test->transport)||test->smc_count!=1U||test->dma_allocs!=1U||
		test->dma_frees!=1U||test->sync_device!=1U||test->sync_cpu!=1U||
		test->freed_dma!=test->legacy_dma)goto out;
	command=(void*)test->legacy;
	response_offset=sizeof(*command)+4U*sizeof(uint32_t);
	total=sizeof(*command)+4U*sizeof(uint32_t)+sizeof(qcom_scm_legacy_response)+
		QCOM_SCM_MAX_RETS*sizeof(uint32_t);
	args=command->buffer;
	if(qcom_scm_test_get_le32(&command->length)!=total||
		qcom_scm_test_get_le32(&command->buffer_offset)!=sizeof(*command)||
		qcom_scm_test_get_le32(&command->response_offset)!=response_offset||
		qcom_scm_test_get_le32(&command->id)!=QCOM_SCM_LEGACY_FNID(desc.svc,desc.cmd))goto out;
	for(unsigned index=0;index<4U;index++)
		if(qcom_scm_test_get_le32(args+index*4U)!=(uint32_t)desc.args[index])goto out;
	if(res.result[0]!=0x11223344U||res.result[1]!=0x55667788U||res.result[2]!=0x99aabbccU)goto out;
	desc.svc=0x40U;
	if(qcom_scm_legacy_call_with_transport(&test->dev,&desc,&res,false,&test->transport)!=EINVAL||
		test->dma_allocs!=1U)goto out;
	desc=qcom_scm_test_desc(4);
	desc.arginfo=QCOM_SCM_ARGS(11);
	if(qcom_scm_legacy_call_with_transport(&test->dev,&desc,&res,false,&test->transport)!=E2BIG||
		test->dma_allocs!=1U)goto out;
	desc=qcom_scm_test_desc(4);
	test->legacy_dma=(dma_addr_t)UINT32_MAX+1U;
	if(qcom_scm_legacy_call_with_transport(&test->dev,&desc,&res,false,
		&test->transport)!=ERANGE||test->smc_count!=1U||test->dma_frees!=2U)goto out;
	test->legacy_dma=0x34567000U,test->legacy_return_offset=UINT32_MAX;
	if(qcom_scm_legacy_call_with_transport(&test->dev,&desc,&res,false,
		&test->transport)!=EPROTO||test->smc_count!=2U||test->dma_frees!=3U)goto out;
	test->legacy_return_offset=sizeof(qcom_scm_legacy_response);
	memzero(test->replies,sizeof(test->replies));
	test->smc_count=0,test->reply_count=1U,test->replies[0][0]=QCOM_SCM_ERROR;
	if(qcom_scm_legacy_call_with_transport(&test->dev,&desc,&res,false,
		&test->transport)!=EIO||test->smc_count!=1U||test->dma_frees!=4U)goto out;
	test->smc_count=0,test->reply_count=0,test->legacy_reply=false;
	desc.arginfo=QCOM_SCM_ARGS(5,QCOM_SCM_VAL,QCOM_SCM_VAL,QCOM_SCM_VAL,QCOM_SCM_VAL,QCOM_SCM_VAL);
	if(qcom_scm_legacy_call_with_transport(&test->dev,&desc,&res,true,
		&test->transport)||test->smc_count!=1U||test->dma_allocs!=4U||
		test->calls[0][0]!=((QCOM_SCM_LEGACY_FNID(desc.svc,desc.cmd)<<12)|
		(0x2U<<8)|BIT(5)|5U)||test->calls[0][2]!=desc.args[0]||
		test->calls[0][6]!=desc.args[4])goto out;
	desc.arginfo=QCOM_SCM_ARGS(6,QCOM_SCM_VAL,QCOM_SCM_VAL,QCOM_SCM_VAL,
		QCOM_SCM_VAL,QCOM_SCM_VAL,QCOM_SCM_VAL);
	if(qcom_scm_legacy_call_with_transport(&test->dev,&desc,&res,true,
		&test->transport)!=E2BIG)goto out;
	r=0;
out:
	free(test);
	return r;
}

static __attribute__((noinline)) int qcom_scm_test_convention(void){
#if defined(__aarch64__)
	_Alignas(8) uint64_t storage[128];
	fdt tree=storage;
#endif
	qcom_scm_test_fixture*test=qcom_scm_test_fixture_new();
	qcom_scm_state scm={0};
	const char*failure=NULL;
	int r=EIO;
	if(!test)return ENOMEM;
	scm.dev=&test->dev;
#if defined(__aarch64__)
	test->reply_count=2U,test->replies[0][1]=1U;
	if(qcom_scm_probe_convention_with_transport(&scm,&test->transport)||
		scm.convention!=QCOM_SCM_CONVENTION_ARM_64||test->smc_count!=1U||
		test->calls[0][0]!=qcom_scm_test_smc_id(true,QCOM_SCM_CONVENTION_ARM_64,
		ARM_SMCCC_OWNER_SIP,QCOM_SCM_SVC_INFO,QCOM_SCM_INFO_IS_CALL_AVAIL)){
		failure="ARM64 availability";
		goto out;
	}
	memzero(test->calls,sizeof(test->calls)),memzero(test->replies,sizeof(test->replies));
	test->smc_count=0,test->replies[1][1]=1U;
	if(qcom_scm_probe_convention_with_transport(&scm,&test->transport)||
		scm.convention!=QCOM_SCM_CONVENTION_ARM_32||test->smc_count!=2U||
		test->calls[0][0]!=qcom_scm_test_smc_id(true,QCOM_SCM_CONVENTION_ARM_64,
		ARM_SMCCC_OWNER_SIP,QCOM_SCM_SVC_INFO,QCOM_SCM_INFO_IS_CALL_AVAIL)||
		test->calls[1][0]!=qcom_scm_test_smc_id(true,QCOM_SCM_CONVENTION_ARM_32,
		ARM_SMCCC_OWNER_SIP,QCOM_SCM_SVC_INFO,QCOM_SCM_INFO_IS_CALL_AVAIL)){
		failure="ARM32 fallback";
		goto out;
	}
	memzero(test->calls,sizeof(test->calls)),memzero(test->replies,sizeof(test->replies));
	test->smc_count=0;
	if(qcom_scm_probe_convention_with_transport(&scm,&test->transport)||
		scm.convention!=QCOM_SCM_CONVENTION_LEGACY||test->smc_count!=2U){
		failure="legacy fallback";
		goto out;
	}
	if(fdt_create_empty_tree(tree,sizeof(storage))||
		fdt_setprop_string(tree,0,"compatible","qcom,scm-sc7180")){
		failure="SC7180 fixture";
		goto out;
	}
	test->dev.of=(of_node){.fdt=&tree,.node=0};
	memzero(test->calls,sizeof(test->calls)),memzero(test->replies,sizeof(test->replies));
	test->smc_count=0;
	if(qcom_scm_probe_convention_with_transport(&scm,&test->transport)||
		scm.convention!=QCOM_SCM_CONVENTION_ARM_64||test->smc_count!=2U){
		failure="SC7180 convention exception";
		goto out;
	}
#else
	test->reply_count=1U,test->replies[0][1]=1U;
	if(qcom_scm_probe_convention_with_transport(&scm,&test->transport)||
		scm.convention!=QCOM_SCM_CONVENTION_ARM_32||test->smc_count!=1U){
		failure="ARM32-only build";
		goto out;
	}
#endif
	memzero(test->calls,sizeof(test->calls)),memzero(test->replies,sizeof(test->replies));
	test->smc_count=0,test->reply_count=1U,test->replies[0][1]=1U;
	scm.convention=QCOM_SCM_CONVENTION_ARM_32;
	qcom_scm_desc desc=qcom_scm_test_desc(0);
	if(qcom_scm_call_state_with_transport(&scm,&desc,NULL,true,false,&test->transport)||
		test->calls[0][0]!=qcom_scm_test_smc_id(true,QCOM_SCM_CONVENTION_ARM_32,
		desc.owner,desc.svc,desc.cmd)){
		failure="ARM32 call dispatch";
		goto out;
	}
	memzero(test->calls,sizeof(test->calls));
	test->smc_count=0;
	desc=(qcom_scm_desc){
		.svc=QCOM_SCM_SVC_MP,.cmd=QCOM_SCM_MP_IOMMU_SECURE_PTBL_SIZE,
		.arginfo=QCOM_SCM_ARGS(1,QCOM_SCM_VAL),.args={0x55U},
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	scm.convention=QCOM_SCM_CONVENTION_ARM_64;
	qcom_scm_res result={0};
	if(qcom_scm_call_state_with_transport(&scm,&desc,&result,true,false,&test->transport)||
		test->calls[0][0]!=qcom_scm_test_smc_id(true,QCOM_SCM_CONVENTION_ARM_64,
		desc.owner,desc.svc,desc.cmd)||test->calls[0][1]!=desc.arginfo||
		test->calls[0][2]!=0x55U||result.result[0]!=1U){
		failure="secure page-table size query";
		goto out;
	}
	memzero(test->calls,sizeof(test->calls));
	test->smc_count=0;
	test->legacy_reply=true,test->legacy_return_offset=sizeof(qcom_scm_legacy_response);
	scm.convention=QCOM_SCM_CONVENTION_LEGACY;
	if(qcom_scm_call_state_with_transport(&scm,&desc,NULL,false,false,&test->transport)||
		test->calls[0][0]!=1U||test->dma_allocs!=1U||test->dma_frees!=1U){
		failure="legacy call dispatch";
		goto out;
	}
	test->smc_count=0,test->reply_count=1U,test->replies[0][1]=1U;
	scm.convention=QCOM_SCM_CONVENTION_ARM_64;
	if(!qcom_scm_is_call_available_state_with_transport(
		&scm,QCOM_SCM_SVC_MP,QCOM_SCM_MP_SHM_BRIDGE_ENABLE,&test->transport)||
		test->calls[0][0]!=qcom_scm_test_smc_id(false,QCOM_SCM_CONVENTION_ARM_64,
		ARM_SMCCC_OWNER_SIP,QCOM_SCM_SVC_INFO,QCOM_SCM_INFO_IS_CALL_AVAIL)||
		test->calls[0][2]!=(QCOM_SCM_SMC_FNID(QCOM_SCM_SVC_MP,QCOM_SCM_MP_SHM_BRIDGE_ENABLE)|
		((uint64_t)ARM_SMCCC_OWNER_SIP<<ARM_SMCCC_OWNER_SHIFT))){
		failure="availability query encoding";
		goto out;
	}
	r=0;
out:
	if(failure)log_error("SCM convention test failed: %s",failure);
	free(test);
	return r;
}

static __attribute__((noinline)) int qcom_scm_test_bridge_policy(void){
	_Alignas(8) uint64_t storage[128];
	fdt tree=storage;
	const uint64_t address=0x12345000U;
	const size_t size=2U*PAGE_SIZE;
	uint64_t pfn,ipfn,flags,vmids;
	if(qcom_scm_shm_bridge_enable_result(false,0,0)!=ENOTSUP||
		qcom_scm_shm_bridge_enable_result(true,EIO,0)!=EIO||
		qcom_scm_shm_bridge_enable_result(true,0,4U)!=ENOTSUP||
		qcom_scm_shm_bridge_enable_result(true,0,0)!=0||
		qcom_scm_shm_bridge_enable_result(true,0,1U)!=EIO)return EIO;
	if(qcom_scm_shm_bridge_encode(address,size,0x18U,&pfn,&ipfn,&flags,&vmids)||
		pfn!=(address|QCOM_SCM_PERM_RW)||ipfn!=(address|QCOM_SCM_PERM_RW)||
		flags!=(size|BIT(QCOM_SCM_SHM_NUM_VM_SHIFT))||vmids!=0x18U)return EIO;
	if(qcom_scm_shm_bridge_encode(address,size,QCOM_SCM_VMID_SELF_OWNER,
		&pfn,&ipfn,&flags,&vmids)||pfn!=(address|QCOM_SCM_PERM_RW)||
		ipfn!=(address|QCOM_SCM_PERM_RW)||
		flags!=(size|QCOM_SCM_SHM_SELF_OWNER|
		(QCOM_SCM_PERM_RW<<QCOM_SCM_SHM_SELF_OWNER_PERM_SHIFT))||vmids)return EIO;
	if(qcom_scm_shm_bridge_encode(address,size-1U,0x18U,&pfn,&ipfn,&flags,&vmids)!=EINVAL)return EIO;
	if(fdt_create_empty_tree(tree,sizeof(storage)))return EIO;
	static const char*const blocked[]={
		"qcom,sc7180","qcom,sc8180x","qcom,sdm670","qcom,sdm845","qcom,sm7150","qcom,sm8150",
	};
	for(unsigned index=0;index<ARRAY_SIZE(blocked);index++){
		if(fdt_setprop_string(tree,0,"compatible",blocked[index])||
			!qcom_scm_shm_bridge_blacklisted_tree(tree))return EIO;
	}
	if(fdt_setprop_string(tree,0,"compatible","qcom,sm8550")||
		qcom_scm_shm_bridge_blacklisted_tree(tree))return EIO;
	return 0;
}

static int qcom_scm_test_tzmem_setup(
	qcom_scm_test_fixture*test,qcom_tzmem_pool**pool,qcom_scm_state**scm
){
	static const qcom_tzmem_pool_config config={
		.initial_size=4U*PAGE_SIZE,
		.policy=QCOM_TZMEM_POLICY_STATIC,
	};
	int r=qcom_tzmem_test_pool_create(
		&test->dev,&config,&qcom_scm_test_tzmem_ops,test,pool
	);
	if(r||!*pool)return r?:ENOMEM;
	*scm=qcom_tzmem_test_pool_state(*pool);
	if(!*scm)return EIO;
	spinlock_init(&(*scm)->tzmem_lock);
	(*scm)->convention=QCOM_SCM_CONVENTION_ARM_64;
	(*scm)->tzmem_pool=*pool;
	(*scm)->shm_bridge_enabled=true;
	(*scm)->shm_bridge_vmid=QCOM_SCM_VMID_HLOS;
	return 0;
}

static bool qcom_scm_test_tzmem_zero(const qcom_scm_test_fixture*test){
	const uint8_t*area=test->tz_area;
	if(!area||test->tz_size<PAGE_SIZE)return false;
	for(size_t index=0;index<PAGE_SIZE;index++)if(area[index])return false;
	return true;
}

static bool qcom_scm_test_tzmem_page_zero(
	const qcom_scm_test_fixture*test,dma_addr_t dma
){
	const uint8_t*page=qcom_scm_test_dma_cpu((qcom_scm_test_fixture*)test,dma,PAGE_SIZE);
	if(!page)return false;
	for(size_t index=0;index<PAGE_SIZE;index++)if(page[index])return false;
	return true;
}

static __attribute__((noinline)) int qcom_scm_test_shared_payloads(void){
	qcom_scm_test_fixture*test=qcom_scm_test_fixture_new();
	qcom_tzmem_pool*pool=NULL;
	qcom_scm_state*scm=NULL;
	qcom_scm_vmperm destination={QCOM_SCM_VMID_WLAN,QCOM_SCM_PERM_RW};
	uint64_t owners=BIT(QCOM_SCM_VMID_HLOS);
	uint8_t input[100],output[32];
	const char*failure="TZ pool setup";
	int call_r;
	int r=EIO;
	if(!test)return ENOMEM;
	if(qcom_scm_test_tzmem_setup(test,&pool,&scm))goto out;
	test->reply_count=ARRAY_SIZE(test->replies);
	for(unsigned index=0;index<test->reply_count;index++){
		memzero(test->replies[index],sizeof(test->replies[index]));
	}
	test->observed_dma_arg=4U,test->observed_fixed_size=192U;
	call_r=qcom_scm_assign_mem_state_with_transport(
		scm,0x89000000U,PAGE_SIZE,&owners,&destination,1U,&test->transport
	);
	failure="assign_mem call";
	if(call_r)goto out;
	failure="assign_mem descriptor and pool reuse";
	if(owners!=BIT(QCOM_SCM_VMID_WLAN)||test->smc_count!=1U||
		test->tz_syncs!=1U||test->tz_sync_cpu||
		test->calls[0][2]!=test->calls[0][4]+64U||test->calls[0][3]!=sizeof(uint64_t)*2U||
		test->calls[0][5]!=test->ext_dma||
		qcom_scm_test_get_le64(test->ext)!=sizeof(uint32_t)||
		qcom_scm_test_get_le64(test->ext+8U)!=test->calls[0][4]+128U||
		qcom_scm_test_get_le64(test->ext+16U)!=sizeof(uint64_t)*3U||
		test->observed_size!=192U||
		test->tz_bridge_creates!=1U||test->ext_acquires!=1U||test->ext_releases!=1U||
		qcom_scm_test_get_le32(test->observed)!=QCOM_SCM_VMID_HLOS||
		qcom_scm_test_get_le64(test->observed+64U)!=0x89000000U||
		qcom_scm_test_get_le32(test->observed+128U)!=QCOM_SCM_VMID_WLAN||
		!qcom_scm_test_tzmem_page_zero(test,test->calls[0][4])){
		log_error("assign_mem descriptor check failed");
		goto out;
	}
	memset(input, 0x20, sizeof(input));
	memset(test->write_data, 0xa0, sizeof(output));
	test->smc_count=0,test->observed_dma_arg=UINT_MAX;
	memset(output,0xa5,sizeof(output));
	failure="ICE derive rejects malformed input before SCM";
	if(qcom_scm_derive_sw_secret_state_with_transport(scm,input,sizeof(input)-1,
		output,sizeof(output),&test->transport)!=EINVAL||test->smc_count||
		memcmp(output,(uint8_t[32]){0},sizeof(output)))goto out;
	test->write_dma_arg=4U,test->write_size_arg=5U,test->write_size=sizeof(output);
	call_r=qcom_scm_derive_sw_secret_state_with_transport(
		scm,input,sizeof(input),
		output,sizeof(output),&test->transport
	);
	failure="ICE transform call";
	if(call_r)goto out;
	failure="ICE transform output and clear";
	if(test->smc_count!=1U||test->tz_syncs!=3U||test->tz_sync_cpu!=1U||
		memcmp(output,test->write_data,sizeof(output))||
		test->tz_bridge_creates!=1U||
		!qcom_scm_test_tzmem_page_zero(test,test->calls[0][2]))goto out;
	r=0;
	failure=NULL;
out:
	if(failure)log_error("SCM shared payload test failed at %s",failure);
	if(pool){
		int cleanup=qcom_tzmem_test_pool_destroy(pool);
		if(cleanup&&!r){
			r=cleanup;
			log_error("SCM shared payload pool cleanup failed: %s",strerror(cleanup));
		}
	}
	if(test->tz_bridge_creates!=1U||test->tz_bridge_deletes!=1U||
		test->tz_allocs!=1U||test->tz_frees!=1U){
		log_error("SCM shared payload pool counters: areas=%u/%u bridges=%u/%u",
			test->tz_allocs,test->tz_frees,test->tz_bridge_creates,
			test->tz_bridge_deletes);
		r=EIO;
	}
	free(test);
	return r;
}

static __attribute__((noinline)) int qcom_scm_test_pas_ownership(void){
	static const uint8_t metadata[]={0x51U,0x32U,0x91U,0x7aU,0x6cU,0x19U,0x40U,0xe3U};
	qcom_scm_test_fixture*test=qcom_scm_test_fixture_new();
	qcom_tzmem_pool*pool=NULL;
	qcom_scm_state*scm=NULL;
	qcom_scm_pas_context context={0};
	unsigned bridge_creates;
	int r=EIO;
	if(!test)return ENOMEM;
	if(qcom_scm_test_tzmem_setup(test,&pool,&scm))goto out;
	test->reply_count=ARRAY_SIZE(test->replies);
	for(unsigned index=0;index<test->reply_count;index++){
		memzero(test->replies[index],sizeof(test->replies[index]));
	}
	bridge_creates=test->tz_bridge_creates;
	test->observed_dma_arg=3U,test->observed_fixed_size=sizeof(metadata);
	if(qcom_scm_pas_init_image_state_with_transport(
		scm,13U,metadata,sizeof(metadata),NULL,&test->transport
	)||test->smc_count!=1U||test->calls[0][3]!=test->legacy_dma||
		test->dma_allocs!=1U||test->dma_frees!=1U||
		test->tz_bridge_creates!=bridge_creates)goto out;
	if(qcom_scm_pas_context_init(&context,&test->dev,13U,0x89000000U,PAGE_SIZE))goto out;
	context.use_tzmem=true;
	test->smc_count=0,test->observed_size=0;
	if(qcom_scm_pas_init_image_state_with_transport(
		scm,13U,metadata,sizeof(metadata),&context,&test->transport
	)||test->smc_count!=1U||!context.metadata_tzmem||
		context.metadata_pool!=pool||context.metadata_dma!=test->tz_dma||
		test->observed_size!=sizeof(metadata)||
		memcmp(test->observed,metadata,sizeof(metadata))||
		test->tz_bridge_creates!=bridge_creates)goto out;
	if(qcom_scm_pas_metadata_release_state_with_transport(
		&context,scm,&test->transport
	)||context.metadata||!qcom_scm_test_tzmem_zero(test))goto out;
	context.use_shm_bridge=true;
	test->smc_count=0,test->reply_count=3U;
	memzero(test->replies,sizeof(test->replies));
	test->replies[0][2]=0x9876U;
	test->replies[2][0]=QCOM_SCM_ERROR;
	if(qcom_scm_pas_prepare_and_auth_reset_state_with_transport(
		scm,&context,&test->transport
	)!=EIO||test->smc_count!=3U||!context.firmware_bridged||
		context.firmware_bridge!=0x9876U||context.firmware_bridge_result)goto out;
	test->smc_count=0,test->reply_count=1U;
	memzero(test->replies,sizeof(test->replies));
	if(qcom_scm_pas_prepare_and_auth_reset_state_with_transport(
		scm,&context,&test->transport
	)||test->smc_count!=1U||context.firmware_bridged||
		test->calls[0][0]!=qcom_scm_test_smc_id(false,QCOM_SCM_CONVENTION_ARM_64,
		ARM_SMCCC_OWNER_SIP,QCOM_SCM_SVC_MP,QCOM_SCM_MP_SHM_BRIDGE_DELETE))goto out;
	qcom_scm_pas_context_cleanup(&context);
	r=0;
	out:
	if(context.metadata)
		(void)qcom_scm_pas_metadata_release_state_with_transport(
			&context,scm,&test->transport
		);
	if(context.firmware_bridged)
		(void)qcom_scm_pas_prepare_and_auth_reset_state_with_transport(
			scm,&context,&test->transport
		);
	if(pool){
		int cleanup=qcom_tzmem_test_pool_destroy(pool);
		if(cleanup&&!r)r=cleanup;
	}
	if(test->tz_bridge_creates!=1U||test->tz_bridge_deletes!=1U||
		test->tz_allocs!=1U||test->tz_frees!=1U)r=EIO;
	free(test);
	return r;
}

static __attribute__((noinline)) int qcom_scm_test_waitq_completion(void){
	qcom_scm_state scm={0};
	completion queue[2];
	if(qcom_scm_wait_for_wq_completion_state(NULL,0)!=ENOTSUP)return EIO;
	scm.waitq=queue,scm.waitq_count=ARRAY_SIZE(queue),scm.irq_registered=true;
	for(unsigned index=0;index<ARRAY_SIZE(queue);index++)completion_init(&queue[index],"scm-test-waitq");
	complete(&queue[1]);
	if(qcom_scm_wait_for_wq_completion_state(&scm,1U)||
		qcom_scm_wait_for_wq_completion_state(&scm,2U)!=EINVAL)return EIO;
	scm.irq_registered=false;
	return qcom_scm_wait_for_wq_completion_state(&scm,0U)==ENOTSUP?0:EIO;
}

static __attribute__((noinline)) int qcom_scm_test_video_var(void){
	const uint64_t id=qcom_scm_test_smc_id(false,QCOM_SCM_CONVENTION_ARM_64,ARM_SMCCC_OWNER_SIP,QCOM_SCM_SVC_MP,QCOM_SCM_MP_VIDEO_VAR);
	qcom_scm_test_fixture*test=qcom_scm_test_fixture_new();
	qcom_scm_state scm={.convention=QCOM_SCM_CONVENTION_ARM_64};
	int r=EIO,status;
	if(!test)return ENOMEM;
	scm.dev=&test->dev;
	test->reply_count=3;
	test->replies[1][1]=(uint64_t)(int64_t)QCOM_SCM_EINVAL_ARG;
	test->replies[2][0]=(uint64_t)(int64_t)QCOM_SCM_EINVAL_ADDR;
	/* The four windows go out as plain values in the order the secure world takes them. */
	if(qcom_scm_mem_protect_video_var_state_with_transport(&scm,0,0x25800000U,0x01000000U,0x24800000U,&test->transport)||
		test->smc_count!=1U||test->calls[0][0]!=id||test->calls[0][1]!=QCOM_SCM_ARGS(4)||test->calls[0][2]!=0||
		test->calls[0][3]!=0x25800000U||test->calls[0][4]!=0x01000000U||test->calls[0][5]!=0x24800000U||test->calls[0][6])goto out;
	/* A refusal in the result word is the call's status, not a transport failure. */
	status=qcom_scm_mem_protect_video_var_state_with_transport(&scm,0,0x70800000U,0x01000000U,0x24800000U,&test->transport);
	if(!status||status!=qcom_scm_result_status((uint64_t)(int64_t)QCOM_SCM_EINVAL_ARG)||test->smc_count!=2U||
		test->calls[1][3]!=0x70800000U)goto out;
	if(!qcom_scm_mem_protect_video_var_state_with_transport(&scm,0,0x25800000U,0x01000000U,0x24800000U,&test->transport)||
		test->smc_count!=3U)goto out;
	/* A window that wraps the 32-bit device address space never reaches the secure world. */
	if(qcom_scm_mem_protect_video_var_state_with_transport(&scm,0xff000000U,0x02000000U,0,0,&test->transport)!=EINVAL||
		qcom_scm_mem_protect_video_var_state_with_transport(&scm,0,0x1000U,0xfffff000U,0x2000U,&test->transport)!=EINVAL||
		test->smc_count!=3U)goto out;
	r=0;
out:
	free(test);
	return r;
}

/*
 * qcom_scm.handoff_release: the stop deletes the pool's SHM bridges and frees
 * the wait queue (case 0); a retained TZ context keeps everything (case 1);
 * a call parked on a TZ wait queue refuses the stop (case 2).
 */
static __attribute__((noinline)) int qcom_scm_test_handoff_release(void){
	for(unsigned c=0;c<3U;c++){
		qcom_scm_test_fixture*test=qcom_scm_test_fixture_new();
		qcom_tzmem_pool*pool=NULL;
		qcom_scm_state*scm=NULL;
		bool good=false;
		int stop;
		if(!test)return ENOMEM;
		if(qcom_scm_test_tzmem_setup(test,&pool,&scm)||qcom_tzmem_scm_alloc(scm,PAGE_SIZE,true,&scm->ext_pool)||
			!(scm->waitq=zalloc(sizeof(*scm->waitq)))){
			if(pool)(void)qcom_tzmem_test_pool_destroy(pool);
			free(test);
			return EIO;
		}
		scm->waitq_count=1;
		completion_init(&scm->waitq[0],"scm-test-handoff");
		if(c==1U)qcom_scm_handoff_retain(scm,"the handoff test");
		if(c==2U)scm->waitq_waiters=1;
		stop=qcom_scm_handoff_release_state(scm);
		if(c==0U)good=!stop&&test->tz_bridge_creates&&test->tz_bridge_deletes==test->tz_bridge_creates&&
			test->tz_frees==test->tz_allocs&&!scm->waitq&&!scm->waitq_count&&!scm->ext_pool&&scm->removing;
		else good=(c==1U?!stop:stop==EBUSY)&&!test->tz_bridge_deletes&&scm->waitq&&scm->ext_pool&&!scm->removing;
		if(c==0U)free(scm);
		else{
			free(scm->waitq);
			if(qcom_tzmem_test_free(pool,scm->ext_pool)||qcom_tzmem_test_pool_destroy(pool))good=false;
		}
		free(test);
		if(!good)return EIO;
	}
	return 0;
}

static __attribute__((noinline)) int qcom_scm_test_no_provider(void){
	qcom_scm_desc desc=qcom_scm_test_desc(0);
	if(qcom_scm_state_get(true))return 0;
	if(qcom_scm_call(&desc,NULL)!=EPROBE_DEFER||qcom_scm_call_atomic(&desc,NULL)!=EPROBE_DEFER)return EIO;
	return 0;
}

static int qcom_scm_selftest(void){
	unsigned passed=0,failed=0;
	#define CHECK(expr,name) do{if(expr){passed++;log_debug("PASS: %s",name);}else{failed++;log_error("FAIL: %s",name);}}while(0)
	CHECK(!qcom_scm_test_smc_packing(),"SMC0/4/10 packing and ARM32 DMA width bounds");
	CHECK(!qcom_scm_test_waitq_transport(),"interrupted, waitq, busy retry and atomic calls");
	CHECK(!qcom_scm_test_legacy_transport(),"legacy descriptors, responses, and atomic argument bounds");
	CHECK(!qcom_scm_test_convention(),"ARM64, ARM32, legacy discovery and call dispatch");
	CHECK(!qcom_scm_test_bridge_policy(),"bridge blocklist, VMID encoding, and result policy");
	CHECK(!qcom_scm_test_shared_payloads(),"assign_mem and ICE use shared pooled buffers");
	CHECK(!qcom_scm_test_pas_ownership(),"PAS metadata modes and retained bridge cleanup");
	CHECK(!qcom_scm_test_waitq_completion(),"waitq completion context validation and wakeup");
	CHECK(!qcom_scm_test_video_var(),"video content-protection windows pack as four values");
	CHECK(!qcom_scm_test_no_provider(),"public calls defer when no SCM provider is ready");
	CHECK(!qcom_scm_handoff_release_enabled(),"handoff release is off unless qcom_scm.handoff_release=1");
	CHECK(!qcom_scm_test_handoff_release(),"handoff release deletes bridges, keeps retained contexts, refuses parked calls");
	CHECK(qcom_scm_remap_error(QCOM_SCM_EOPNOTSUPP)==ENOTSUP&&
		qcom_scm_result_status(0)==0&&qcom_scm_result_status(1)==EIO&&
		qcom_scm_result_status((uint64_t)(int64_t)-7)==7,
		"SCM transport and firmware statuses map independently");
	log_info("=== Qualcomm SCM transport self test: %u passed, %u failed ===",passed,failed);
	#undef CHECK
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_scm,"qcom-scm","Qualcomm SCM transport self test",qcom_scm_selftest,SELFTEST_DEFAULT);
