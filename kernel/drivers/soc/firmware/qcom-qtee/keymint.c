/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-keymint"
#include"keymint.h"
#include<kernel/core/log.h>
#include<kernel/crypt/crypto.h>
#include<errno.h>
#include<stdlib.h>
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

static int pair(cbor*c,uint32_t tag,uint64_t value){
	int r=put(c,0,tag);
	return r?:put(c,0,value);
}

static int bytes(cbor*c,uint32_t tag,const void*data,size_t size){
	/* The client widens byte-tag labels from signed 32-bit enums. */
	int r=put(c,tag>INT32_MAX?1:0,tag>INT32_MAX?~tag:tag);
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

int qcom_keymint_encode_operation(uint32_t command,const qcom_keymint_input*input,uint64_t handle,void*buffer,size_t capacity,size_t*used){
	cbor c={.data=buffer,.size=MIN(capacity,QCOM_KEYMINT_LIMIT),.at=4};
	int r;
	if(used)*used=0;
	if(command!=QCOM_KEYMINT_BEGIN&&command!=QCOM_KEYMINT_UPDATE&&
		command!=QCOM_KEYMINT_FINISH&&command!=QCOM_KEYMINT_ABORT)return EPERM;
	if(!input||!buffer||!used||capacity<4||!input->decrypt)return EINVAL;
	if(command==QCOM_KEYMINT_BEGIN||command==QCOM_KEYMINT_UPDATE){
		if(input->encrypted_size!=QCOM_KEYMINT_ENCRYPTED_SIZE)return EINVAL;
	}
	if(command==QCOM_KEYMINT_BEGIN){
		if(handle||!input->blob_size||input->blob_size>sizeof(input->blob))return EINVAL;
		r=put(&c,5,8);
		if(!r)r=pair(&c,22,6);
		if(!r)r=pair(&c,0x20000001,1);
		if(!r)r=pair(&c,0x20000004,32);
		if(!r)r=pair(&c,0x20000006,1);
		if(!r)r=pair(&c,0x300003eb,128);
		if(!r)r=bytes(&c,0x900003e9,input->encrypted,12);
		if(!r)r=bytes(&c,0x90000259,input->appid,sizeof(input->appid));
		if(!r)r=bytes(&c,23,input->blob,input->blob_size);
	}else{
		if(!handle)return EINVAL;
		r=put(&c,5,command==QCOM_KEYMINT_ABORT?1:command==QCOM_KEYMINT_UPDATE?3:2);
		if(!r)r=pair(&c,34,handle);
		if(!r&&command!=QCOM_KEYMINT_ABORT)r=pair(&c,22,0);
		if(!r&&command==QCOM_KEYMINT_UPDATE)
			r=bytes(&c,35,input->encrypted+12,QCOM_KEYMINT_ENCRYPTED_SIZE-12U);
	}
	if(!r){qcom_qtee_write32(buffer,command);*used=c.at;}
	return r;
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

static int policy_value(cbor c,unsigned level,uint32_t tag,unsigned*required){
	uint64_t v,count;
	unsigned bit=0,need=0,seen=0;
	if(!level)return tag==0x600002bdU?expect(&c,0,&v):EPERM;
	switch(tag){
		case 0x20000001:bit=1,need=1U<<1;break;
		case 0x20000004:bit=8,need=1;break;
		case 0x20000006:bit=16,need=1;break;
		case 0x10000002:bit=2,need=32;break;
		case 0x30000003:bit=4,need=256;break;
		case 0x30000008:bit=32,need=128;break;
		case 0x700001f7:bit=64;break;
		case 0x7000012f:bit=128;break;
		case 0x100002be:
			return expect(&c,0,&v)||v!=0?EPERM:0;
		case 0x300002c1:case 0x300002c2:case 0x300002ce:case 0x300002cf:
			return expect(&c,0,&v)||v>UINT32_MAX?EPERM:0;
		default:return EPERM;
	}
	if((tag>>28)==2){
		if(expect(&c,4,&count)||!count||count>2)return EPERM;
		for(uint64_t i=0;i<count;i++){
			if(expect(&c,0,&v))return EPERM;
			if(tag==0x20000001){
				if(v>1)return EPERM;
			}else{
				if(v!=(tag==0x20000004?32U:1U))return EPERM;
				v=0;
			}
			if(seen&(1U<<v))return EPERM;
			seen|=1U<<v;
		}
		if(!(seen&need))return EPERM;
	}else if((tag>>28)==7){
		if(expect(&c,7,&v)||v!=21)return EPERM;
	}else if(expect(&c,0,&v)||v!=need)return EPERM;
	*required|=bit;
	return 0;
}

int qcom_keymint_parse_policy(const void*blob,size_t size,qcom_keymint_policy*policy){
	cbor c={.data=(void*)blob,.size=size},chars;
	const uint8_t*p;
	size_t n;
	uint64_t v,level,count,tag;
	bool seen[2]={false,false};
	unsigned required=0;
	if(!blob||!policy||!size||size>QCOM_KEYMINT_LIMIT)return EINVAL;
	memset(policy,0,sizeof(*policy));
	policy->decrypt_allowed=true;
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
			for(unsigned k=0;k<policy->count[1U-level];k++)
				if(policy->tags[1U-level][k]==tag)return EPROTO;
			if(policy_value(chars,level,tag,&required))policy->decrypt_allowed=false;
			if(value(&chars))return EPROTO;
		}
		policy->count[level]=count;
	}
	if(chars.at!=chars.size||expect(&c,4,&v)||v!=4)return EPROTO;
	for(unsigned i=0;i<4;i++)if(read_bytes(&c,&p,&n)||
		(i==0&&n)||(i==1&&n!=12)||(i==2&&n!=32)||(i==3&&n!=16))return EPROTO;
	policy->decrypt_allowed&=required==255;
	return c.at==c.size?0:EPROTO;
}

