/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "keymint-decrypt-test"
#include"../../drivers/soc/firmware/qcom-qtee/keymint.h"
#include"../../drivers/soc/firmware/qcom-qtee/qcom-qtee-ram.h"
#include"../../drivers/soc/firmware/qcom-qtee/qcom-qtee-rpmb.h"
#include<kernel/core/cmdline.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define TEST_HANDLE 0x123456789abcdef0ULL

typedef struct test_cbor{
	uint8_t data[QCOM_KEYMINT_LIMIT];
	size_t size;
}test_cbor;

enum failure{
	SUCCESS,AUTH_FAIL,PARTIAL,UPGRADE_CONFIG,UPGRADE_CHARS,UPGRADE_BEGIN,
	UPGRADE_UPDATE,UPGRADE_FINISH,ABORT_GONE,BAD_BEGIN,BAD_UPDATE,TRUNC_UPDATE,
	EXTRA_FINISH,SHORT_OUTPUT,WRITE_REQUEST,BAD_HANDLE,UNKNOWN_UPDATE,IO_FAIL,
	CUT_UPDATE,TRAIL_FINISH,INVALID_BLOB,
	CONVERT_WRITE,CONVERT_RESULT,CONVERT_MORE,CONVERT_UPGRADE,CONVERT_BAD,
	CONVERT_EMPTY,CONVERT_LONG,CONVERT_TRAIL,CONVERT_SHORT,
};

typedef struct decrypt_mock{
	qcom_qtee_session*session;
	qcom_keymint_operation*operation;
	const qcom_keymint_input*input;
	enum failure failure;
	uint32_t commands[8],memory,listener;
	unsigned sends,releases,replies,physical,pending;
	bool bad, quarantined, abort_wiped, converted_private, metadata_query;
	unsigned continuations;
	int continuation_error;
	uint8_t*shared;
	rpmb_device device;
	qcom_qtee_rpmb rpmb;
}decrypt_mock;

static bool empty(const void*data,size_t size){
	const uint8_t*p=data;
	for(size_t i=0;i<size;i++)if(p[i])return false;
	return true;
}

static void number(test_cbor*w,unsigned type,uint64_t v){
	unsigned n=v<24?0:v<=UINT8_MAX?1:v<=UINT16_MAX?2:v<=UINT32_MAX?4:8;
	w->data[w->size++]=(type<<5)|(n?(n==1?24:n==2?25:n==4?26:27):v);
	for(unsigned i=n;i;i--)w->data[w->size++]=v>>((i-1U)*8U);
}

static void blob(test_cbor*w,const void*data,size_t size){
	number(w,2,size);
	memcpy(w->data+w->size,data,size);
	w->size+=size;
}

/* All keyblob and plaintext bytes in this fixture are synthetic. */
static void input(qcom_keymint_input*in,unsigned mutation){
	static const uint32_t tags[]={0x20000001,0x10000002,0x30000003,0x20000004,
		0x20000006,0x30000008,0x700001f7,0x7000012f};
	static const uint32_t extra[]={0x30000195,0x30000194,0x30000193,0x70000131,
		0x700001fd,0xa00001f6,0x30009000,0x10000002};
	static test_cbor chars,key;
	static const uint8_t zero[32]={0};
	chars=(test_cbor){0},key=(test_cbor){0};
	*in=(qcom_keymint_input){.os_version=170000,.os_patch=202608,.vendor_patch=20260201,
		.decrypt=true,.encrypted_size=QCOM_KEYMINT_ENCRYPTED_SIZE};
	memset(in->appid,0x61,sizeof(in->appid));
	memset(in->encrypted,0x42,sizeof(in->encrypted));
	number(&chars,5,2);
	number(&chars,0,0);number(&chars,5,mutation==20||mutation==24?1:0);
	if(mutation==20||mutation==24){
		number(&chars,0,mutation==20?0x700001f7:0x30000195);
		number(&chars,mutation==20?7:0,mutation==20?21:1);
	}
	number(&chars,0,1);number(&chars,5,ARRAY_SIZE(tags)+((mutation>=9&&mutation<=16)||mutation==21?1:0));
	for(unsigned i=0;i<ARRAY_SIZE(tags);i++){
		number(&chars,0,tags[i]);
		if(i==0){
			number(&chars,4,mutation==3?1:2);
			number(&chars,0,mutation==17?1:0);
			if(mutation!=3)number(&chars,0,mutation==22?3:1);
		}else if(i==3||i==4){
			number(&chars,4,mutation==23&&i==4?0:1);
			if(mutation!=23||i!=4)number(&chars,0,i==3?(mutation==4?2:32):(mutation==5?64:1));
		}else if(i==6||i==7)number(&chars,7,mutation==(i==6?7U:8U)?20:21);
		else if(i==1&&mutation==18)blob(&chars,zero,1);
		else if(i==5&&mutation==19)number(&chars,7,21);
		else number(&chars,0,i==1?(mutation==1?1:32):i==2?(mutation==2?128:256):(mutation==6?96:128));
	}
	if(mutation>=9&&mutation<=16){number(&chars,0,extra[mutation-9]);number(&chars,0,mutation==16?32:1);}
	if(mutation==21){number(&chars,0,0x100002be);number(&chars,0,2);}
	number(&key,4,5);number(&key,0,0x4b4d4b44);number(&key,0,0x500000001ULL);
	number(&key,0,1);blob(&key,chars.data,chars.size);number(&key,4,4);
	blob(&key,zero,0);blob(&key,zero,12);blob(&key,zero,32);blob(&key,zero,16);
	memcpy(in->blob,key.data,key.size);in->blob_size=key.size;
}

