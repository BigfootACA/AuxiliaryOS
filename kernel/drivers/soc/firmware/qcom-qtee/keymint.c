/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-keymint"
#include"keymint.h"
#include<kernel/core/log.h>
#include<kernel/crypt/crypto.h>
#include<errno.h>
#include<string.h>

typedef struct cbor{
	uint8_t*data;
	size_t size,at;
}cbor;

static int put(cbor*c,unsigned type,uint64_t value){
	unsigned n=value<24?0:value<=UINT8_MAX?1:value<=UINT16_MAX?2:value<=UINT32_MAX?4:8;
	if(c->at>c->size||c->size-c->at<1U+n)return EMSGSIZE;
	c->data[c->at++]=(type<<5)|(n?(n==1?24:n==2?25:n==4?26:27):value);
	for(unsigned i=n;i;i--)c->data[c->at++]=value>>((i-1U)*8U);
	return 0;
}

static int pair(cbor*c,uint32_t tag,uint32_t value){
	int r=put(c,0,tag);
	return r?:put(c,0,value);
}

static int bytes(cbor*c,uint32_t tag,const void*data,size_t size){
	int r=put(c,0,tag);
	if(!r)r=put(c,2,size);
	if(r)return r;
	if(size>c->size-c->at)return EMSGSIZE;
	memcpy(c->data+c->at,data,size);
	c->at+=size;
	return 0;
}

int qcom_keymint_encode(uint32_t command,const qcom_keymint_input*input,void*buffer,size_t capacity,size_t*used){
	cbor c={.data=buffer,.size=capacity,.at=4};
	int r;
	if(used)*used=0;
	if(!input||!buffer||!used||capacity<4)return EINVAL;
	if(command!=QCOM_KEYMINT_CONFIGURE&&command!=QCOM_KEYMINT_CHARACTERISTICS)return EPERM;
	if(capacity>QCOM_KEYMINT_LIMIT)c.size=QCOM_KEYMINT_LIMIT;
	qcom_qtee_write32(buffer,command);
	if(command==QCOM_KEYMINT_CONFIGURE){
		if(!input->os_version||!input->os_patch||!input->vendor_patch)return EINVAL;
		r=put(&c,5,4);
		if(!r)r=pair(&c,22,3);
		if(!r)r=pair(&c,0x300002c1,input->os_version);
		if(!r)r=pair(&c,0x300002c2,input->os_patch);
		if(!r)r=pair(&c,0x300002ce,input->vendor_patch);
	}else{
		if(!input->blob_size||input->blob_size>sizeof(input->blob))return EINVAL;
		r=put(&c,5,2);
		if(!r)r=bytes(&c,23,input->blob,input->blob_size);
		if(!r)r=bytes(&c,29,input->appid,sizeof(input->appid));
	}
	if(!r)*used=c.at;
	return r;
}

int qcom_keymint_status(const void*buffer,size_t size,int32_t*status){
	const uint8_t*p=buffer;
	if(!p||!status||size<8||size>QCOM_KEYMINT_LIMIT)return EPROTO;
	if(qcom_qtee_read32(p+4)>size-8U)return EPROTO;
	*status=(int32_t)qcom_qtee_read32(p);
	return 0;
}

static int head(cbor*c,unsigned*type,uint64_t*value){
	unsigned ai,n;
	if(c->at>=c->size)return EPROTO;
	*type=c->data[c->at]>>5;
	ai=c->data[c->at++]&31U;
	if(ai<24){*value=ai;return 0;}
	if(ai>27)return EPROTO;
	n=1U<<(ai-24U);
	if(n>c->size-c->at)return EPROTO;
	*value=0;
	for(unsigned i=0;i<n;i++)*value=(*value<<8)|c->data[c->at++];
	if(*value<(n==1?24ULL:1ULL<<((n/2U)*8U)))return EPROTO;
	return 0;
}

static int expect(cbor*c,unsigned want,uint64_t*value){
	unsigned type;
	int r=head(c,&type,value);
	return r?:type!=want?EPROTO:0;
}

static int read_bytes(cbor*c,const uint8_t**data,size_t*size){
	uint64_t n;
	int r=expect(c,2,&n);
	if(r||n>c->size-c->at)return EPROTO;
	*data=c->data+c->at,*size=n;
	c->at+=n;
	return 0;
}

static int value(cbor*c){
	unsigned type;
	uint64_t n,v;
	int r=head(c,&type,&n);
	if(r)return r;
	if(type==0||type==1||(type==7&&(n==20||n==21)))return 0;
	if(type==2){
		if(n>c->size-c->at)return EPROTO;
		c->at+=n;
		return 0;
	}
	if(type!=4||n>32)return EPROTO;
	for(uint64_t i=0;i<n;i++)if(expect(c,0,&v))return EPROTO;
	return 0;
}

