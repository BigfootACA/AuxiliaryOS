/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "keymint-test"
#include"../../drivers/soc/firmware/qcom-qtee/keymint.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

typedef struct keymint_mock{
	qcom_qtee_session*session;
	unsigned calls,sends,releases;
	uint32_t commands[2];
	int32_t configure_status,chars_status;
	bool refused,bad_size,bad_command;
}keymint_mock;

static int alloc(void*data,qcom_qtee_buffer*buffer){
	(void)data;
	buffer->size=QCOM_QTEE_BUFFER_SIZE;
	buffer->data=zalloc(buffer->size);
	buffer->address=(uintptr_t)buffer->data;
	return buffer->data?0:ENOMEM;
}

static int release(void*data,qcom_qtee_buffer*buffer){
	(void)data;
	free(buffer->data);
	*buffer=(qcom_qtee_buffer){0};
	return 0;
}

static int call(void*data,const qcom_scm_desc*desc,qcom_scm_res*result){
	keymint_mock*m=data;
	uint8_t*p=m->session->in.data;
	uint32_t object=qcom_qtee_read32(p),op=qcom_qtee_read32(p+4),counts=qcom_qtee_read32(p+8);
	m->calls++;
	*result=(qcom_scm_res){0};
	if(desc->owner!=50||desc->svc!=6||desc->cmd!=2)m->bad_command=true;
	if(object==77&&op==0&&counts==0x1001){
		if(qcom_qtee_read32(p+qcom_qtee_read32(p+12))!=150)m->bad_command=true;
		qcom_qtee_write32(p+20,9);
	}else if(object==9&&op==0&&counts==0x11){
		uint32_t command=qcom_qtee_read32(p+qcom_qtee_read32(p+12));
		uint8_t*out=p+qcom_qtee_read32(p+20);
		if(m->sends>=2)m->bad_command=true;
		else m->commands[m->sends++]=command;
		if(command!=QCOM_KEYMINT_CONFIGURE&&command!=QCOM_KEYMINT_CHARACTERISTICS)m->bad_command=true;
		qcom_qtee_write32(out,command==QCOM_KEYMINT_CONFIGURE?m->configure_status:m->chars_status);
		qcom_qtee_write32(out+4,m->bad_size?UINT32_MAX:0);
		qcom_qtee_write32(p+24,8);
		if(m->refused)m->session->stopped=true;
	}else if(object==9&&op==0xffff&&!counts)m->releases++;
	else m->bad_command=true;
	return 0;
}

static const qcom_qtee_ops ops={.alloc=alloc,.free=release,.call=call};

static void input(qcom_keymint_input*in){
	static const uint8_t header[]={
		0x85,0x1a,0x4b,0x4d,0x4b,0x44,0x1b,0,0,0,5,0,0,0,1,1,
		0x4b,0xa2,1,0xa1,0x1a,0x70,0,1,0xf7,0xf5,0,0xa0,0x84,0x40,0x4c,
	};
	*in=(qcom_keymint_input){.os_version=170000,.os_patch=202608,.vendor_patch=20260201};
	memcpy(in->blob,header,sizeof(header));
	size_t at=sizeof(header)+12;
	in->blob[at++]=0x58,in->blob[at++]=32;
	at+=32;
	in->blob[at++]=0x50;
	at+=16;
	in->blob_size=at;
}

