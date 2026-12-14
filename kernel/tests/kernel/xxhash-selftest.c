/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "xxhash-test"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>
#include<kernel/xxhash.h>

#define XXH32_SEED 0x9e3779b1U
#define XXH64_SEED 0x9e3779b19e3779b1ULL

static unsigned passed,failed;
static uint8_t xxh_data[1024];
static _Alignas(64) uint8_t xxh_bench[16384];
static volatile uint64_t xxh_sink;

typedef struct xxh_string{
	const char*text;
	uint32_t h32,seeded_h32;
	uint64_t h64,seeded_h64;
}xxh_string;

static const xxh_string xxh_strings[]={
	{"",0x02cc5d05U,0x36b78ae7U,0xef46db3751d8e999ULL,0xde0a2d346f25c38aULL},
	{"a",0x550d7456U,0x9e1633e4U,0xd24ec4f1a98c6e5bULL,0x46a8ce4b6cb8ba7cULL},
	{"abc",0x32d153ffU,0xa1ae7709U,0x44bc2cf5ad770999ULL,0x0a7d8be8e0ba561cULL},
	{"123456789",0x937bad67U,0x9355e7ecU,0x8cb841db40e6ae83ULL,0xe03748d6b42ae75aULL},
	{"Nobody inspects the spammish repetition",0xe2293b2fU,0xc9e89e68U,
		0xfbcea83c8a378bf1ULL,0x69f6ec9ab0f9cb90ULL},
};

static bool check(bool ok,const char*what){
	if(ok){
		passed++;
		return true;
	}
	failed++;
	log_error("FAIL: xxhash: %s",what);
	return false;
}

static void fill_pattern(uint8_t*data,size_t length,uint32_t seed){
	uint32_t state=seed;
	for(size_t i=0;i<length;i++){
		state=state*1664525U+1013904223U;
		data[i]=(uint8_t)(state>>24);
	}
}

static void vector_tests(void){
	for(unsigned i=0;i<sizeof(xxh_strings)/sizeof(xxh_strings[0]);i++){
		const xxh_string*v=&xxh_strings[i];
		size_t length=strlen(v->text);
		check(xxh32(v->text,length,0U)==v->h32,"xxh32 seed-zero vector");
		check(xxh32(v->text,length,XXH32_SEED)==v->seeded_h32,
			"xxh32 seeded vector");
		check(xxh64(v->text,length,0ULL)==v->h64,"xxh64 seed-zero vector");
		check(xxh64(v->text,length,XXH64_SEED)==v->seeded_h64,
			"xxh64 seeded vector");
	}
	for(size_t i=0;i<64U;i++)xxh_data[i]=(uint8_t)i;
	check(xxh32(xxh_data,64U,0U)==0x31120435U,"xxh32 64-byte ramp");
	check(xxh32(xxh_data,64U,XXH32_SEED)==0xd22dae28U,"xxh32 seeded 64-byte ramp");
	check(xxh64(xxh_data,64U,0ULL)==0xf7c67301db6713f0ULL,"xxh64 64-byte ramp");
	check(xxh64(xxh_data,64U,XXH64_SEED)==0x4c41451eec8d7acfULL,
		"xxh64 seeded 64-byte ramp");
#if __SIZEOF_LONG__==8
	check(xxhash("abc",3U,0ULL)==(unsigned long)0x44bc2cf5ad770999ULL,
		"xxhash wordsize helper selects xxh64");
#else
	check(xxhash("abc",3U,0ULL)==(unsigned long)0x32d153ffU,
		"xxhash wordsize helper selects xxh32");
#endif
}

static void streaming_tests(void){
	uint64_t h1,h2;
	struct xxh64_state state;
	bool ok=true;
	fill_pattern(xxh_data,sizeof(xxh_data),0x6d2b79f5U);
	xxh64_reset(&state,XXH64_SEED);
	for(size_t length=0;length<=512U;length++){
		if(length&&xxh64_update(&state,xxh_data+length-1U,1U)){
			ok=false;
			break;
		}
		if(xxh64_digest(&state)!=xxh64(xxh_data,length,XXH64_SEED)){
			ok=false;
			break;
		}
	}
	check(ok,"streaming digest matches one-shot after every update");
	ok=true;
	for(size_t split=0;split<=96U;split++){
		xxh64_reset(&state,0ULL);
		if(xxh64_update(&state,xxh_data,split)||
			xxh64_update(&state,xxh_data+split,96U-split)||
			xxh64_digest(&state)!=xxh64(xxh_data,96U,0ULL)){
			ok=false;
			break;
		}
	}
	check(ok,"streaming digest is independent of split boundaries");
	xxh64_reset(&state,XXH64_SEED);
	check(!xxh64_update(&state,xxh_data,40U),"partial update succeeds");
	h1=xxh64_digest(&state);
	h2=xxh64_digest(&state);
	check(h1==h2&&h1==xxh64(xxh_data,40U,XXH64_SEED),
		"digest does not consume the streaming state");
	check(!xxh64_update(&state,xxh_data+40U,80U)&&
		xxh64_digest(&state)==xxh64(xxh_data,120U,XXH64_SEED),
		"streaming resumes after a digest");
	xxh64_reset(&state,0ULL);
	check(xxh64_update(&state,NULL,0U)==-EINVAL&&
		xxh64_update(&state,NULL,5U)==-EINVAL&&
		!xxh64_update(&state,xxh_data,0U),
		"update validates its input pointer");
}

static uint64_t xxhash_mbps(uint64_t bytes,uint64_t ticks,uint64_t frequency){
	if(!ticks||!frequency)return 0;
	return bytes*frequency/ticks/(1024U*1024U);
}

static uint64_t xxh32_benchmark(void){
	const unsigned iterations=4096U;
	uint32_t hash=0U;
	uint64_t frequency=timer_read_freq();
	hash=xxh32(xxh_bench,sizeof(xxh_bench),hash);
	uint64_t start=timer_read_tick();
	for(unsigned i=0;i<iterations;i++)
		hash=xxh32(xxh_bench,sizeof(xxh_bench),hash);
	uint64_t ticks=timer_read_tick()-start;
	xxh_sink=hash;
	return xxhash_mbps((uint64_t)sizeof(xxh_bench)*iterations,ticks,frequency);
}

static uint64_t xxh64_benchmark(void){
	const unsigned iterations=4096U;
	uint64_t hash=0ULL;
	uint64_t frequency=timer_read_freq();
	hash=xxh64(xxh_bench,sizeof(xxh_bench),hash);
	uint64_t start=timer_read_tick();
	for(unsigned i=0;i<iterations;i++)
		hash=xxh64(xxh_bench,sizeof(xxh_bench),hash);
	uint64_t ticks=timer_read_tick()-start;
	xxh_sink=hash;
	return xxhash_mbps((uint64_t)sizeof(xxh_bench)*iterations,ticks,frequency);
}

static int xxhash_selftest(void){
	passed=failed=0;
	fill_pattern(xxh_bench,sizeof(xxh_bench),0x85ebca6bU);
	vector_tests();
	streaming_tests();
	uint64_t xxh32_rate=xxh32_benchmark();
	uint64_t xxh64_rate=xxh64_benchmark();
	log_info("xxhash benchmark: xxh32 %llu MB/s, xxh64 %llu MB/s",
		(unsigned long long)xxh32_rate,(unsigned long long)xxh64_rate);
	if(failed)log_error("xxhash self test done: %u passed, %u failed",passed,failed);
	else log_info("xxhash self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(xxhash,"xxhash",
	"xxHash32/64 vectors, streaming and benchmarks",xxhash_selftest,SELFTEST_EXPLICIT);