static int alloc(void*data,qcom_qtee_buffer*b){
	(void)data;
	b->size=QCOM_QTEE_BUFFER_SIZE,b->data=zalloc(b->size),b->address=(uintptr_t)b->data;
	return b->data?0:ENOMEM;
}

static int release(void*data,qcom_qtee_buffer*b){
	(void)data;
	free(b->data);*b=(qcom_qtee_buffer){0};
	return 0;
}

static int ram_alloc(void*data,size_t size,qcom_qtee_buffer*b){
	decrypt_mock*m=data;
	b->size=round_up(size,4096),b->data=zalloc(b->size),b->address=0x10000000U;
	m->shared=b->data;
	return b->data?0:ENOMEM;
}

static int info(void*data,rpmb_info*out){
	(void)data;
	*out=(rpmb_info){.blocks_512=32768,.reliable_write_count=64};
	return 0;
}

static int physical(void*data,bool send,void*buffer,size_t size){
	decrypt_mock*m=data;
	m->physical++;
	if(m->input->convert&&m->pending==1){
		const uint8_t*p=buffer;
		if(size!=512||m->physical!=(send?1U:2U))m->bad=true;
		if(send){
			if(p[510]||p[511]!=4||p[504]||p[505]!=32||p[506]||p[507]!=1)m->bad=true;
		}else memset(buffer,0x5a,size);
		return 0;
	}
	m->bad=true;
	return EIO;
}

static int listener(void*data,void*buffer,size_t size){
	decrypt_mock*m=data;
	return qcom_qtee_rpmb_dispatch(&m->rpmb,buffer,size);
}

static void check_request(decrypt_mock*m,uint32_t command,const uint8_t*p,size_t size){
	static test_cbor expected;
	const qcom_keymint_input*in=m->input;
	static const uint8_t begin[]={0xa8,0x16,6,
		0x1a,0x20,0,0,1,1,0x1a,0x20,0,0,4,0x18,0x20,
		0x1a,0x20,0,0,6,1,0x1a,0x30,0,3,0xeb,0x18,0x80,
		0x3a,0x6f,0xff,0xfc,0x16,0x4c};
	static const uint8_t appid[]={0x3a,0x6f,0xff,0xfd,0xa6,0x58,0x40};
	static const uint8_t handle[]={0x18,0x22,0x1b,0x12,0x34,0x56,0x78,0x9a,0xbc,0xde,0xf0};
	expected=(test_cbor){0};
	if(command==QCOM_KEYMINT_CONVERT){
		static const uint8_t prefix[]={0xa1,0x17,0x58,0xfe};
		memcpy(expected.data,prefix,sizeof(prefix));expected.size=sizeof(prefix);
		memset(expected.data+expected.size,0x5a,254);expected.size+=254;
		if(!in->convert||m->sends<2||m->commands[m->sends-2]!=QCOM_KEYMINT_FINISH)m->bad=true;
		if(m->operation)m->converted_private=!m->operation->handle&&
			empty(m->operation->plaintext,sizeof(m->operation->plaintext));
	}else if(command==QCOM_KEYMINT_BEGIN){
		memcpy(expected.data,begin,sizeof(begin));expected.size=sizeof(begin);
		memcpy(expected.data+expected.size,in->encrypted,12);expected.size+=12;
		memcpy(expected.data+expected.size,appid,sizeof(appid));expected.size+=sizeof(appid);
		memcpy(expected.data+expected.size,in->appid,64);expected.size+=64;
		number(&expected,0,23);blob(&expected,in->blob,in->blob_size);
	}else{
		expected.data[expected.size++]=command==QCOM_KEYMINT_UPDATE?0xa3:command==QCOM_KEYMINT_FINISH?0xa2:0xa1;
		memcpy(expected.data+expected.size,handle,sizeof(handle));expected.size+=sizeof(handle);
		if(command!=QCOM_KEYMINT_ABORT){number(&expected,0,22);number(&expected,0,0);}
		if(command==QCOM_KEYMINT_UPDATE){number(&expected,0,35);blob(&expected,in->encrypted+12,270);}
	}
	if(size!=expected.size+4||memcmp(p+4,expected.data,expected.size))m->bad=true;
}

