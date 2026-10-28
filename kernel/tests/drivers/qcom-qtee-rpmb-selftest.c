/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qtee-rpmb-test"
#include"../../drivers/soc/firmware/qcom-qtee/qcom-qtee.h"
#include"../../drivers/soc/firmware/qcom-qtee/qcom-qtee-rpmb.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<errno.h>
#include<string.h>

typedef struct listener_mock{
	unsigned calls,fail;
	uint8_t*shared;
}listener_mock;

static int info(void*data,rpmb_info*out){
	(void)data;
	*out=(rpmb_info){.blocks_512=32768,.reliable_write_count=2};
	return 0;
}

static int submit(void*data,bool send,void*buffer,size_t size){
	listener_mock*m=data;
	m->calls++;
	if(m->shared)memset(m->shared,0xff,2048);
	if(!send)memset(buffer,0x5a,size);
	return m->calls==m->fail?EIO:0;
}

static void request(uint8_t*p,unsigned type,unsigned total){
	memset(p,0,2048);
	qcom_qtee_write32(p,0x103);
	qcom_qtee_write32(p+4,total);
	qcom_qtee_write32(p+12,64);
	p[64+511]=type;
	if(type==RPMB_REQ_READ)p[64+507]=total>2?2:total;
	if(total>2){p[64+512+511]=type;p[64+512+507]=total-2;}
}

static bool empty(const void*data,size_t size){
	const uint8_t*p=data;
	for(size_t i=0;i<size;i++)if(p[i])return false;
	return true;
}

static int qcom_qtee_rpmb_selftest(void){
	uint8_t wire[2048];
	rpmb_device device={.get_info=info};
	listener_mock mock={0};
	qcom_qtee_rpmb listener;
	unsigned passed=0,failed=0;
	#define check(c,w) do{if(c)passed++;else{failed++;log_error("FAIL: %s",w);}}while(0)
	check(!rpmb_reader_init(&device.reader,submit,&mock)&&!qcom_qtee_rpmb_init(&listener,&device),"initialize pinned reader metadata");
	for(unsigned version=1;version<=2;version++){
		memset(wire,0xa5,sizeof(wire));
		qcom_qtee_write32(wire,0x101);qcom_qtee_write32(wire+4,version);
		check(!qcom_qtee_rpmb_dispatch(&listener,wire,sizeof(wire))&&!mock.calls&&
			qcom_qtee_read32(wire+4)==version&&!qcom_qtee_read32(wire+8)&&
			qcom_qtee_read32(wire+12)==32768&&qcom_qtee_read32(wire+16)==2&&
			(version==1?empty(wire+20,sizeof(wire)-20):qcom_qtee_read32(wire+20)==9&&empty(wire+24,sizeof(wire)-24)),
			"info versions contain only cached geometry and zero CID");
	}
	request(wire,RPMB_REQ_COUNTER,1);
	check(!qcom_qtee_rpmb_dispatch(&listener,wire,sizeof(wire))&&mock.calls==2&&
		qcom_qtee_read32(wire+8)==512&&qcom_qtee_read32(wire+12)==20&&wire[20]==0x5a,
		"counter response uses deployed byte-count header");
	mock.calls=0;
	request(wire,RPMB_REQ_READ,3);
	check(!qcom_qtee_rpmb_dispatch(&listener,wire,sizeof(wire))&&mock.calls==4&&qcom_qtee_read32(wire+8)==1536,
		"read batch routes two validated request-response pairs");
	for(unsigned bad=0;bad<13;bad++){
		qcom_qtee_rpmb_init(&listener,&device);
		mock.calls=0;
		request(wire,RPMB_REQ_READ,3);
		switch(bad){
			case 0:qcom_qtee_write32(wire,0x102);break;
			case 1:qcom_qtee_write32(wire,0x104);break;
			case 2:wire[64+512+511]=3;break;
			case 3:wire[64+512+511]=1;break;
			case 4:wire[64+512+511]=5;break;
			case 5:wire[64+512+511]=RPMB_REQ_COUNTER;break;
			case 6:wire[64+512+507]=2;break;
			case 7:wire[64+512+196]=1;break;
			case 8:qcom_qtee_write32(wire+4,0xffffffff);break;
			case 9:qcom_qtee_write32(wire+12,2048);break;
			case 10:qcom_qtee_write32(wire+12,4);break;
			case 11:wire[64+512+504]=255;wire[64+512+505]=255;wire[64+512+507]=2;break;
			case 12:qcom_qtee_write32(wire+4,0);break;
		}
		check(qcom_qtee_rpmb_dispatch(&listener,wire,sizeof(wire))&&listener.stopped&&!mock.calls&&
			!qcom_qtee_read32(wire+8)&&empty(wire+20,sizeof(wire)-20),"complete invalid batch is refused before all hardware IO");
		request(wire,RPMB_REQ_COUNTER,1);
		check(qcom_qtee_rpmb_dispatch(&listener,wire,sizeof(wire))==EROFS&&!mock.calls,
			"refusal permanently stops following reads");
	}
	qcom_qtee_rpmb_init(&listener,&device);
	mock=(listener_mock){.fail=4};
	request(wire,RPMB_REQ_READ,3);
	check(qcom_qtee_rpmb_dispatch(&listener,wire,sizeof(wire))==EIO&&mock.calls==4&&listener.stopped&&
		empty(wire+20,sizeof(wire)-20),"later IO failure clears earlier successful read data");
	qcom_qtee_rpmb_init(&listener,&device);
	mock=(listener_mock){.shared=wire};
	request(wire,RPMB_REQ_READ,3);
	check(!qcom_qtee_rpmb_dispatch(&listener,wire,sizeof(wire))&&mock.calls==4&&
		qcom_qtee_read32(wire)==0x103&&qcom_qtee_read32(wire+8)==1536,
		"all requests remain private when original shared memory changes during IO");
	log_info("=== Qualcomm QTEE RPMB self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_qtee_rpmb,"qcom-qtee-rpmb","Qualcomm read-only RPMB listener self test",qcom_qtee_rpmb_selftest,SELFTEST_DEFAULT);