static int qcom_keymint_selftest(void){
	static qcom_keymint_input in;
	static qcom_keymint_policy policy;
	qcom_qtee_session session;
	keymint_mock mock={.session=&session};
	static uint8_t wire[QCOM_KEYMINT_LIMIT+1],copy[QCOM_KEYMINT_LIMIT];
	size_t used=0;
	int32_t status=0;
	unsigned passed=0,failed=0;
	#define check(c,w) do{if(c)passed++;else{failed++;log_error("FAIL: %s",w);}}while(0)
	input(&in);
	check(!qcom_keymint_parse_policy(in.blob,in.blob_size,&policy)&&policy.count[0]==0&&policy.count[1]==1&&
		policy.tags[1][0]==0x700001f7,"decode complete v5 symmetric policy without exposing values");
	for(size_t n=0;n<in.blob_size;n++)
		check(qcom_keymint_parse_policy(in.blob,n,&policy)!=0,"every truncated policy is rejected");
	memcpy(copy,in.blob,in.blob_size);
	copy[in.blob_size]=0;
	check(qcom_keymint_parse_policy(copy,in.blob_size+1,&policy)==EPROTO,"reject trailing blob bytes");
	copy[26]=1;
	check(qcom_keymint_parse_policy(copy,in.blob_size,&policy)==EPROTO,"reject duplicate security levels");
	check(!qcom_keymint_encode(QCOM_KEYMINT_CONFIGURE,&in,wire,sizeof(wire),&used)&&used==37&&
		qcom_qtee_read32(wire)==0x2116&&wire[4]==0xa4&&wire[5]==22&&wire[6]==3&&
		!memcmp(wire+7,"\x1a\x30\x00\x02\xc1\x1a\x00\x02\x98\x10",10),"configure uses four-byte ID header and ordered truthful scalar tags");
	for(size_t n=4;n<used;n++){
		size_t short_used=99;
		check(qcom_keymint_encode(QCOM_KEYMINT_CONFIGURE,&in,wire,n,&short_used)==EMSGSIZE&&!short_used,
			"configure never publishes a truncated request");
	}
	check(!qcom_keymint_encode(QCOM_KEYMINT_CHARACTERISTICS,&in,wire,sizeof(wire),&used)&&
		wire[4]==0xa2&&wire[5]==23&&wire[6]==0x58&&wire[7]==in.blob_size&&
		!memcmp(wire+8,in.blob,in.blob_size)&&wire[8+in.blob_size]==0x18&&wire[9+in.blob_size]==29,
		"characteristics preserves exact blob and client-ID label");
	static const uint32_t forbidden[]={0x3109,0x310f,0x3111,0x3112,0x2113,0x311d,0x2100,0x210b,0x2117};
	for(unsigned i=0;i<ARRAY_SIZE(forbidden);i++)
		check(qcom_keymint_encode(forbidden[i],&in,wire,sizeof(wire),&used)==EPERM&&!used,"only the two reviewed commands can be encoded");
	memset(wire,0,sizeof(wire));
	qcom_qtee_write32(wire,(uint32_t)-62);
	check(!qcom_keymint_status(wire,8,&status)&&status==-62,"upgrade-required status keeps its sign");
	qcom_qtee_write32(wire+4,UINT32_MAX);
	check(qcom_keymint_status(wire,8,&status)==EPROTO,"reject payload-size overflow");
	check(qcom_keymint_status(wire,7,&status)==EPROTO&&qcom_keymint_status(wire,sizeof(wire),&status)==EPROTO,
		"bound response header and maximum length");
	for(unsigned failure=0;failure<5;failure++){
		mock=(keymint_mock){.session=&session};
		if(failure==1)mock.configure_status=-62;
		if(failure==2)mock.chars_status=-62;
		if(failure==3)mock.refused=true;
		if(failure==4)mock.bad_size=true;
		check(!qcom_qtee_session_open(&session,&ops,&mock),"allocate mock transport");
		int r=qcom_keymint_gate(&session,77,&in);
		check((failure?r!=0:r==0)&&!mock.bad_command&&mock.sends==(failure==1||failure==3||failure==4?1U:2U)&&
			mock.commands[0]==QCOM_KEYMINT_CONFIGURE&&
			(mock.sends==1||mock.commands[1]==QCOM_KEYMINT_CHARACTERISTICS)&&mock.releases==(failure==3?0U:1U),
			"gate stops on errors or refusal without fallback or operation commands");
		check(!qcom_qtee_session_close(&session),"free completed or stopped transport");
	}
	log_info("=== Qualcomm KeyMint gate self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_keymint,"qcom-keymint","Qualcomm existing-key characteristics gate",qcom_keymint_selftest,SELFTEST_DEFAULT);