static void callback(decrypt_mock*m,unsigned phase){
	bool read=phase==1,result=m->failure==CONVERT_RESULT;
	unsigned count=read||result?1:2;
	memset(m->shared,0,QCOM_QTEE_RPMB_SIZE);
	qcom_qtee_write32(m->shared,read||result?0x102:0x103);
	qcom_qtee_write32(m->shared+4,count);qcom_qtee_write32(m->shared+12,24);
	if(!read&&!result){qcom_qtee_write32(m->shared+8,512);qcom_qtee_write32(m->shared+20,2);}
	for(unsigned i=0;i<count;i++){
		uint8_t*f=m->shared+24+i*512;
		if(read){f[505]=32;f[507]=1;f[511]=4;}else if(result)f[511]=5;
		else{
			memset(f+196,0x6b,304);
			f[500]=0x10;f[501]=0x20;f[502]=0x30;f[503]=0x40;
			f[504]=0x12;f[505]=0x34+i;f[507]=2;f[511]=3;
		}
	}
	uint8_t*cb=m->session->out.data;
	memset(cb,0,m->session->out.size);
	qcom_qtee_write32(cb+4,m->listener);qcom_qtee_write32(cb+12,0x4020);
	qcom_qtee_write32(cb+16,64);qcom_qtee_write32(cb+20,16);
	qcom_qtee_write32(cb+24,80);qcom_qtee_write32(cb+28,4);
	m->pending=phase;
}

