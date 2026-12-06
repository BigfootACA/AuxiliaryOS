/* SPDX-License-Identifier: GPL-2.0-only */
#include"../../drivers/soc/firmware/qcom-qtee/qcom-qtee.h"
#include"../../drivers/soc/firmware/qcom-qtee/qcom-qtee-ram.h"
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/storage/block.h>
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

typedef struct qtee_mock{
	qcom_qtee_session*session;
	unsigned allocations,frees,calls;
	unsigned fail_alloc;
	bool fail_free,listener,callback,malformed,missing,repeat,clear_final;
	int scm_error;
	bool object_error;
	unsigned error_step,releases;
	int32_t object_result;
	const char*failure_phase;
	uint32_t release_ids[2],listener_id;
	bool bad_command;
}qtee_mock;

static int mock_alloc(void*data,qcom_qtee_buffer*buffer){
	qtee_mock*m=data;
	if(++m->allocations==m->fail_alloc)return ENOMEM;
	buffer->size=QCOM_QTEE_BUFFER_SIZE;
	buffer->data=zalloc(buffer->size);
	if(!buffer->data)return ENOMEM;
	buffer->address=(uintptr_t)buffer->data;
	buffer->shared=true;
	buffer->bridge=m->allocations;
	return 0;
}

static int mock_free(void*data,qcom_qtee_buffer*buffer){
	qtee_mock*m=data;
	if(m->fail_free)return EIO;
	m->frees++;
	free(buffer->data);
	*buffer=(qcom_qtee_buffer){0};
	return 0;
}

static int mock_call(void*data,const qcom_scm_desc*desc,qcom_scm_res*result){
	qtee_mock*m=data;
	qcom_qtee_session*s=m->session;
	uint8_t*p=s->in.data,*out=s->out.data;
	unsigned step=m->calls++;
	*result=(qcom_scm_res){0};
	if(m->scm_error)return m->scm_error;
	if(desc->owner==50&&desc->svc==1&&desc->cmd==3){
		if(desc->args[0]!=s->in.address||desc->args[1]!=7||memcmp(p,"keymint",8))m->bad_command=true;
		result->result[0]=m->missing?UINT32_MAX:0;
		if(m->listener)result->result[0]=1;
		result->result[1]=0xee01,result->result[2]=77;
		if(m->listener&&m->listener_id)result->result[2]=m->listener_id;
		if(!s->phase||strcmp(s->phase,"keymint-lookup"))m->bad_command=true;
		return 0;
	}
	if(desc->owner!=50||desc->svc!=6)m->bad_command=true;
	if(desc->cmd==1){
		if(desc->args[0]!=s->out.address||desc->args[1]!=s->out.size||
			(int32_t)qcom_qtee_read32(out)!=QCOM_QTEE_UNAVAILABLE)m->bad_command=true;
		result->result[1]=2;
		if(m->repeat)result->result[0]=3;
		else if(m->clear_final)memset(out,0,s->out.size);
		return 0;
	}
	if(desc->cmd!=2||desc->args[0]!=s->in.address||desc->args[2]!=s->out.address)m->bad_command=true;
	if(m->object_error&&step==m->error_step){
		m->failure_phase=s->phase;
		result->result[1]=(uint32_t)m->object_result;
		return 0;
	}
	if(m->listener){result->result[0]=2;return 0;}
	if(m->callback){
		qcom_qtee_write32(out+4,QCOM_QTEE_NS_BIT|5);
		qcom_qtee_write32(out+8,1);
		qcom_qtee_write32(out+12,0);
		result->result[0]=3;
		return 0;
	}
	if(m->malformed){qcom_qtee_write32(p+8,0xffff0000);return 0;}
	if(qcom_qtee_read32(p+4)==0xffff){
		uint32_t id=qcom_qtee_read32(p);
		if((id!=2&&id!=3)||m->releases>=2)m->bad_command=true;
		else m->release_ids[m->releases++]=id;
		return 0;
	}
	if(step==0){
		if(qcom_qtee_read32(p)!=1||qcom_qtee_read32(p+4)!=5||qcom_qtee_read32(p+8)!=0x1100)m->bad_command=true;
		qcom_qtee_write32(p+20,2);
	}else if(step==1){
		if(qcom_qtee_read32(p)!=2||qcom_qtee_read32(p+8)!=0x1001||qcom_qtee_read32(p+32)!=2033)m->bad_command=true;
		qcom_qtee_write32(p+20,3);
	}else if(step==2){
		if(qcom_qtee_read32(p)!=3||qcom_qtee_read32(p+4)||qcom_qtee_read32(p+8)!=0x11||
			qcom_qtee_read32(p+32)!=10)m->bad_command=true;
		qcom_qtee_write32(p+40,0x00401002);
	}else m->bad_command=true;
	return 0;
}

