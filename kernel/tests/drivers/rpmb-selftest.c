/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "rpmb-test"
#include<kernel/storage/rpmb.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<errno.h>
#include<string.h>

typedef struct rpmb_mock{
	unsigned calls,fail;
	bool bad;
}rpmb_mock;

static int mock_submit(void*data,bool send,void*buffer,size_t size){
	rpmb_mock*m=data;
	uint8_t*p=buffer;
	m->calls++;
	if(send){
		if(m->calls!=1||size!=RPMB_FRAME_SIZE||p[511]!=RPMB_REQ_COUNTER)m->bad=true;
	}else{
		if(m->calls!=2||size!=RPMB_FRAME_SIZE)m->bad=true;
		memset(buffer,0xa5,size);
	}
	return m->calls==m->fail?EIO:0;
}

static bool empty(const uint8_t*p,size_t size){
	for(size_t i=0;i<size;i++)if(p[i])return false;
	return true;
}

static int rpmb_selftest(void){
	uint8_t request[RPMB_FRAME_SIZE]={0},response[RPMB_FRAME_SIZE*2];
	uint8_t cdb[12]={0xb5,0xec,0,1,0,0,0,0,2,0,0,0};
	rpmb_reader reader;
	rpmb_mock mock={0};
	unsigned passed=0,failed=0;
	#define check(c,w) do{if(c)passed++;else{failed++;log_error("FAIL: %s",w);}}while(0)
	request[511]=RPMB_REQ_COUNTER;
	check(!rpmb_readonly_validate(request,sizeof(request),RPMB_FRAME_SIZE),"counter query has one frame");
	memset(request+484,0x55,16);
	check(!rpmb_readonly_validate(request,sizeof(request),RPMB_FRAME_SIZE),"counter nonce is permitted");
	check(rpmb_readonly_validate(NULL,sizeof(request),RPMB_FRAME_SIZE)==EINVAL,"reject missing request");
	check(rpmb_readonly_validate(request,sizeof(request)-1,RPMB_FRAME_SIZE)==EINVAL,"reject truncated frame");
	check(rpmb_readonly_validate(request,sizeof(request)+1,RPMB_FRAME_SIZE)==EINVAL,"reject trailing request bytes");
	check(rpmb_readonly_validate(request,sizeof(request),0)==EINVAL,"reject missing response");
	check(rpmb_readonly_validate(request,sizeof(request),RPMB_FRAME_SIZE+1)==EINVAL,"reject fractional response frame");
	check(rpmb_readonly_validate(request,sizeof(request),sizeof(response))==EINVAL,"counter accepts one response only");
	check(!rpmb_reader_init(&reader,mock_submit,&mock),"initialize serialized reader");
	for(unsigned type=0;type<8;type++){
		if(type==RPMB_REQ_COUNTER||type==RPMB_REQ_READ)continue;
		request[511]=type;
		check(rpmb_readonly_route(&reader,request,sizeof(request),response,RPMB_FRAME_SIZE)==EROFS&&!mock.calls,
			"program write result and unknown requests cannot reach hardware");
	}
	request[510]=0xff,request[511]=0xff;
	check(rpmb_readonly_route(&reader,request,sizeof(request),response,RPMB_FRAME_SIZE)==EROFS&&!mock.calls,
		"reject unsupported high request bits");
	request[510]=0,request[511]=RPMB_REQ_COUNTER;
	check(!rpmb_ufs_readonly_validate(cdb,sizeof(cdb),true,request,sizeof(request)),"UFS counter request command");
	request[511]=3;
	check(rpmb_ufs_readonly_validate(cdb,sizeof(cdb),true,request,sizeof(request))==EROFS,"UFS rejects write frame before DMA");
	request[511]=RPMB_REQ_COUNTER;
	cdb[3]=2;
	check(rpmb_ufs_readonly_validate(cdb,sizeof(cdb),true,request,sizeof(request))==EINVAL,"reject unselected RPMB region");
	cdb[3]=1,cdb[9]=1;
	check(rpmb_ufs_readonly_validate(cdb,sizeof(cdb),true,request,sizeof(request))==EINVAL,"reject CDB transfer mismatch");
	cdb[9]=0,cdb[4]=0x80;
	check(rpmb_ufs_readonly_validate(cdb,sizeof(cdb),true,request,sizeof(request))==EINVAL,"reject unsupported transfer units");
	cdb[4]=0;
	check(rpmb_ufs_readonly_validate(cdb,sizeof(cdb),false,response,RPMB_FRAME_SIZE)==EINVAL,"reject command direction mismatch");
	cdb[0]=0xa2;
	check(!rpmb_ufs_readonly_validate(cdb,sizeof(cdb),false,response,RPMB_FRAME_SIZE),"UFS response read command");
	check(rpmb_ufs_readonly_validate(cdb,sizeof(cdb)-1,false,response,RPMB_FRAME_SIZE)==EINVAL,"reject truncated CDB");
	for(unsigned i=0;i<510;i++){
		if(i>=484&&i<500)continue;
		request[i]=1;
		check(rpmb_readonly_validate(request,sizeof(request),RPMB_FRAME_SIZE)==EINVAL,
			"counter request rejects all non-nonce fields");
		request[i]=0;
	}
	request[511]=RPMB_REQ_READ,request[507]=2;
	check(!rpmb_readonly_validate(request,sizeof(request),sizeof(response)),"read count matches response frames");
	check(rpmb_readonly_validate(request,sizeof(request),RPMB_FRAME_SIZE)==EINVAL,"reject read count mismatch");
	request[504]=0xff,request[505]=0xff;
	check(rpmb_readonly_validate(request,sizeof(request),sizeof(response))==EINVAL,"reject wrapping sector range");
	request[504]=0,request[505]=0;
	request[506]=1,request[507]=0;
	check(rpmb_readonly_validate(request,sizeof(request),RPMB_FRAME_SIZE*256U)==EINVAL,"bound response allocation");
	request[506]=0,request[507]=0;
	check(rpmb_readonly_validate(request,sizeof(request),RPMB_FRAME_SIZE)==EINVAL,"reject zero read count");
	request[511]=RPMB_REQ_COUNTER;
	check(!rpmb_readonly_route(&reader,request,sizeof(request),response,RPMB_FRAME_SIZE)&&
		mock.calls==2&&!mock.bad&&response[0]==0xa5,"send request then read response");
	mock=(rpmb_mock){.fail=1};
	memset(response,0xa5,sizeof(response));
	check(rpmb_readonly_route(&reader,request,sizeof(request),response,RPMB_FRAME_SIZE)==EIO&&
		mock.calls==1&&empty(response,RPMB_FRAME_SIZE),"failed request never reads or exposes stale response");
	mock=(rpmb_mock){.fail=2};
	check(rpmb_readonly_route(&reader,request,sizeof(request),response,RPMB_FRAME_SIZE)==EIO&&
		mock.calls==2&&empty(response,RPMB_FRAME_SIZE),"failed read clears partial response");
	mock=(rpmb_mock){0};
	check(!rpmb_readonly_route(&reader,request,sizeof(request),request,sizeof(request))&&
		mock.calls==2&&!mock.bad&&request[0]==0xa5,"snapshot request before clearing an aliased output");
	check(rpmb_readonly_route(NULL,request,sizeof(request),response,RPMB_FRAME_SIZE)==EINVAL,"reject absent transport");
	check(rpmb_readonly_route(&reader,request,sizeof(request),NULL,RPMB_FRAME_SIZE)==EINVAL,"reject absent output");
	log_info("=== RPMB read-only self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(rpmb,"rpmb","RPMB read-only routing self test",rpmb_selftest,SELFTEST_DEFAULT);
