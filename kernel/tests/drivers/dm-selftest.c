/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "dm-selftest"
#include<defines.h>
#include<errno.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<string.h>
#include"../../drivers/storage/dm/dm-internal.h"
#include<kernel/storage/device-mapper.h>

static int dm_selftest(void){
	sector_t sectors=(sector_t)1U<<55;
	size_t chunk=dm_target_chunk_bytes(sectors,BLOCK_SECTOR_SIZE);
	unsigned passed=0,failed=0;
	static const char valid[]="cipher=aes-256-xts,iv_offset=0x1000,sector_size=4096,dun_start=7,wrappedkey=1,skip=1";
	static const char*const invalid[]={
		"cipher=aes-128-xts,iv_offset=0x1000,sector_size=4096,dun_start=7,wrappedkey=1,skip=1",
		"cipher=aes-256-xts,iv_offset=0x1000,sector_size=4096,dun_start=7,wrappedkey=1",
		"cipher=aes-256-xts,iv_offset=0x1000,sector_size=4096,dun_start=7,wrappedkey=1,skip=2",
		"cipher=aes-256-xts,iv_offset=0x1000,sector_size=1234,dun_start=7,wrappedkey=1,skip=1",
		"cipher=aes-256-xts,iv_offset=0x1000,sector_size=4096,dun_start=7,skip=1,wrappedkey=1",
		"cipher=aes-256-xts,iv_offset=18446744073709551616,sector_size=4096,dun_start=7,wrappedkey=1,skip=1",
		"cipher=aes-256-xts,iv_offset=0x1000,sector_size=4096,dun_start=7,wrappedkey=1,skip=1,extra=0",
		"cipher=aes-256-xts,iv_offset=0x1000,sector_size=4096,dun_start=7,wrappedkey=1,skip=1,secret",
		"cipher=aes-256-xts,iv_offset=0x1000,sector_size=4096,dun_start=7,wrappedkey=1,skip=1,",
		"cipher=aes-256-xts,iv_offset=+1,sector_size=4096,dun_start=7,wrappedkey=1,skip=1"
	};
	dm_default_key_params params={0},before;
	#define check(c,w) do{if(c)passed++;else{failed++;log_error("FAIL: %s",w);}}while(0)
	if(chunk!=BLOCK_SECTOR_SIZE)return EIO;
	check(!dm_default_key_parse_params(valid,sizeof(valid),&params),"valid default-key parameters parse");
	check(params.iv_offset==0x1000&&params.sector_size==4096&&params.dun_start==7&&
		params.wrapped_key&&params.skip,"default-key parameters retain DUN and flags");
	for(size_t index=0;index<sizeof(invalid)/sizeof(invalid[0]);index++){
		before=params;
		check(dm_default_key_parse_params(invalid[index],strlen(invalid[index])+1,&params)!=0&&
			!memcmp(&params,&before,sizeof(params)),"malformed default-key parameters are rejected atomically");
	}
	check(dm_default_key_parse_params(NULL,1,&params)==EINVAL,"null default-key text is rejected");
	check(dm_default_key_parse_params(valid,sizeof(valid)-1,&params)==EINVAL,"unterminated default-key text is rejected");
	log_info("=== dm self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(dm,"dm","Device mapper split length",dm_selftest,SELFTEST_DEFAULT);