static int call(void*data,const qcom_scm_desc*d,qcom_scm_res*r){
	decrypt_mock*m=data;
	uint8_t*p=m->session->in.data;
	uint32_t object=qcom_qtee_read32(p),op=qcom_qtee_read32(p+4),counts=qcom_qtee_read32(p+8);
	static test_cbor body;
	*r=(qcom_scm_res){0};
	if(d->owner!=50||d->svc!=6)m->bad=true;
	if(d->cmd==1){
		m->replies++;
		int32_t wanted=m->pending==1?0:QCOM_QTEE_UNAVAILABLE;
		if((int32_t)qcom_qtee_read32(m->session->out.data)!=wanted)m->bad=true;
		if(m->pending==1){
			if(m->physical!=2||m->rpmb.reads!=1||qcom_qtee_read32(m->shared+8)!=512)m->bad=true;
			callback(m,2);r->result[0]=3;return 0;
		}
		if(m->pending==2&&m->failure==CONVERT_MORE){callback(m,3);r->result[0]=3;return 0;}
		memset(m->session->out.data,0,m->session->out.size);
		if(m->pending==2){
			uint8_t*out=p+qcom_qtee_read32(p+20);
			if((int32_t)qcom_qtee_read32(m->shared+4)!=-EROFS||
				qcom_qtee_read32(m->shared+8)||!empty(m->shared+20,QCOM_QTEE_RPMB_SIZE-20))m->bad=true;
			qcom_qtee_write32(out,(uint32_t)-1000);qcom_qtee_write32(out+4,1);out[8]=0xa0;
			qcom_qtee_write32(p+24,9);m->pending=0;
		}
		return 0;
	}
	if(d->cmd!=2){m->bad=true;return EIO;}
	if (m->metadata_query) {
		if (object == QCOM_QTEE_ROOT && op == 5 && counts == 0x1100) {
			qcom_qtee_write32(p + 20, 11);
			return 0;
		}
		if (object == 11 && op == 0 && counts == 0x1001) {
			if (qcom_qtee_read32(p + qcom_qtee_read32(p + 12)) != 151)
				m->bad = true;
			qcom_qtee_write32(p + 20, 12);
			return 0;
		}
		if (object == 12 && op == 0 && counts == 0x1001) {
			if (qcom_qtee_read32(p + 16) != 11 ||
			    memcmp(p + qcom_qtee_read32(p + 12), "keymaster64", 11))
				m->bad = true;
			qcom_qtee_write32(p + 20, 77);
			return 0;
		}
		if ((object == 77 || object == 12 || object == 11) && op == 0xffff && !counts) {
			m->releases++;
			return 0;
		}
	}
	if(object==77&&op==0&&counts==0x1001){
		if(qcom_qtee_read32(p+qcom_qtee_read32(p+12))!=150)m->bad=true;
		qcom_qtee_write32(p+20,9);return 0;
	}
	if(object==9&&op==0xffff&&!counts){m->releases++;return 0;}
	if(object!=9||op||counts!=0x11){m->bad=true;return EIO;}
	const uint8_t*request=p+qcom_qtee_read32(p+12);
	uint32_t command=qcom_qtee_read32(request);
	uint8_t*out=p+qcom_qtee_read32(p+20);
	if(m->sends>=ARRAY_SIZE(m->commands)){m->bad=true;return EIO;}
	m->commands[m->sends++]=command;
	if(command==QCOM_KEYMINT_BEGIN||command==QCOM_KEYMINT_UPDATE||command==QCOM_KEYMINT_FINISH||command==QCOM_KEYMINT_ABORT||command==QCOM_KEYMINT_CONVERT)
		check_request(m,command,request,qcom_qtee_read32(p+16));
	else if(command!=QCOM_KEYMINT_CONFIGURE&&command!=QCOM_KEYMINT_CHARACTERISTICS)m->bad=true;
	if(command==QCOM_KEYMINT_CONVERT&&(m->failure==CONVERT_WRITE||m->failure==CONVERT_RESULT||m->failure==CONVERT_MORE)){
		callback(m,1);r->result[0]=3;return 0;
	}
	if(command==QCOM_KEYMINT_UPDATE&&m->failure==IO_FAIL)return EIO;
	if(command==QCOM_KEYMINT_UPDATE&&m->failure==WRITE_REQUEST){
		if (m->metadata_query) {
			uint8_t *cb = m->session->out.data;

			qcom_qtee_write32(cb + 4, QCOM_QTEE_NS_BIT | 1U);
			qcom_qtee_write32(cb + 12, 0x4020);
			qcom_qtee_write32(cb + 16, 64);
			qcom_qtee_write32(cb + 20, 16);
			qcom_qtee_write32(cb + 24, 80);
			qcom_qtee_write32(cb + 28, 4);
			r->result[0] = 3;
			return 0;
		}
		memset(m->shared,0,QCOM_QTEE_RPMB_SIZE);
		qcom_qtee_write32(m->shared,0x102);qcom_qtee_write32(m->shared+4,1);
		qcom_qtee_write32(m->shared+12,24);m->shared[24+507]=1;m->shared[24+511]=3;
		uint8_t*cb=m->session->out.data;
		qcom_qtee_write32(cb+4,m->listener);qcom_qtee_write32(cb+12,0x4020);
		qcom_qtee_write32(cb+16,64);qcom_qtee_write32(cb+20,16);
		qcom_qtee_write32(cb+24,80);qcom_qtee_write32(cb+28,4);
		r->result[0]=3;return 0;
	}
	int32_t status=0;
	if((command==QCOM_KEYMINT_CONFIGURE&&m->failure==UPGRADE_CONFIG)||
		(command==QCOM_KEYMINT_CHARACTERISTICS&&m->failure==UPGRADE_CHARS)||
		(command==QCOM_KEYMINT_BEGIN&&m->failure==UPGRADE_BEGIN)||
		(command==QCOM_KEYMINT_UPDATE&&m->failure==UPGRADE_UPDATE)||
		(command==QCOM_KEYMINT_FINISH&&m->failure==UPGRADE_FINISH))status=-62;
	if(command==QCOM_KEYMINT_FINISH&&m->failure==AUTH_FAIL)status=-30;
	if(command==QCOM_KEYMINT_ABORT&&m->failure==ABORT_GONE)status=-28;
	if(command==QCOM_KEYMINT_BEGIN&&m->failure==INVALID_BLOB)status=-33;
	if(command==QCOM_KEYMINT_CONVERT&&m->failure==CONVERT_UPGRADE)status=-62;
	body=(test_cbor){0};
	if(command==QCOM_KEYMINT_BEGIN){
		number(&body,5,1);number(&body,0,34);number(&body,0,m->failure==BAD_BEGIN?0:TEST_HANDLE);
		if(m->failure==BAD_HANDLE){memset(body.data+4,0,8);body.data[11]=1;}
	}else if(command==QCOM_KEYMINT_UPDATE){
		uint8_t plain[QCOM_KEYMINT_PLAIN_SIZE];
		memset(plain,0x5a,sizeof(plain));
		number(&body,5,m->failure==BAD_UPDATE?3:2);number(&body,0,36);
		blob(&body,plain,sizeof(plain)-(m->failure==SHORT_OUTPUT?1U:0U));
		if(m->failure==BAD_UPDATE){number(&body,0,36);blob(&body,plain,0);}
		number(&body,0,m->failure==UNKNOWN_UPDATE?35:37);
		number(&body,0,m->failure==PARTIAL||m->failure==ABORT_GONE?269:270);
	}else if(command==QCOM_KEYMINT_FINISH){
		if(m->operation){
			m->quarantined=m->operation->plaintext_size>0;
			for(size_t i=0;i<m->operation->plaintext_size;i++)
				if(m->operation->plaintext[i]!=0x5a)m->bad=true;
		}
		number(&body,5,m->failure==EXTRA_FINISH?1:0);
		if(m->failure==EXTRA_FINISH){number(&body,0,36);blob(&body,"x",1);}
		if(m->failure==TRAIL_FINISH)number(&body,0,0);
	}else if(command==QCOM_KEYMINT_CONVERT){
		static const uint8_t wrapped[100]={0x7e};
		number(&body,5,1);number(&body,0,m->failure==CONVERT_BAD?35:36);
		if(m->failure==CONVERT_LONG)number(&body,2,4096);
		else blob(&body,wrapped,m->failure==CONVERT_EMPTY?0:m->failure==CONVERT_SHORT?99:sizeof(wrapped));
		if(m->failure==CONVERT_TRAIL)number(&body,0,0);
	}else if(command==QCOM_KEYMINT_ABORT&&m->operation)
		m->abort_wiped=empty(m->operation->plaintext,sizeof(m->operation->plaintext));
	qcom_qtee_write32(out,(uint32_t)status);
	if(command==QCOM_KEYMINT_UPDATE&&m->failure==CUT_UPDATE)body.size--;
	qcom_qtee_write32(out+4,command==QCOM_KEYMINT_UPDATE&&m->failure==TRUNC_UPDATE?UINT32_MAX:body.size);
	memcpy(out+8,body.data,body.size);qcom_qtee_write32(p+24,8+body.size);
	return 0;
}

