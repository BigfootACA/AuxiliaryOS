/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "crc32c-test"
#include<defines.h>
#include<endian.h>
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/crc32.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>
#include"../../lib/crc32c-internal.h"
#if defined(__aarch64__)&&__BYTE_ORDER==__LITTLE_ENDIAN
#include<arch/arm64/platform.h>
#include<asm/hwcap.h>
#endif

typedef uint32_t(*crc32c_fn)(uint32_t,const void*,size_t);

static unsigned passed,failed;
static uint8_t crc_data[4096];
static uint8_t crc_page[4096];
static _Alignas(64) uint8_t crc_bench[16384];
static volatile uint32_t crc_sink;

static bool check(bool ok,const char*path,const char*what){
	if(ok){
		passed++;
		return true;
	}
	failed++;
	log_error("FAIL: crc32c %s: %s",path,what);
	return false;
}

static void fill_pattern(uint8_t*data,size_t length,uint32_t seed){
	uint32_t state=seed;
	for(size_t i=0;i<length;i++){
		state=state*1664525U+1013904223U;
		data[i]=(uint8_t)(state>>24);
	}
}

static uint32_t crc32c_ref(uint32_t crc,const uint8_t*data,size_t length){
	for(size_t i=0;i<length;i++){
		crc^=data[i];
		for(unsigned bit=0;bit<8U;bit++)
			crc=(crc>>1)^(0x82f63b78U&-(crc&1U));
	}
	return crc;
}

static void check_path(crc32c_fn fn,const char*path){
	uint8_t zeros[32]={0},ones[32],ascending[32],descending[32];
	uint32_t got;
	bool ok;
	memset(ones,0xff,sizeof(ones));
	for(unsigned i=0;i<32U;i++){
		ascending[i]=(uint8_t)i;
		descending[i]=(uint8_t)(31U-i);
	}
	check(fn(0U,crc_data,0U)==0U,path,"empty input preserves the initial value");
	got=~fn(UINT32_MAX,crc_data,0U);
	check(got==0U,path,"empty standard checksum is zero");
	got=~fn(UINT32_MAX,"123456789",9U);
	check(got==0xe3069283U,path,"RFC 3720 check string");
	got=~fn(UINT32_MAX,zeros,sizeof(zeros));
	check(got==0x8a9136aaU,path,"RFC 3720 32 zero bytes");
	got=~fn(UINT32_MAX,ones,sizeof(ones));
	check(got==0x62a8ab43U,path,"RFC 3720 32 0xff bytes");
	got=~fn(UINT32_MAX,ascending,sizeof(ascending));
	check(got==0x46dd794eU,path,"RFC 3720 ascending bytes");
	got=~fn(UINT32_MAX,descending,sizeof(descending));
	check(got==0x113fdb5cU,path,"RFC 3720 descending bytes");
	uint32_t state=0x12345678U;
	ok=true;
	for(unsigned i=0;i<257U;i++){
		state=state*1664525U+1013904223U;
		size_t length=(size_t)(state%sizeof(crc_data));
		size_t offset=(size_t)((state>>12)%64U);
		if(offset+length>sizeof(crc_data))offset=sizeof(crc_data)-length;
		uint32_t initial=i%3U==0U?0U:i%3U==1U?UINT32_MAX:state;
		if(fn(initial,crc_data+offset,length)!=
			crc32c_ref(initial,crc_data+offset,length)){
			ok=false;
			break;
		}
	}
	check(ok,path,"random lengths and alignments match the reference");
	uint32_t whole=fn(UINT32_MAX,crc_data,128U);
	ok=true;
	for(size_t split=0;split<=128U;split+=13U){
		uint32_t part=fn(UINT32_MAX,crc_data,split);
		part=fn(part,crc_data+split,128U-split);
		if(part!=whole){ok=false;break;}
	}
	check(ok,path,"incremental checksum matches one-shot");
	uint32_t page=fn(UINT32_MAX,crc_page,4092U);
	check(~page==0x65e317eaU,path,"F2FS shrink journal fixed-page checksum");
	crc_page[4092]^=0xffU;
	check(~fn(UINT32_MAX,crc_page,4092U)==0x65e317eaU,path,
		"F2FS shrink journal checksum excludes the stored word");
	crc_page[4092]^=0xffU;
	check(page==crc32c_ref(UINT32_MAX,crc_page,4092U),path,
		"4092-byte F2FS journal page matches the reference");
}

static uint64_t crc32c_mbps(uint64_t bytes,uint64_t ticks,uint64_t frequency){
	if(!ticks||!frequency)return 0;
	return bytes*frequency/ticks/(1024U*1024U);
}

static uint64_t crc32c_benchmark(crc32c_fn fn){
	const unsigned iterations=2048U;
	uint32_t crc=fn(0U,crc_bench,sizeof(crc_bench));
	uint64_t frequency=timer_read_freq();
	uint64_t start=timer_read_tick();
	for(unsigned i=0;i<iterations;i++)crc=fn(crc,crc_bench,sizeof(crc_bench));
	uint64_t ticks=timer_read_tick()-start;
	crc_sink=crc;
	return crc32c_mbps((uint64_t)sizeof(crc_bench)*iterations,ticks,frequency);
}

static int crc32c_selftest(void){
	passed=failed=0;
	fill_pattern(crc_data,sizeof(crc_data),0x5a17c3e9U);
	fill_pattern(crc_bench,sizeof(crc_bench),0x9e3779b9U);
	for(size_t i=0;i<sizeof(crc_page);i++)crc_page[i]=(uint8_t)(i*37U+11U);
	check_path(crc32c_base,"generic");
	check_path(crc32c,"runtime");
#if defined(__aarch64__)&&__BYTE_ORDER==__LITTLE_ENDIAN
	if((arm_hwcap()&HWCAP_CRC32)!=0)check_path(crc32c_le_arm64,"arm64");
	else log_info("crc32c: arm64 CRC extension unavailable; runtime uses generic");
#endif
	uint64_t generic=crc32c_benchmark(crc32c_base);
	uint64_t runtime=crc32c_benchmark(crc32c);
#if defined(__aarch64__)&&__BYTE_ORDER==__LITTLE_ENDIAN
	if((arm_hwcap()&HWCAP_CRC32)!=0){
		uint64_t arm64=crc32c_benchmark(crc32c_le_arm64);
		log_info("crc32c benchmark: generic %llu MB/s, runtime %llu MB/s, arm64 %llu MB/s",
			(unsigned long long)generic,(unsigned long long)runtime,
			(unsigned long long)arm64);
	}else
#endif
		log_info("crc32c benchmark: generic %llu MB/s, runtime %llu MB/s",
			(unsigned long long)generic,(unsigned long long)runtime);
	if(failed)log_error("crc32c self test done: %u passed, %u failed",passed,failed);
	else log_info("crc32c self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(crc32c,"crc32c",
	"CRC32C generic and arm64 CE paths",crc32c_selftest,SELFTEST_EXPLICIT);