static const qcom_qtee_ops mock_ops={.alloc=mock_alloc,.free=mock_free,.call=mock_call};

static int mock_ram_alloc(void*data,size_t size,qcom_qtee_buffer*buffer){
	if(size!=QCOM_QTEE_BUFFER_SIZE)return EINVAL;
	return mock_alloc(data,buffer);
}

static const qcom_qtee_ram_ops mock_ram_ops={.alloc=mock_ram_alloc,.free=mock_free};

static int qcom_qtee_selftest(void){
	uint8_t wire[128],input[3]={1,2,3},output[8];
	qcom_qtee_arg args[4]={{.data=input,.size=3},{.data=output,.size=8},{.object=7},{0}};
	qcom_qtee_session session;
	gendisk*unarmed=zalloc(sizeof(*unarmed));
	qtee_mock mock={.session=&session};
	uint32_t number=0;
	int32_t result;
	unsigned passed=0,failed=0;
	if(!unarmed)return ENOMEM;
	#define check(c,w) do{if(c){passed++;}else{failed++;log_error("FAIL: %s",w);}}while(0)
	static const char*const forbidden_queries[]={"keymint-ro-open","keymint-ro-chars",
		"keymint-ro-decrypt","keymint-ro-convert"};
	for(unsigned i=0;i<ARRAY_SIZE(forbidden_queries);i++)
		check(!qcom_qtee_is_app_query(forbidden_queries[i]),
			"reject application modes that register RPMB or configure KeyMint");
	check(qcom_qtee_is_app_query("keymint-ro-metadata")&&
		!qcom_qtee_app_query_ready("keymint-ro-metadata",unarmed),
		"metadata query requires an armed UFS read-only view");
	check(!qcom_qtee_is_app_query("transport")&&!qcom_qtee_is_app_query("qtee")&&
		!qcom_qtee_app_query_ready("keymint-lookup",unarmed),
		"non-application diagnostics retain their own policy");
	free(unarmed);
	memset(output,0xa5,sizeof(output));
	check(!qcom_qtee_encode(wire,sizeof(wire),9,4,args,0x1111),"encode mixed arguments");
	check(qcom_qtee_read32(wire+12)==48&&qcom_qtee_read32(wire+20)==56&&wire[48]==1&&!wire[51]&&!wire[56],"wire alignment and zero padding");
	wire[56]=0x55;
	qcom_qtee_write32(wire+24,1);
	qcom_qtee_write32(wire+36,8);
	check(!qcom_qtee_decode(wire,sizeof(wire),9,4,args,0x1111)&&output[0]==0x55&&args[1].size==1&&args[3].object==8,"decode output sizes and object");
	args[1].size=8;
	qcom_qtee_write32(wire+20,0xfffffff8);
	output[0]=0xa5;
	check(qcom_qtee_decode(wire,sizeof(wire),9,4,args,0x1111)==EPROTO&&output[0]==0xa5,"reject out of range output before copying");
	check(!qcom_qtee_encode(wire,sizeof(wire),9,4,args,0x1111),"encode object namespace test");
	qcom_qtee_write32(wire+36,QCOM_QTEE_NS_BIT|1);
	check(qcom_qtee_decode(wire,sizeof(wire),9,4,args,0x1111)==EPROTO&&output[0]==0xa5,"reject unregistered callback object in reply");
	check(qcom_qtee_encode(wire,sizeof(wire),1,0,NULL,0x10000)==EINVAL,"reject reserved count bits");
	args[0].size=SIZE_MAX;
	check(qcom_qtee_encode(wire,sizeof(wire),1,0,args,1)==E2BIG,"reject oversized input without overflow");
	args[0].size=3;
	check(qcom_qtee_encode(wire,sizeof(wire),1,0x10000,args,1)==EINVAL,"reject transport opcode bits");
	check(qcom_qtee_encode(wire,16,1,0,args,1)==EINVAL,"reject truncated argument table");
	memset(wire,0,sizeof(wire));
	qcom_qtee_write32(wire+4,QCOM_QTEE_NS_BIT|1);
	qcom_qtee_write32(wire+12,0x10);
	qcom_qtee_write32(wire+16,24);
	qcom_qtee_write32(wire+20,8);
	memset(wire+24,0xa5,8);
	check(!qcom_qtee_refuse_callback(wire,sizeof(wire))&&(int32_t)qcom_qtee_read32(wire)==-96&&!qcom_qtee_read32(wire+20)&&!qcom_qtee_read32(wire+24),"refuse listener and clear its outputs");
	qcom_qtee_write32(wire+16,8);
	check(qcom_qtee_refuse_callback(wire,sizeof(wire))==EPROTO,"reject listener buffers overlapping header");
	qcom_qtee_write32(wire+4,1);
	check(qcom_qtee_refuse_callback(wire,sizeof(wire))==EPROTO,"reject secure object used as callback target");
	check(!qcom_qtee_session_open(&session,&mock_ops,&mock),"allocate two shared transport buffers");
	check(!qcom_qtee_version_query(&session,&number)&&number==0x00401002&&mock.calls==5&&!mock.bad_command&&
		mock.releases==2&&mock.release_ids[0]==3&&mock.release_ids[1]==2,"QTEE register open query release sequence");
	check(!qcom_qtee_session_close(&session)&&mock.frees==2,"release both bridges after completed query");
	mock=(qtee_mock){.session=&session,.fail_alloc=2};
	check(qcom_qtee_session_open(&session,&mock_ops,&mock)==ENOMEM&&mock.frees==1&&!session.in.data,"second allocation failure releases first bridge");
	mock=(qtee_mock){.session=&session};
	check(!qcom_qtee_session_open(&session,&mock_ops,&mock),"allocate KeyMint query buffers");
	check(!qcom_qtee_keymint_lookup(&session,&number)&&number==77&&mock.calls==1&&!mock.bad_command,"KeyMint lookup issues no application command");
	mock.calls=0,mock.missing=true;
	check(qcom_qtee_keymint_lookup(&session,&number)==ENOENT&&mock.calls==1,"missing TA does not load firmware");
	mock.missing=false,mock.listener=true,mock.calls=0;
	check(qcom_qtee_keymint_lookup(&session,&number)==ENOTSUP&&session.poisoned&&mock.calls==1,"legacy listener never reaches storage service");
	check(qcom_qtee_session_close(&session)==EBUSY&&!mock.frees&&session.in.data&&session.out.data,"retain bridges while invocation is suspended");
	session.poisoned=false;
	check(!qcom_qtee_session_close(&session),"release mock suspended buffers after test reset");
	mock=(qtee_mock){.session=&session,.callback=true};
	check(!qcom_qtee_session_open(&session,&mock_ops,&mock),"allocate callback test buffers");
	check(!qcom_qtee_invoke(&session,1,5,NULL,0,&result)&&result==2&&mock.calls==2&&!mock.bad_command,"return refusal through QTEE callback response");
	for(unsigned i=0;i<7;i++)
		check(!qcom_qtee_invoke(&session,1,5,NULL,0,&result)&&result==2,"refusal budget spans completed invocations");
	check(qcom_qtee_invoke(&session,1,5,NULL,0,&result)==ENOTSUP&&session.poisoned&&mock.calls==17&&
		session.callback_replies==8,"session cannot send a ninth callback refusal");
	session.poisoned=false;
	check(!qcom_qtee_session_close(&session),"release completed refusal buffers");
	mock=(qtee_mock){.session=&session,.callback=true,.repeat=true};
	check(!qcom_qtee_session_open(&session,&mock_ops,&mock),"allocate repeated callback buffers");
	check(qcom_qtee_invoke(&session,1,0,NULL,0,&result)==ENOTSUP&&session.poisoned&&mock.calls==9,"bound repeated callbacks without dispatching storage");
	session.poisoned=false;
	check(!qcom_qtee_session_close(&session),"release repeated callback mock buffers");
	mock=(qtee_mock){.session=&session,.malformed=true};
	check(!qcom_qtee_session_open(&session,&mock_ops,&mock),"allocate malformed response buffers");
	check(qcom_qtee_invoke(&session,1,0,NULL,0,&result)==EPROTO&&session.poisoned,"malformed firmware response poisons session");
	session.poisoned=false;
	mock.fail_free=true;
	check(qcom_qtee_session_close(&session)==EIO&&session.in.data&&session.out.data&&!mock.frees,"failed bridge removal retains DMA buffers");
	mock.fail_free=false;
	check(!qcom_qtee_session_close(&session)&&mock.frees==2,"retry bridge cleanup after mock failure");
	mock=(qtee_mock){.session=&session,.object_error=true,.object_result=2};
	check(!qcom_qtee_session_open(&session,&mock_ops,&mock),"allocate raw object status buffers");
	check(qcom_qtee_version_query(&session,&number)==EREMOTEIO&&session.object_valid&&session.object_result==2&&
		!session.scm_error&&!strcmp(mock.failure_phase,"root-register")&&mock.calls==1,"object INVALID is preserved instead of becoming EACCES");
	check(!qcom_qtee_session_close(&session),"close completed object error");
	mock=(qtee_mock){.session=&session,.object_error=true,.object_result=-96,.error_step=1};
	check(!qcom_qtee_session_open(&session,&mock_ops,&mock),"allocate feature error buffers");
	check(qcom_qtee_version_query(&session,&number)==EREMOTEIO&&!strcmp(mock.failure_phase,"feature-open")&&
		mock.calls==3&&!mock.bad_command,"feature error retains its phase across environment cleanup");
	check(!qcom_qtee_session_close(&session),"close feature error buffers");
	mock=(qtee_mock){.session=&session,.scm_error=EACCES};
	check(!qcom_qtee_session_open(&session,&mock_ops,&mock),"allocate SCM error buffers");
	check(qcom_qtee_version_query(&session,&number)==EACCES&&session.scm_error==EACCES&&!session.object_valid&&
		session.poisoned&&!strcmp(session.phase,"root-register"),"SCM errno remains separate from a valid object result");
	session.poisoned=false;
	check(!qcom_qtee_session_close(&session),"release mock transport failure buffers");
	for(unsigned i=0;i<4;i++){
		static const uint32_t listeners[]={0x2000,0x2001,10,11};
		mock=(qtee_mock){.session=&session,.listener=true,.listener_id=listeners[i]};
		check(!qcom_qtee_session_open(&session,&mock_ops,&mock),"allocate legacy listener matrix buffers");
		check(qcom_qtee_keymint_lookup(&session,&number)==ENOTSUP&&session.poisoned&&
			mock.calls==1&&!mock.bad_command,"legacy RPMB GPT file time listeners all stop without a reply");
		session.poisoned=false;
		check(!qcom_qtee_session_close(&session),"release legacy listener matrix mock buffers");
	}
	for(unsigned repeat=0;repeat<2;repeat++){
		mock=(qtee_mock){.session=&session,.callback=true,.clear_final=true,.repeat=repeat};
		check(!qcom_qtee_session_open(&session,&mock_ops,&mock)&&
			!qcom_qtee_pool_create(&session.pool,&mock_ram_ops,&mock),"allocate restricted callback session");
		int r=qcom_qtee_invoke(&session,1,0,NULL,0,&result);
		check((repeat?r==ENOTSUP&&session.poisoned:!r&&result==2)&&session.stopped&&
			session.callback_replies==1&&mock.calls==2&&!mock.bad_command,
			"restricted session replies to first refusal once and never services another callback");
		check(qcom_qtee_invoke(&session,1,0,NULL,0,&result)==(repeat?EIO:ECANCELED)&&mock.calls==2,
			"first refusal prevents every later TEE invocation");
		check(!qcom_qtee_pool_destroy(session.pool),"release quiesced restricted test pool");
		session.pool=NULL,session.poisoned=false;
		check(!qcom_qtee_session_close(&session),"release restricted session test buffers");
	}
	log_info("=== Qualcomm QTEE self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_qtee,"qcom-qtee","Qualcomm QTEE protocol self test",qcom_qtee_selftest,SELFTEST_DEFAULT);