static const char*phase(uint32_t command){
	switch(command){
		case QCOM_KEYMINT_CONFIGURE:return "keymint-configure";
		case QCOM_KEYMINT_CHARACTERISTICS:return "keymint-characteristics";
		case QCOM_KEYMINT_BEGIN:return "keymint-begin";
		case QCOM_KEYMINT_UPDATE:return "keymint-update";
		case QCOM_KEYMINT_FINISH:return "keymint-finish";
		case QCOM_KEYMINT_CONVERT:return "keymint-convert";
		default:return "keymint-abort";
	}
}

static int send_request(qcom_qtee_session*s,uint32_t hal,uint32_t command,void*request,size_t used,void*response,size_t*body_size){
	qcom_qtee_arg args[2]={{.data=request,.size=used},{.data=response,.size=QCOM_KEYMINT_LIMIT}};
	int32_t object=QCOM_QTEE_UNAVAILABLE,status=INT32_MIN;
	int r;
	*body_size=0;
	crypto_memzero(response,QCOM_KEYMINT_LIMIT);
	s->phase=phase(command);
	log_debug("sendCmd id=%#x request_bytes=%zu",command,used);
	r=qcom_qtee_invoke(s,hal,0,args,0x11,&object);
	bool completed=!r;
	if(!r&&s->poisoned)r=ECANCELED;
	if(!r&&object)r=EREMOTEIO;
	if(!r)r=qcom_keymint_status(response,args[1].size,&status);
	if(!r&&(s->stopped||s->poisoned))r=ECANCELED;
	log_debug("sendCmd id=%#x transport_r=%d object_result=%d status=%d status_valid=%u",command,r,object,status,status!=INT32_MIN);
	if(!r)*body_size=qcom_qtee_read32((uint8_t*)response+4);
	if(!r&&status)r=EREMOTEIO;
	if(!s->poisoned&&(!s->stopped||completed)){
		crypto_memzero(s->in.data,s->in.size);
		crypto_memzero(s->out.data,s->out.size);
	}
	return r;
}

static int send(qcom_qtee_session*s,uint32_t hal,uint32_t command,const qcom_keymint_input*input){
	uint8_t request[QCOM_KEYMINT_LIMIT]={0},response[QCOM_KEYMINT_LIMIT]={0};
	size_t used=0,body_size;
	int r=qcom_keymint_encode(command,input,request,sizeof(request),&used);
	if(!r)r=send_request(s,hal,command,request,used,response,&body_size);
	crypto_memzero(request,sizeof(request));
	crypto_memzero(response,sizeof(response));
	return r;
}

