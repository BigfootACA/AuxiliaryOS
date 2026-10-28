/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qtee-rpmb-test"
#include"../../drivers/soc/firmware/qcom-qtee/qcom-qtee.h"
#include"../../drivers/soc/firmware/qcom-qtee/qcom-qtee-rpmb.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

typedef struct listener_mock{
	unsigned calls,fail,blocks;
	uint8_t*shared;
	bool bad;
}listener_mock;

static int info(void*data,rpmb_info*out){
	(void)data;
	*out=(rpmb_info){.blocks_512=32768,.reliable_write_count=64};
	return 0;
}

static int submit(void*data,bool send,void*buffer,size_t size){
	listener_mock*m=data;
	uint8_t*p=buffer;
	m->calls++;
	if(send){
		if(m->calls!=1||size!=512||p[510]||p[511]!=RPMB_REQ_READ||
			rpmb_readonly_validate(p,size,m->blocks*512U))m->bad=true;
	}else{
		if(m->calls!=2||size!=m->blocks*512U)m->bad=true;
		memset(buffer,0x5a,size);
	}
	if(m->shared)memset(m->shared,0xff,QCOM_QTEE_RPMB_SIZE);
	return m->calls==m->fail?EIO:0;
}

static void request(uint8_t*p,unsigned blocks,unsigned address){
	memset(p,0,QCOM_QTEE_RPMB_SIZE);
	qcom_qtee_write32(p,0x102);
	qcom_qtee_write32(p+4,blocks);
	qcom_qtee_write32(p+12,24);
	p[24+504]=address>>8,p[24+505]=address;
	p[24+506]=blocks>>8,p[24+507]=blocks;
	p[24+511]=RPMB_REQ_READ;
}

static bool empty(const void*data,size_t size){
	const uint8_t*p=data;
	for(size_t i=0;i<size;i++)if(p[i])return false;
	return true;
}

static int qcom_qtee_rpmb_selftest(void){
	uint8_t*wire=malloc(QCOM_QTEE_RPMB_SIZE);
	rpmb_device device={.get_info=info};
	listener_mock mock={0};
	qcom_qtee_rpmb listener;
	unsigned passed=0,failed=0;
	if(!wire)return ENOMEM;
	#define check(c,w) do{if(c)passed++;else{failed++;log_error("FAIL: %s",w);}}while(0)
	check(!rpmb_reader_init(&device.reader,submit,&mock),"initialize pinned read transport");
	static const unsigned counts[]={1,34,49};
	for(unsigned i=0;i<ARRAY_SIZE(counts);i++){
		unsigned blocks=counts[i];
		mock=(listener_mock){.blocks=blocks};
		check(!qcom_qtee_rpmb_init(&listener,&device),"initialize cached RPMB geometry");
		request(wire,blocks,65536U-blocks);
		wire[24+484]=0x12;
		check(!qcom_qtee_rpmb_dispatch(&listener,wire,QCOM_QTEE_RPMB_SIZE)&&mock.calls==2&&!mock.bad&&listener.reads==1&&
			!qcom_qtee_read32(wire+4)&&qcom_qtee_read32(wire+8)==blocks*512U&&qcom_qtee_read32(wire+12)==20&&
			wire[20]==0x5a&&wire[20+blocks*512U-1]==0x5a&&empty(wire+20+blocks*512U,QCOM_QTEE_RPMB_SIZE-20-blocks*512U),
			"single validated READ out and exact data in preserve all response bytes");
	}
	for(unsigned bad=0;bad<24;bad++){
		qcom_qtee_rpmb_init(&listener,&device);
		mock=(listener_mock){.blocks=34};
		request(wire,34,16);
		switch(bad){
			case 0:qcom_qtee_write32(wire,0x101);break;
			case 1:qcom_qtee_write32(wire,0x103);break;
			case 2:qcom_qtee_write32(wire,0x104);break;
			case 3:wire[24+511]=1;break;
			case 4:wire[24+511]=2;break;
			case 5:wire[24+511]=3;break;
			case 6:wire[24+511]=5;break;
			case 7:wire[24+511]=0xff;break;
			case 8:qcom_qtee_write32(wire+4,0);break;
			case 9:qcom_qtee_write32(wire+4,UINT32_MAX);break;
			case 10:qcom_qtee_write32(wire+12,UINT32_MAX);break;
			case 11:qcom_qtee_write32(wire+12,16);break;
			case 12:qcom_qtee_write32(wire+12,25);break;
			case 13:qcom_qtee_write32(wire+12,QCOM_QTEE_RPMB_SIZE-512);break;
			case 14:wire[24+507]=33;break;
			case 15:wire[24+504]=0xff;wire[24+505]=0xff;break;
			case 16:listener.info.blocks_512=16;break;
			case 17:wire[24+196]=1;break;
			case 18:wire[24+500]=1;break;
			case 19:wire[24+508]=1;break;
			case 20:wire[24+33*512]=1;break;
			case 21:wire[24+33*512+511]=3;break;
			case 22:wire[24+512+484]=1;break;
			case 23:request(wire,50,0);break;
		}
		check(qcom_qtee_rpmb_dispatch(&listener,wire,QCOM_QTEE_RPMB_SIZE)&&listener.stopped&&!mock.calls&&
			!qcom_qtee_read32(wire+8)&&empty(wire+20,QCOM_QTEE_RPMB_SIZE-20),"invalid complete request is refused before all IO");
		request(wire,1,0);
		check(qcom_qtee_rpmb_dispatch(&listener,wire,QCOM_QTEE_RPMB_SIZE)==EROFS&&!mock.calls,
			"refusal permanently prevents later valid reads");
	}
	for(unsigned byte=0;byte<512;byte++){
		qcom_qtee_rpmb_init(&listener,&device);
		mock=(listener_mock){.blocks=2};
		request(wire,2,0);
		wire[24+512+byte]=1;
		check(qcom_qtee_rpmb_dispatch(&listener,wire,QCOM_QTEE_RPMB_SIZE)&&listener.stopped&&!mock.calls,
			"every nonzero tail byte is rejected before IO");
	}
	for(unsigned fail=1;fail<=2;fail++){
		qcom_qtee_rpmb_init(&listener,&device);
		mock=(listener_mock){.blocks=34,.fail=fail};
		request(wire,34,16);
		check(qcom_qtee_rpmb_dispatch(&listener,wire,QCOM_QTEE_RPMB_SIZE)==EIO&&mock.calls==fail&&listener.stopped&&
			empty(wire+20,QCOM_QTEE_RPMB_SIZE-20),"OUT or IN failure stops and clears all response bytes");
	}
	qcom_qtee_rpmb_init(&listener,&device);
	mock=(listener_mock){.blocks=34,.shared=wire};
	request(wire,34,16);
	check(!qcom_qtee_rpmb_dispatch(&listener,wire,QCOM_QTEE_RPMB_SIZE)&&mock.calls==2&&!mock.bad&&
		qcom_qtee_read32(wire)==0x102&&qcom_qtee_read32(wire+8)==34*512U,
		"request remains private if shared memory changes during OUT");
	memset(wire,0,QCOM_QTEE_RPMB_SIZE);
	free(wire);
	log_info("=== Qualcomm QTEE RPMB self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_qtee_rpmb,"qcom-qtee-rpmb","Qualcomm read-only RPMB listener self test",qcom_qtee_rpmb_selftest,SELFTEST_DEFAULT);