int qcom_keymint_parse_policy(const void*blob,size_t size,qcom_keymint_policy*policy){
	cbor c={.data=(void*)blob,.size=size},chars;
	const uint8_t*p;
	size_t n;
	uint64_t v,level,count,tag;
	bool seen[2]={false,false};
	if(!blob||!policy||!size||size>QCOM_KEYMINT_LIMIT)return EINVAL;
	memset(policy,0,sizeof(*policy));
	if(expect(&c,4,&v)||v!=5||expect(&c,0,&v)||v!=0x4b4d4b44U||
		expect(&c,0,&v)||v!=0x500000001ULL||expect(&c,0,&v)||read_bytes(&c,&p,&n))return EPROTO;
	chars=(cbor){.data=(void*)p,.size=n};
	if(expect(&chars,5,&v)||v!=2)return EPROTO;
	for(unsigned i=0;i<2;i++){
		if(expect(&chars,0,&level)||level>1||seen[level]||
			expect(&chars,5,&count)||count>QCOM_KEYMINT_TAG_LIMIT)return EPROTO;
		seen[level]=true;
		for(unsigned j=0;j<count;j++){
			if(expect(&chars,0,&tag)||tag>UINT32_MAX)return EPROTO;
			for(unsigned k=0;k<j;k++)if(policy->tags[level][k]==tag)return EPROTO;
			policy->tags[level][j]=tag;
			if(value(&chars))return EPROTO;
		}
		policy->count[level]=count;
	}
	if(chars.at!=chars.size||expect(&c,4,&v)||v!=4)return EPROTO;
	for(unsigned i=0;i<4;i++)if(read_bytes(&c,&p,&n)||
		(i==0&&n)||(i==1&&n!=12)||(i==2&&n!=32)||(i==3&&n!=16))return EPROTO;
	return c.at==c.size?0:EPROTO;
}

static int send(qcom_qtee_session*s,uint32_t hal,uint32_t command,const qcom_keymint_input*input){
	uint8_t request[QCOM_KEYMINT_LIMIT]={0},response[QCOM_KEYMINT_LIMIT]={0};
	qcom_qtee_arg args[2];
	int32_t object=QCOM_QTEE_UNAVAILABLE,status=INT32_MIN;
	size_t used=0;
	int r=qcom_keymint_encode(command,input,request,sizeof(request),&used);
	if(r)goto out;
	args[0]=(qcom_qtee_arg){.data=request,.size=used};
	args[1]=(qcom_qtee_arg){.data=response,.size=sizeof(response)};
	s->phase=command==QCOM_KEYMINT_CONFIGURE?"keymint-configure":"keymint-characteristics";
	log_info("sendCmd id=%#x request_bytes=%zu",command,used);
	r=qcom_qtee_invoke(s,hal,0,args,0x11,&object);
	if(!r&&(s->stopped||s->poisoned))r=ECANCELED;
	if(!r&&object)r=EREMOTEIO;
	if(!r)r=qcom_keymint_status(response,args[1].size,&status);
	log_info("sendCmd id=%#x transport_r=%d object_result=%d status=%d status_valid=%u",command,r,object,status,status!=INT32_MIN);
	if(!r&&status)r=EREMOTEIO;
out:
	crypto_memzero(request,sizeof(request));
	crypto_memzero(response,sizeof(response));
	return r;
}

int qcom_keymint_gate(qcom_qtee_session*s,uint32_t app,const qcom_keymint_input*input){
	qcom_keymint_policy policy;
	uint8_t uid[4];
	qcom_qtee_arg args[2]={{.data=uid,.size=sizeof(uid)},{0}};
	int32_t result=QCOM_QTEE_UNAVAILABLE;
	uint32_t hal=0;
	int r,cleanup;
	if(!s||!input||!app)return EINVAL;
	/* Parse privately; tags become reportable only after TA authentication. */
	if((r=qcom_keymint_parse_policy(input->blob,input->blob_size,&policy)))return r;
	qcom_qtee_write32(uid,150);
	s->phase="keymint-hal-open";
	r=qcom_qtee_invoke(s,app,0,args,0x1001,&result);
	if(!r&&(s->stopped||s->poisoned))r=ECANCELED;
	if(!r&&result)r=EREMOTEIO;
	if(r)goto out;
	hal=args[1].object;
	if(!hal){r=EPROTO;goto out;}
	r=send(s,hal,QCOM_KEYMINT_CONFIGURE,input);
	if(!r)r=send(s,hal,QCOM_KEYMINT_CHARACTERISTICS,input);
	if(!r){
		for(unsigned level=0;level<2;level++)for(unsigned i=0;i<policy.count[level];i++)
			log_info("authenticated characteristic level=%u tag=%#x",level,policy.tags[level][i]);
		log_info("characteristics authenticated; gate complete; no operation started");
	}
out:
	if(hal&&!s->poisoned&&!s->stopped){
		s->phase="keymint-hal-release";
		cleanup=qcom_qtee_invoke(s,hal,0xffff,NULL,0,&result);
		if(!cleanup&&result)cleanup=EREMOTEIO;
		if(!r)r=cleanup;
	}
	crypto_memzero(&policy,sizeof(policy));
	return r;
}