static int operation_reply(uint32_t command,qcom_keymint_operation*op,size_t size){
	cbor c={.data=op->response+8,.size=size};
	const uint8_t*p;
	uint64_t count,label,v;
	size_t n;
	unsigned seen=0;
	if(expect(&c,5,&count))return EPROTO;
	if(command==QCOM_KEYMINT_BEGIN){
		if(count!=1||expect(&c,0,&label)||label!=34||expect(&c,0,&v)||!v||c.at!=c.size)return EPROTO;
		op->handle=v;
		return 0;
	}
	if(count>(command==QCOM_KEYMINT_UPDATE?2U:1U))return EPROTO;
	for(uint64_t i=0;i<count;i++){
		if(expect(&c,0,&label))return EPROTO;
		if(label==36){
			if((seen&1)||read_bytes(&c,&p,&n)||n>sizeof(op->plaintext))return EPROTO;
			if(command==QCOM_KEYMINT_FINISH&&n)return EPROTO;
			if(command==QCOM_KEYMINT_UPDATE){memcpy(op->plaintext,p,n);op->plaintext_size=n;}
			seen|=1;
		}else if(label==37&&command==QCOM_KEYMINT_UPDATE){
			if((seen&2)||expect(&c,0,&v)||v!=QCOM_KEYMINT_ENCRYPTED_SIZE-12U)return EPROTO;
			seen|=2;
		}else return EPROTO;
	}
	if(c.at!=c.size||(command==QCOM_KEYMINT_UPDATE&&!(seen&2)))return EPROTO;
	return 0;
}

static bool boot_conversion_used;

static int convert_probe(qcom_qtee_session*s,uint32_t hal,const qcom_keymint_input*input,qcom_keymint_operation*op){
	cbor c={.data=op->request,.size=sizeof(op->request),.at=4};
	const uint8_t*p;
	uint64_t count,label;
	size_t size,n;
	int r;
	crypto_memzero(op->request,sizeof(op->request));
	qcom_qtee_write32(op->request,QCOM_KEYMINT_CONVERT);
	r=put(&c,5,1);
	if(!r)r=bytes(&c,23,op->plaintext,op->plaintext_size);
	crypto_memzero(op->plaintext,sizeof(op->plaintext));
	op->plaintext_size=0;
	if(!r&&__atomic_exchange_n(&boot_conversion_used,true,__ATOMIC_ACQ_REL))r=EBUSY;
	if(!r)r=send_request(s,hal,QCOM_KEYMINT_CONVERT,op->request,c.at,op->response,&size);
	crypto_memzero(op->request,sizeof(op->request));
	if(r)return r;
	c=(cbor){.data=op->response+8,.size=size};
	if(expect(&c,5,&count)||count!=1||expect(&c,0,&label)||label!=36||
		read_bytes(&c,&p,&n)||!n||c.at!=c.size)return EPROTO;
	if (input->metadata) {
		if (n != QCOM_KEYMINT_EPHEMERAL_SIZE)
			return EPROTO;
		log_debug("storage conversion returned bytes=%zu; private metadata continuation",n);
		return input->metadata(input->metadata_data,p,n);
	}
	log_debug("storage conversion returned bytes=%zu; output discarded",n);
	return 0;
}