static const qcom_qtee_ops ops={.alloc=alloc,.free=release,.call=call};
static const qcom_qtee_ram_ops ram_ops={.alloc=ram_alloc,.free=release};

static int metadata(void*data,const uint8_t*wrapped,size_t size){
	decrypt_mock*m=data;
	m->continuations++;
	if (size != 100 || wrapped[0] != 0x7e || !empty(wrapped + 1, 99) ||
	    (m->operation && (m->operation->handle ||
	     !empty(m->operation->plaintext, sizeof(m->operation->plaintext)) ||
	     !empty(m->operation->request, sizeof(m->operation->request)))) ||
	    m->sends != 4 || m->commands[2] != QCOM_KEYMINT_FINISH ||
	    m->commands[3] != QCOM_KEYMINT_CONVERT)
		m->bad = true;
	return m->continuation_error;
}

static int qcom_keymint_decrypt_selftest(void){
	static qcom_keymint_input in;
	static qcom_keymint_operation operation;
	static qcom_keymint_policy policy;
	static qcom_qtee_session session;
	static decrypt_mock mock;
	static uint8_t wire[QCOM_KEYMINT_LIMIT];
	unsigned passed=0,failed=0;
	size_t used;
	#define check(c,w) do{if(c)passed++;else{failed++;log_error("FAIL: %s",w);}}while(0)
	input(&in,0);
	check(!qcom_keymint_parse_policy(in.blob,in.blob_size,&policy)&&policy.decrypt_allowed,"typed AES GCM policy accepts the reviewed existing key");
	for(unsigned mutation=1;mutation<=24;mutation++){
		input(&in,mutation);
		check(qcom_keymint_parse_policy(in.blob,in.blob_size,&policy)||!policy.decrypt_allowed,
			"reject changed values, duplicates, auth, usage, velocity and unknown policy");
		mock=(decrypt_mock){.session=&session,.input=&in};
		check(!qcom_qtee_session_open(&session,&ops,&mock),"open policy mock");
		check(qcom_keymint_gate(&session,77,&in)!=0&&mock.sends<=2&&!mock.bad,
			"policy rejection cannot reach BEGIN after authentication");
		check(!qcom_qtee_session_close(&session),"close policy mock");
	}
	input(&in,0);
	static const uint32_t forbidden[]={0x311d,0x3109,0x210b,0x2117,0x2116,0x2109};
	for(unsigned i=0;i<ARRAY_SIZE(forbidden);i++)
		check(qcom_keymint_encode_operation(forbidden[i],&in,0,wire,sizeof(wire),&used)==EPERM&&!used,
			"operation encoder cannot add conversion, generate, import or upgrade");
	check(!qcom_keymint_encode_operation(QCOM_KEYMINT_BEGIN,&in,0,wire,sizeof(wire),&used),"encode bounded BEGIN");
	mock=(decrypt_mock){.input=&in};
	check_request(&mock,QCOM_KEYMINT_BEGIN,wire,used);
	check(!mock.bad,"BEGIN matches the client signed NONCE and APPLICATION_ID labels within six parameters");
	for(size_t n=4;n<used;n++){
		size_t short_used=99;
		check(qcom_keymint_encode_operation(QCOM_KEYMINT_BEGIN,&in,0,wire,n,&short_used)==EMSGSIZE&&!short_used,
			"no truncated BEGIN request can be published");
	}
	check(qcom_keymint_encode_operation(QCOM_KEYMINT_UPDATE,&in,0,wire,sizeof(wire),&used)==EINVAL,
		"never invent a missing operation handle");
	in.encrypted_size--;
	mock=(decrypt_mock){.session=&session,.input=&in};
	check(!qcom_qtee_session_open(&session,&ops,&mock),"open malformed input mock");
	check(qcom_keymint_gate(&session,77,&in)==EINVAL&&!mock.sends,"reject a truncated encrypted file before any TA command");
	check(!qcom_qtee_session_close(&session),"close malformed input mock");
	for(unsigned failure=SUCCESS;failure<=INVALID_BLOB;failure++){
		input(&in,0);
		mock=(decrypt_mock){.session=&session,.input=&in,.failure=failure};
		check(!qcom_qtee_session_open(&session,&ops,&mock),"open operation mock");
		if(failure==WRITE_REQUEST){
			mock.device.get_info=info;
			check(!rpmb_reader_init(&mock.device.reader,physical,&mock)&&!qcom_qtee_rpmb_init(&mock.rpmb,&mock.device)&&
				!qcom_qtee_pool_create(&session.pool,&ram_ops,&mock)&&
				!qcom_qtee_ram_create_shared(session.pool,QCOM_QTEE_RPMB_SIZE,&mock.memory)&&
				!qcom_qtee_listener_create(session.pool,QCOM_QTEE_LISTENER_RPMB,&mock.listener)&&
				!qcom_qtee_listener_bind(session.pool,mock.listener,mock.memory,listener,&mock),"bind the real write-refusing listener");
		}
		int r=qcom_keymint_gate(&session,77,&in);
		bool abort=failure!=SUCCESS&&failure!=UPGRADE_CONFIG&&failure!=UPGRADE_CHARS&&
			failure!=UPGRADE_BEGIN&&failure!=BAD_BEGIN&&failure!=BAD_HANDLE&&failure!=WRITE_REQUEST&&failure!=IO_FAIL&&failure!=INVALID_BLOB;
		check((failure?r!=0:r==0)&&!mock.bad,"approved sequence handles fake TA success and failures");
		check((mock.sends&&mock.commands[mock.sends-1]==QCOM_KEYMINT_ABORT)==abort,
			"at most one ABORT is used only for a known handle on a healthy session");
		unsigned aborts=0,updates=0;
		for(unsigned j=0;j<mock.sends;j++){
			aborts+=mock.commands[j]==QCOM_KEYMINT_ABORT;
			updates+=mock.commands[j]==QCOM_KEYMINT_UPDATE;
		}
		check(aborts==(abort?1U:0U)&&updates<=1,"errors cannot duplicate ABORT or retry UPDATE");
		if(failure==SUCCESS)check(mock.sends==5&&mock.commands[0]==QCOM_KEYMINT_CONFIGURE&&
			mock.commands[1]==QCOM_KEYMINT_CHARACTERISTICS&&mock.commands[2]==QCOM_KEYMINT_BEGIN&&
			mock.commands[3]==QCOM_KEYMINT_UPDATE&&mock.commands[4]==QCOM_KEYMINT_FINISH,"success is exactly five commands with one UPDATE");
		if(failure==INVALID_BLOB)check(mock.sends==3&&mock.commands[2]==QCOM_KEYMINT_BEGIN&&!updates&&!aborts,
			"invalid key blob at BEGIN stops without UPDATE, FINISH or ABORT");
		if(failure==WRITE_REQUEST){
			check(session.stopped&&mock.rpmb.stopped&&mock.rpmb.requests==1&&!mock.physical&&
				mock.replies==1&&!mock.releases&&mock.sends==4,"write request is refused before IO and no ABORT or RELEASE follows");
			check(!qcom_qtee_object_release(session.pool,mock.listener)&&!qcom_qtee_object_release(session.pool,mock.memory)&&
				!qcom_qtee_pool_destroy(session.pool),"release quiesced fake listener resources");
			session.pool=NULL;
		}
		if(failure==IO_FAIL){
			check(session.poisoned&&!mock.releases&&mock.sends==4&&qcom_qtee_session_close(&session)==EBUSY,
				"ambiguous transport retains buffers and forbids ABORT and RELEASE");
			/* This fake has no DMA; quiesce it only after checking retention. */
			session.poisoned=false;
		}
		check(!qcom_qtee_session_close(&session),"close completed fake transport");
	}
	static const unsigned wipe_cases[]={SUCCESS,AUTH_FAIL,PARTIAL,UPGRADE_BEGIN,UPGRADE_UPDATE,
		UPGRADE_FINISH,ABORT_GONE,BAD_BEGIN,BAD_UPDATE,TRUNC_UPDATE,EXTRA_FINISH,SHORT_OUTPUT,
		BAD_HANDLE,UNKNOWN_UPDATE,CUT_UPDATE,TRAIL_FINISH,INVALID_BLOB};
	for(unsigned i=0;i<ARRAY_SIZE(wipe_cases);i++){
		mock=(decrypt_mock){.session=&session,.input=&in,.operation=&operation,.failure=wipe_cases[i]};
		check(!qcom_qtee_session_open(&session,&ops,&mock),"open private quarantine mock");
		memset(&operation,0xa5,sizeof(operation));
		int r=qcom_keymint_unwrap(&session,9,&in,&operation);
		check((wipe_cases[i]?r!=0:r==0)&&!mock.bad&&empty(&operation,sizeof(operation)),
			"every operation exit wipes the entire private context including plaintext and handle");
		if(wipe_cases[i]==SUCCESS||wipe_cases[i]==AUTH_FAIL)check(mock.quarantined,
			"UPDATE plaintext remains private and present only while FINISH authenticates");
		if(mock.sends&&mock.commands[mock.sends-1]==QCOM_KEYMINT_ABORT)check(mock.abort_wiped,"plaintext is wiped before error cancellation");
		check(empty(session.in.data,session.in.size)&&empty(session.out.data,session.out.size),"returned transport copies are wiped after the last sendCmd");
		check(!qcom_qtee_session_close(&session),"close quarantine mock");
	}
	static const unsigned convert_cases[]={SUCCESS,AUTH_FAIL,UPGRADE_BEGIN,CONVERT_WRITE,CONVERT_RESULT,
		CONVERT_MORE,CONVERT_UPGRADE,CONVERT_BAD,CONVERT_EMPTY,CONVERT_LONG,CONVERT_TRAIL};
	unsigned vector=0,index=0;
	char selected[16];
	if(cmdline_get_value(selected,sizeof(selected),"keymint_test_vector")){
		char*end=NULL;
		unsigned long n=strtoul(selected,&end,10);
		if(!n||n>47||*end)return EINVAL;
		vector=n;
	}
	for(unsigned direct=0;direct<2;direct++)for(unsigned i=0;i<ARRAY_SIZE(convert_cases);i++){
		if(++index!=vector)continue;
		unsigned failure=convert_cases[i];
		bool callback_case=failure==CONVERT_WRITE||failure==CONVERT_RESULT||failure==CONVERT_MORE;
		bool before=failure==AUTH_FAIL||failure==UPGRADE_BEGIN;
		input(&in,0);in.convert=true;
		memset(&operation,0xa5,sizeof(operation));
		mock=(decrypt_mock){.session=&session,.input=&in,.operation=direct?&operation:NULL,.failure=failure};
		check(!qcom_qtee_session_open(&session,&ops,&mock),"open conversion probe mock");
		if(callback_case){
			mock.device.get_info=info;
			check(!rpmb_reader_init(&mock.device.reader,physical,&mock)&&!qcom_qtee_rpmb_init(&mock.rpmb,&mock.device)&&
				!qcom_qtee_pool_create(&session.pool,&ram_ops,&mock)&&
				!qcom_qtee_ram_create_shared(session.pool,QCOM_QTEE_RPMB_SIZE,&mock.memory)&&
				!qcom_qtee_listener_create(session.pool,QCOM_QTEE_LISTENER_RPMB,&mock.listener)&&
				!qcom_qtee_listener_bind(session.pool,mock.listener,mock.memory,listener,&mock),"bind RO listener for conversion callbacks");
		}
		int r=direct?qcom_keymint_unwrap(&session,9,&in,&operation):qcom_keymint_gate(&session,77,&in);
		unsigned converts=0,aborts=0;
		for(unsigned j=0;j<mock.sends;j++){
			converts+=mock.commands[j]==QCOM_KEYMINT_CONVERT;
			aborts+=mock.commands[j]==QCOM_KEYMINT_ABORT;
		}
		check((failure?r!=0:r==0)&&!mock.bad,"conversion accepts only a complete bounded response after authenticated FINISH");
		check(converts==(before?0U:1U)&&aborts==(failure==AUTH_FAIL?1U:0U),
			"conversion is never reached before GCM success and has no ABORT or retry");
		if(!before)check(mock.sends==(direct?4U:6U)&&mock.commands[mock.sends-1]==QCOM_KEYMINT_CONVERT,
			"exactly one private storage conversion follows the approved decrypt sequence");
		if(direct){
			check(empty(&operation,sizeof(operation)),"all conversion exits wipe plaintext, wrapped output, requests and handle");
			if(!before)check(mock.quarantined&&mock.converted_private,
				"authenticated plaintext is encoded unchanged then wiped before the conversion SMC");
		}
		if(callback_case){
			check(session.stopped&&mock.rpmb.stopped&&mock.rpmb.requests==2&&mock.rpmb.reads==1&&
				mock.physical==2&&mock.replies==2&&!mock.releases&&session.callbacks==2,
				"conversion READ completes but write or result-read is refused before IO and no further invoke follows");
			int32_t result;
			unsigned sends=mock.sends;
			check(qcom_qtee_invoke(&session,9,0,NULL,0,&result)&&mock.sends==sends,
				"stopped conversion cannot start another object invocation");
			if(failure==CONVERT_MORE){
				check(session.poisoned&&qcom_qtee_session_close(&session)==EBUSY,
					"unexpected post-refusal callback is not serviced and retains transport buffers");
				/* This fixture has no DMA; quiesce after checking retention. */
				session.poisoned=false;
			}else check(empty(session.in.data,session.in.size)&&empty(session.out.data,session.out.size),
				"completed refusal replies are scrubbed after final status is decoded");
			check(!qcom_qtee_object_release(session.pool,mock.listener)&&!qcom_qtee_object_release(session.pool,mock.memory)&&
				!qcom_qtee_pool_destroy(session.pool),"release quiesced synthetic conversion listener");
			session.pool=NULL;
		}
		check(!qcom_qtee_session_close(&session),"close conversion probe mock");
	}
	static const unsigned metadata_cases[]={SUCCESS,AUTH_FAIL,UPGRADE_FINISH,EXTRA_FINISH,TRAIL_FINISH,SHORT_OUTPUT,
		CONVERT_UPGRADE,CONVERT_BAD,CONVERT_EMPTY,CONVERT_LONG,CONVERT_TRAIL,CONVERT_SHORT};
	for(unsigned i=0;i<ARRAY_SIZE(metadata_cases);i++)for(unsigned fail=0;fail<2;fail++){
		if(++index!=vector)continue;
		input(&in,0);in.convert=true;in.metadata=metadata;in.metadata_data=&mock;
		mock=(decrypt_mock){.session=&session,.input=&in,.operation=&operation,
			.failure=metadata_cases[i],.continuation_error=fail?EIO:0};
		check(!qcom_qtee_session_open(&session,&ops,&mock),"open private metadata continuation mock");
		int r=qcom_keymint_unwrap(&session,9,&in,&operation);
		check((r!=0)==(metadata_cases[i]!=SUCCESS||fail)&&!mock.bad&&empty(&operation,sizeof(operation)),
			"metadata continuation receives exactly 100 bytes only after authenticated conversion and wipes all scratch");
		check(mock.continuations==(metadata_cases[i]==SUCCESS?1U:0U),"no continuation for malformed output or failed GCM");
		for(unsigned j=0;j<mock.sends;j++)check(mock.commands[j]!=QCOM_KEYMINT_ABORT,
			"metadata FINISH retires the handle even on authentication or reply failure; no ABORT follows");
		if(metadata_cases[i]==SUCCESS)check(mock.sends==4&&mock.commands[3]==QCOM_KEYMINT_CONVERT,
			"metadata install failure has no ABORT, extra KeyMint call or retry");
		check(!qcom_qtee_session_close(&session),"close metadata continuation mock");
	}
	static const enum failure query_cases[] = { SUCCESS, PARTIAL, WRITE_REQUEST };

	for (unsigned int i = 0; i < ARRAY_SIZE(query_cases); i++) {
		int r;

		if(query_cases[i]==SUCCESS?vector!=47:vector!=0)continue;
		input(&in, 0);
		in.convert = true;
		in.metadata = metadata;
		in.metadata_data = &mock;
		mock = (decrypt_mock){
			.session = &session, .input = &in, .metadata_query = true,
			.failure = query_cases[i],
		};
		check(!qcom_qtee_session_open(&session, &ops, &mock), "open metadata query mock");
		r = qcom_qtee_metadata_query(&session, &in);
		check(!mock.bad && !mock.physical && mock.commands[0] == QCOM_KEYMINT_BEGIN &&
		      mock.commands[1] == QCOM_KEYMINT_UPDATE,
		      "metadata query skips RPMB listener registration and KeyMint configure");
		if (query_cases[i] == SUCCESS)
			check(!r && mock.sends == 4 && mock.continuations == 1 &&
			      mock.releases == 4,
			      "authenticated conversion reaches exactly one continuation");
		else
			check(r && !mock.continuations && mock.sends == 2,
			      "failed UPDATE cannot issue FINISH, CONVERT, or ABORT");
		if (query_cases[i] == WRITE_REQUEST)
			check(r == EROFS && session.stopped && mock.replies == 1 && !mock.releases,
			      "listener refusal stops all later invocations");
		check(!qcom_qtee_session_close(&session), "close metadata query mock");
	}
	if(vector)log_info("KeyMint vector %u/47: %u passed, %u failed",vector,passed,failed);
	input(&in,0);in.convert=true;in.decrypt=false;
	mock=(decrypt_mock){.session=&session,.input=&in};
	check(!qcom_qtee_session_open(&session,&ops,&mock),"open invalid conversion mode mock");
	check(qcom_keymint_gate(&session,77,&in)==EINVAL&&!mock.sends,"conversion cannot bypass the authenticated decrypt mode");
	check(!qcom_qtee_session_close(&session),"close invalid conversion mode mock");
	log_info("=== Qualcomm KeyMint decrypt self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_keymint_decrypt,"qcom-keymint-decrypt","Qualcomm existing-key decrypt gate",qcom_keymint_decrypt_selftest,SELFTEST_DEFAULT);
