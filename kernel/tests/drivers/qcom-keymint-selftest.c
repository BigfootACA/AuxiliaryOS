/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "keymint-test"
#include"../../drivers/soc/firmware/qcom-qtee/keymint.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

static void input(qcom_keymint_input*in){
	static const uint8_t header[]={
		0x85,0x1a,0x4b,0x4d,0x4b,0x44,0x1b,0,0,0,5,0,0,0,1,1,
		0x4b,0xa2,1,0xa1,0x1a,0x70,0,1,0xf7,0xf5,0,0xa0,0x84,0x40,0x4c,
	};
	*in=(qcom_keymint_input){0};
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
	static uint8_t wire[QCOM_KEYMINT_LIMIT+1],copy[QCOM_KEYMINT_LIMIT];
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
	memset(wire,0,sizeof(wire));
	qcom_qtee_write32(wire,(uint32_t)-62);
	check(!qcom_keymint_status(wire,8,&status)&&status==-62,"upgrade-required status keeps its sign");
	check(!qcom_keymint_status(wire,QCOM_KEYMINT_LIMIT,&status)&&status==-62,
		"accept a padded reply with an empty declared payload");
	qcom_qtee_write32(wire+4,UINT32_MAX);
	check(qcom_keymint_status(wire,8,&status)==EPROTO,"reject payload-size overflow");
	check(qcom_keymint_status(wire,7,&status)==EPROTO&&qcom_keymint_status(wire,sizeof(wire),&status)==EPROTO,
		"bound response header and maximum length");
	log_info("=== Qualcomm KeyMint policy self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_keymint,"qcom-keymint","Qualcomm KeyMint blob policy parser",qcom_keymint_selftest,SELFTEST_DEFAULT);