int qcom_keymint_unwrap(qcom_qtee_session*s,uint32_t hal,const qcom_keymint_input*input,qcom_keymint_operation*op){
	static const uint32_t commands[]={QCOM_KEYMINT_BEGIN,QCOM_KEYMINT_UPDATE,QCOM_KEYMINT_FINISH};
	qcom_keymint_policy policy={0};
	size_t used,body_size;
	int r=EINVAL;
	if(!op)return EINVAL;
	crypto_memzero(op,sizeof(*op));
	if(!s||!input||!hal||!input->decrypt||input->encrypted_size!=QCOM_KEYMINT_ENCRYPTED_SIZE)goto out;
	if (input->metadata && (!input->convert || s->pool))
		goto out;
	r=qcom_keymint_parse_policy(input->blob,input->blob_size,&policy);
	if(r)goto out;
	if(!policy.decrypt_allowed){r=EPERM;goto out;}
	for(unsigned i=0;i<ARRAY_SIZE(commands);i++){
		uint32_t command=commands[i];
		crypto_memzero(op->request,sizeof(op->request));
		r=qcom_keymint_encode_operation(command,input,op->handle,op->request,sizeof(op->request),&used);
		if(!r){
			r=send_request(s,hal,command,op->request,used,op->response,&body_size);
			if(command==QCOM_KEYMINT_FINISH&&input->metadata)op->handle=0;
		}
		if(!r)r=operation_reply(command,op,body_size);
		crypto_memzero(op->response,sizeof(op->response));
		if(r)break;
	}
	if(!r){
		if(op->plaintext_size!=QCOM_KEYMINT_PLAIN_SIZE)r=EPROTO;
		else op->handle=0;
	}
	if(!r&&input->convert){
		log_debug("metadata decrypt authenticated bytes=%u; conversion probe",QCOM_KEYMINT_PLAIN_SIZE);
		r=convert_probe(s,hal,input,op);
	}
	crypto_memzero(op->plaintext,sizeof(op->plaintext));
	op->plaintext_size=0;
	if(!r&&!input->convert)log_debug("metadata decrypt authenticated bytes=%u; output discarded",QCOM_KEYMINT_PLAIN_SIZE);
	if (r && op->handle && !input->metadata && !s->poisoned && !s->stopped) {
		int cleanup=qcom_keymint_encode_operation(QCOM_KEYMINT_ABORT,input,op->handle,op->request,sizeof(op->request),&used);
		if(!cleanup)cleanup=send_request(s,hal,QCOM_KEYMINT_ABORT,op->request,used,op->response,&body_size);
		log_debug("operation abort cleanup_r=%d; no retry",cleanup);
	}
out:
	crypto_memzero(&policy,sizeof(policy));
	crypto_memzero(op,sizeof(*op));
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
	if(input->convert&&!input->decrypt)return EINVAL;
	if (input->metadata && (!input->convert || s->pool || !s->refuse_listeners))
		return EINVAL;
	if(input->decrypt&&input->encrypted_size!=QCOM_KEYMINT_ENCRYPTED_SIZE)return EINVAL;
	/* Parse privately; tags become reportable only after TA authentication. */
	if((r=qcom_keymint_parse_policy(input->blob,input->blob_size,&policy)))return r;
	if (input->metadata && !policy.decrypt_allowed) {
		r = EPERM;
		goto out;
	}
	qcom_qtee_write32(uid,150);
	s->phase="keymint-hal-open";
	r=qcom_qtee_invoke(s,app,0,args,0x1001,&result);
	if(!r&&(s->stopped||s->poisoned))r=ECANCELED;
	if(!r&&result)r=EREMOTEIO;
	if(r)goto out;
	hal=args[1].object;
	if(!hal){r=EPROTO;goto out;}
	if (!input->metadata) {
		r = send(s, hal, QCOM_KEYMINT_CONFIGURE, input);
		if (!r)
			r = send(s, hal, QCOM_KEYMINT_CHARACTERISTICS, input);
	}
	if (!r && !input->metadata) {
		for(unsigned level=0;level<2;level++)for(unsigned i=0;i<policy.count[level];i++)
			log_debug("authenticated characteristic level=%u tag=%#x",level,policy.tags[level][i]);
		log_debug("characteristics authenticated; policy_allowed=%u",policy.decrypt_allowed);
		if(!input->decrypt)log_debug("characteristics gate complete; no operation started");
	}
	if (!r && input->decrypt) {
		qcom_keymint_operation *operation;

		if (!policy.decrypt_allowed) {
			r = EPERM;
			goto out;
		}
		operation = malloc(sizeof(*operation));
		if (!operation) {
			r = ENOMEM;
			goto out;
		}
		r = qcom_keymint_unwrap(s, hal, input, operation);
		free(operation);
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
