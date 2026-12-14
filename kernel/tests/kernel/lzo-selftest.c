/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "lzo-test"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/lzo.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>

#define LZO_TEST_MAX 65536U
#define LZO_GUARD 32U
#define LZO_COMP_SIZE (LZO_TEST_MAX+(LZO_TEST_MAX/16U)+128U)
#define LZO_OUT_FULL_CAP (LZO_TEST_MAX+16U)
#define LZO_POISON_CAP 8192U
#define LZO_RESULT_ANY 1

static unsigned passed,failed;
static uint8_t lzo_input[LZO_TEST_MAX];
static uint8_t lzo_random[4096];
static uint8_t lzo_zeros[8192];
static uint8_t lzo_bench_out[LZO_TEST_MAX];
static uint8_t lzo_compressed[LZO_COMP_SIZE];
static uint8_t lzo_compressed_safe[LZO_COMP_SIZE];
static _Alignas(64) uint16_t lzo_work[8192];
static uint8_t lzo_out_full[LZO_GUARD+LZO_OUT_FULL_CAP+LZO_GUARD];
static uint8_t lzo_out_guard[LZO_GUARD+512U+LZO_GUARD];
static uint8_t lzo_in_poison[LZO_GUARD+LZO_POISON_CAP+LZO_GUARD];
static uint8_t lzo_out_poison[LZO_GUARD+LZO_POISON_CAP+LZO_GUARD];
static uint8_t lzo_out_snapshot[LZO_POISON_CAP];
static uint8_t lzo_corrupt[4096];
static volatile uint64_t lzo_sink;

_Static_assert(sizeof(lzo_work)>=LZO1X_1_MEM_COMPRESS,"LZO workspace is too small");
_Static_assert(sizeof(lzo_compressed)>=LZO_TEST_MAX+(LZO_TEST_MAX/16U)+128U,
	"LZO compressed buffer is too small");

static bool check(bool ok,const char*what){
	if(ok){
		passed++;
		return true;
	}
	failed++;
	log_error("FAIL: lzo: %s",what);
	return false;
}

static void fill_pattern(uint8_t*data,size_t length,uint32_t seed){
	uint32_t state=seed;
	for(size_t i=0;i<length;i++){
		state=state*1664525U+1013904223U;
		data[i]=(uint8_t)(state>>24);
	}
}

static void fill_compressible(uint8_t*data,size_t length){
	uint8_t block[64];
	for(unsigned i=0;i<sizeof(block);i++)
		block[i]=(uint8_t)((i*37U+11U)^((i>>1)*13U));
	for(size_t i=0;i<length;i++)data[i]=block[i%sizeof(block)];
}

static void fill_guards(uint8_t*raw,size_t capacity){
	memset(raw,0xa5,LZO_GUARD);
	memset(raw+LZO_GUARD+capacity,0xa5,LZO_GUARD);
}

static bool guards_intact(const uint8_t*raw,size_t capacity){
	for(size_t i=0;i<LZO_GUARD;i++){
		if(raw[i]!=0xa5||raw[LZO_GUARD+capacity+i]!=0xa5)return false;
	}
	return true;
}

static int decode_guard(uint8_t*raw,size_t capacity,const uint8_t*src,
	size_t src_len,size_t*used){
	size_t out_len=capacity;
	int r;
	fill_guards(raw,capacity);
	r=lzo1x_decompress_safe(src,src_len,raw+LZO_GUARD,&out_len);
	*used=out_len;
	return r;
}

static bool lzo_result_valid(int r){
	return r<=0&&r>=LZO_E_INVALID_ARGUMENT;
}

static bool decode_poison_raw(const uint8_t*src,size_t src_len,size_t capacity,
	int*return_code,size_t*out_len,const char*what){
	int r[2];
	size_t used[2];
	bool guards[2];
	bool same=false;
	if(src_len>LZO_POISON_CAP||capacity>LZO_POISON_CAP){
		log_error("FAIL: lzo: %s exceeds input poison capacity",what);
		return false;
	}
	for(unsigned pass=0;pass<2U;pass++){
		for(unsigned i=0;i<LZO_GUARD;i++){
			uint8_t poison=pass?(uint8_t)(0xffU-i):(uint8_t)i;
			lzo_in_poison[i]=poison;
			lzo_in_poison[LZO_GUARD+src_len+i]=poison;
		}
		memcpy(lzo_in_poison+LZO_GUARD,src,src_len);
		fill_guards(lzo_out_poison,capacity);
		used[pass]=capacity;
		r[pass]=lzo1x_decompress_safe(lzo_in_poison+LZO_GUARD,src_len,
			lzo_out_poison+LZO_GUARD,&used[pass]);
		guards[pass]=guards_intact(lzo_out_poison,capacity);
		if(!pass&&used[0]<=capacity)
			memcpy(lzo_out_snapshot,lzo_out_poison+LZO_GUARD,used[0]);
	}
	if(used[0]==used[1]&&used[0]<=capacity&&used[1]<=capacity)
		same=!memcmp(lzo_out_snapshot,lzo_out_poison+LZO_GUARD,used[0]);
	if(!lzo_result_valid(r[0])||r[0]!=r[1]||!same||
		used[0]>capacity||used[1]>capacity||!guards[0]||!guards[1]){
		log_error("FAIL: lzo: %s changed with input poison (r=%d/%d out=%zu/%zu)",
			what,r[0],r[1],used[0],used[1]);
		return false;
	}
	*return_code=r[0];
	*out_len=used[0];
	return true;
}

static bool decode_poison_case(const uint8_t*src,size_t src_len,size_t capacity,
	int expected,size_t*out_len,const char*what){
	int r=0;
	size_t used=capacity;
	bool outcome;
	if(!decode_poison_raw(src,src_len,capacity,&r,&used,what)){
		failed++;
		return false;
	}
	outcome=expected==LZO_RESULT_ANY?lzo_result_valid(r):r==expected;
	if(!outcome){
		failed++;
		log_error("FAIL: lzo: %s (r=%d expected=%d out=%zu cap=%zu)",
			what,r,expected,used,capacity);
		return false;
	}
	passed++;
	if(out_len)*out_len=used;
	return true;
}

static bool decode_poison_expected(const uint8_t*src,size_t src_len,
	const uint8_t*expected,size_t expected_len,size_t capacity,
	int expected_r,const char*what){
	int r=0;
	size_t used=capacity;
	if(!decode_poison_raw(src,src_len,capacity,&r,&used,what)){
		failed++;
		return false;
	}
	if(r!=expected_r||used!=expected_len||
		(expected_len&&memcmp(lzo_out_snapshot,expected,expected_len))){
		failed++;
		log_error("FAIL: lzo: %s (r=%d expected=%d out=%zu/%zu cap=%zu)",
			what,r,expected_r,used,expected_len,capacity);
		return false;
	}
	passed++;
	return true;
}

static bool decode_checked(const uint8_t*src,size_t src_len,
	const uint8_t*expected,size_t expected_len,const char*what){
	for(unsigned extra=0;extra<2U;extra++){
		size_t capacity=expected_len+(extra?16U:0U);
		size_t out_len=capacity;
		int r;
		fill_guards(lzo_out_full,capacity);
		r=lzo1x_decompress_safe(src,src_len,lzo_out_full+LZO_GUARD,&out_len);
		if(r!=LZO_E_OK||out_len!=expected_len||
			(expected_len&&memcmp(lzo_out_full+LZO_GUARD,expected,expected_len))||
			!guards_intact(lzo_out_full,capacity)){
			failed++;
			log_error("FAIL: lzo: %s (r=%d out=%zu expected=%zu cap=%zu)",
				what,r,out_len,expected_len,capacity);
			return false;
		}
	}
	passed++;
	return true;
}

static bool roundtrip(const uint8_t*input,size_t length,const char*what,bool rle){
	size_t unsafe_len=sizeof(lzo_compressed);
	size_t safe_len=sizeof(lzo_compressed_safe);
	int unsafe_result=rle?
		lzorle1x_1_compress(input,length,lzo_compressed,&unsafe_len,lzo_work):
		lzo1x_1_compress(input,length,lzo_compressed,&unsafe_len,lzo_work);
	int safe_result=rle?
		lzorle1x_1_compress_safe(input,length,lzo_compressed_safe,&safe_len,lzo_work):
		lzo1x_1_compress_safe(input,length,lzo_compressed_safe,&safe_len,lzo_work);
	if(unsafe_result!=LZO_E_OK||safe_result!=LZO_E_OK||
		unsafe_len!=safe_len||unsafe_len>lzo1x_worst_compress(length)||
		memcmp(lzo_compressed,lzo_compressed_safe,unsafe_len)){
		failed++;
		log_error("FAIL: lzo: %s compression mismatch (unsafe=%d safe=%d len=%zu/%zu)",
			what,unsafe_result,safe_result,unsafe_len,safe_len);
		return false;
	}
	if(rle&&(unsafe_len<2U||lzo_compressed[0]!=17U||lzo_compressed[1]!=1U)){
		failed++;
		log_error("FAIL: lzo: %s RLE bitstream version missing",what);
		return false;
	}
	return decode_checked(lzo_compressed,unsafe_len,input,length,what);
}

/* LZO/LZO-RLE testmgr vectors from Linux crypto/testmgr.h:33914-34060
 * (GPL-2.0-or-later); this test file remains GPL-2.0-only.
 */
static const char tm_join[]=
	"Join us now and share the software "
	"Join us now and share the software ";
static const char tm_doc[]=
	"This document describes a compression method based on the LZO "
	"compression algorithm.  This document defines the application of "
	"the LZO algorithm used in UBIFS.";
static const char tm_join_lzo[]=
	"\x00\x0d\x4a\x6f\x69\x6e\x20\x75"
	"\x73\x20\x6e\x6f\x77\x20\x61\x6e"
	"\x64\x20\x73\x68\x61\x72\x65\x20"
	"\x74\x68\x65\x20\x73\x6f\x66\x74"
	"\x77\x70\x01\x32\x88\x00\x0c\x65"
	"\x20\x74\x68\x65\x20\x73\x6f\x66"
	"\x74\x77\x61\x72\x65\x20\x11\x00"
	"\x00";
static const char tm_doc_lzo[]=
	"\x00\x2c\x54\x68\x69\x73\x20\x64"
	"\x6f\x63\x75\x6d\x65\x6e\x74\x20"
	"\x64\x65\x73\x63\x72\x69\x62\x65"
	"\x73\x20\x61\x20\x63\x6f\x6d\x70"
	"\x72\x65\x73\x73\x69\x6f\x6e\x20"
	"\x6d\x65\x74\x68\x6f\x64\x20\x62"
	"\x61\x73\x65\x64\x20\x6f\x6e\x20"
	"\x74\x68\x65\x20\x4c\x5a\x4f\x20"
	"\x2a\x8c\x00\x09\x61\x6c\x67\x6f"
	"\x72\x69\x74\x68\x6d\x2e\x20\x20"
	"\x2e\x54\x01\x03\x66\x69\x6e\x65"
	"\x73\x20\x74\x06\x05\x61\x70\x70"
	"\x6c\x69\x63\x61\x74\x76\x0a\x6f"
	"\x66\x88\x02\x60\x09\x27\xf0\x00"
	"\x0c\x20\x75\x73\x65\x64\x20\x69"
	"\x6e\x20\x55\x42\x49\x46\x53\x2e"
	"\x11\x00\x00";
static const char tm_doc_decomp_lzo[]=
	"\x00\x2b\x54\x68\x69\x73\x20\x64"
	"\x6f\x63\x75\x6d\x65\x6e\x74\x20"
	"\x64\x65\x73\x63\x72\x69\x62\x65"
	"\x73\x20\x61\x20\x63\x6f\x6d\x70"
	"\x72\x65\x73\x73\x69\x6f\x6e\x20"
	"\x6d\x65\x74\x68\x6f\x64\x20\x62"
	"\x61\x73\x65\x64\x20\x6f\x6e\x20"
	"\x74\x68\x65\x20\x4c\x5a\x4f\x2b"
	"\x8c\x00\x0d\x61\x6c\x67\x6f\x72"
	"\x69\x74\x68\x6d\x2e\x20\x20\x54"
	"\x68\x69\x73\x2a\x54\x01\x02\x66"
	"\x69\x6e\x65\x73\x94\x06\x05\x61"
	"\x70\x70\x6c\x69\x63\x61\x74\x76"
	"\x0a\x6f\x66\x88\x02\x60\x09\x27"
	"\xf0\x00\x0c\x20\x75\x73\x65\x64"
	"\x20\x69\x6e\x20\x55\x42\x49\x46"
	"\x53\x2e\x11\x00\x00";
static const char tm_join_decomp_lzo[]=
	"\x00\x0d\x4a\x6f\x69\x6e\x20\x75"
	"\x73\x20\x6e\x6f\x77\x20\x61\x6e"
	"\x64\x20\x73\x68\x61\x72\x65\x20"
	"\x74\x68\x65\x20\x73\x6f\x66\x74"
	"\x77\x70\x01\x01\x4a\x6f\x69\x6e"
	"\x3d\x88\x00\x11\x00\x00";
static const char tm_join_rle[]=
	"\x11\x01\x00\x0d\x4a\x6f\x69\x6e"
	"\x20\x75\x73\x20\x6e\x6f\x77\x20"
	"\x61\x6e\x64\x20\x73\x68\x61\x72"
	"\x65\x20\x74\x68\x65\x20\x73\x6f"
	"\x66\x74\x77\x70\x01\x32\x88\x00"
	"\x0c\x65\x20\x74\x68\x65\x20\x73"
	"\x6f\x66\x74\x77\x61\x72\x65\x20"
	"\x11\x00\x00";
static const char tm_doc_rle[]=
	"\x11\x01\x00\x2c\x54\x68\x69\x73"
	"\x20\x64\x6f\x63\x75\x6d\x65\x6e"
	"\x74\x20\x64\x65\x73\x63\x72\x69"
	"\x62\x65\x73\x20\x61\x20\x63\x6f"
	"\x6d\x70\x72\x65\x73\x73\x69\x6f"
	"\x6e\x20\x6d\x65\x74\x68\x6f\x64"
	"\x20\x62\x61\x73\x65\x64\x20\x6f"
	"\x6e\x20\x74\x68\x65\x20\x4c\x5a"
	"\x4f\x20\x2a\x8c\x00\x09\x61\x6c"
	"\x67\x6f\x72\x69\x74\x68\x6d\x2e"
	"\x20\x20\x2e\x54\x01\x03\x66\x69"
	"\x6e\x65\x73\x20\x74\x06\x05\x61"
	"\x70\x70\x6c\x69\x63\x61\x74\x76"
	"\x0a\x6f\x66\x88\x02\x60\x09\x27"
	"\xf0\x00\x0c\x20\x75\x73\x65\x64"
	"\x20\x69\x6e\x20\x55\x42\x49\x46"
	"\x53\x2e\x11\x00\x00";

_Static_assert(sizeof(tm_join)-1U==70U,"testmgr join length");
_Static_assert(sizeof(tm_doc)-1U==159U,"testmgr doc length");
_Static_assert(sizeof(tm_join_lzo)-1U==57U,"testmgr lzo join length");
_Static_assert(sizeof(tm_doc_lzo)-1U==131U,"testmgr lzo doc length");
_Static_assert(sizeof(tm_doc_decomp_lzo)-1U==133U,"testmgr decomp doc length");
_Static_assert(sizeof(tm_join_decomp_lzo)-1U==46U,"testmgr decomp join length");
_Static_assert(sizeof(tm_join_rle)-1U==59U,"testmgr rle join length");
_Static_assert(sizeof(tm_doc_rle)-1U==133U,"testmgr rle doc length");

static bool compress_exact(const uint8_t*input,size_t input_len,
	const uint8_t*expected,size_t expected_len,bool rle,const char*what){
	size_t unsafe_len=sizeof(lzo_compressed);
	size_t safe_len=sizeof(lzo_compressed_safe);
	int unsafe_result=rle?
		lzorle1x_1_compress(input,input_len,lzo_compressed,&unsafe_len,lzo_work):
		lzo1x_1_compress(input,input_len,lzo_compressed,&unsafe_len,lzo_work);
	int safe_result=rle?
		lzorle1x_1_compress_safe(input,input_len,lzo_compressed_safe,&safe_len,lzo_work):
		lzo1x_1_compress_safe(input,input_len,lzo_compressed_safe,&safe_len,lzo_work);
	bool ok=unsafe_result==LZO_E_OK&&safe_result==LZO_E_OK&&
		unsafe_len==expected_len&&safe_len==expected_len&&
		!memcmp(lzo_compressed,expected,expected_len)&&
		!memcmp(lzo_compressed_safe,expected,expected_len);
	if(!ok){
		failed++;
		log_error("FAIL: lzo: %s output mismatch (r=%d/%d len=%zu/%zu expected=%zu)",
			what,unsafe_result,safe_result,unsafe_len,safe_len,expected_len);
		return false;
	}
	passed++;
	return true;
}

static void testmgr_vector_tests(void){
	(void)compress_exact((const uint8_t*)tm_join,sizeof(tm_join)-1U,
		(const uint8_t*)tm_join_lzo,sizeof(tm_join_lzo)-1U,false,
		"Linux testmgr lzo compression vector 1");
	(void)compress_exact((const uint8_t*)tm_doc,sizeof(tm_doc)-1U,
		(const uint8_t*)tm_doc_lzo,sizeof(tm_doc_lzo)-1U,false,
		"Linux testmgr lzo compression vector 2");
	(void)compress_exact((const uint8_t*)tm_join,sizeof(tm_join)-1U,
		(const uint8_t*)tm_join_rle,sizeof(tm_join_rle)-1U,true,
		"Linux testmgr lzorle compression vector 1");
	(void)compress_exact((const uint8_t*)tm_doc,sizeof(tm_doc)-1U,
		(const uint8_t*)tm_doc_rle,sizeof(tm_doc_rle)-1U,true,
		"Linux testmgr lzorle compression vector 2");
	decode_checked((const uint8_t*)tm_doc_decomp_lzo,
		sizeof(tm_doc_decomp_lzo)-1U,(const uint8_t*)tm_doc,
		sizeof(tm_doc)-1U,"Linux testmgr lzo decompression vector 1");
	decode_checked((const uint8_t*)tm_join_decomp_lzo,
		sizeof(tm_join_decomp_lzo)-1U,(const uint8_t*)tm_join,
		sizeof(tm_join)-1U,"Linux testmgr lzo decompression vector 2");
	decode_checked((const uint8_t*)tm_doc_decomp_lzo,
		sizeof(tm_doc_decomp_lzo)-1U,(const uint8_t*)tm_doc,
		sizeof(tm_doc)-1U,"Linux testmgr lzorle decompression vector 1");
	decode_checked((const uint8_t*)tm_join_rle,
		sizeof(tm_join_rle)-1U,(const uint8_t*)tm_join,
		sizeof(tm_join)-1U,"Linux testmgr lzorle decompression vector 2");
}

static void known_vector_tests(void){
	static const uint8_t empty[]={0x11,0x00,0x00};
	static const uint8_t hello[]={0x16,0x68,0x65,0x6c,0x6c,0x6f,0x11,0x00,0x00};
	static const uint8_t repeat[]={
		0x03,0x68,0x65,0x6c,0x6c,0x6f,0x20,0x32,0x14,0x00,0x0e,
		0x6c,0x6c,0x6f,0x20,0x68,0x65,0x6c,0x6c,0x6f,0x20,0x68,
		0x65,0x6c,0x6c,0x6f,0x21,0x0a,0x11,0x00,0x00,
	};
	static const uint8_t zeros64[]={
		0x02,0x00,0x00,0x00,0x00,0x00,0x20,0x0b,0x10,0x00,0x0c,
		0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
		0x00,0x00,0x00,0x00,0x11,0x00,0x00,
	};
	static const uint8_t expected_repeat[]=
		"hello hello hello hello hello hello hello!\n";
	decode_checked(empty,sizeof(empty),(const uint8_t*)"",0,"liblzo empty vector");
	decode_checked(hello,sizeof(hello),(const uint8_t*)"hello",5,"liblzo hello vector");
	decode_checked(repeat,sizeof(repeat),expected_repeat,
		sizeof(expected_repeat)-1U,"liblzo repeated-literal vector");
	decode_checked(zeros64,sizeof(zeros64),lzo_zeros,64U,"liblzo zero-match vector");
}

static void corrupted_bounds_tests(void){
	static const uint8_t short_one[]={0x11};
	static const uint8_t short_two[]={0x11,0x00};
	static const uint8_t lookbehind[]={0x11,0x04,0x00};
	static const uint8_t hello[]={0x16,0x68,0x65,0x6c,0x6c,0x6f,0x11,0x00,0x00};
	static const size_t output_caps[]={0U,1U,7U,32U,128U,255U};
	static const size_t small_caps[]={0U,1U,2U};
	size_t clen=sizeof(lzo_compressed);
	int r;
	bool ok=true;
	(void)decode_poison_case(short_one,0U,64U,LZO_E_INPUT_OVERRUN,NULL,
		"zero-length input is refused");
	(void)decode_poison_case(short_one,sizeof(short_one),64U,
		LZO_E_INPUT_OVERRUN,NULL,"one-byte input is refused");
	(void)decode_poison_case(short_two,sizeof(short_two),64U,
		LZO_E_INPUT_OVERRUN,NULL,"two-byte input is refused");
	(void)decode_poison_case(lookbehind,sizeof(lookbehind),64U,
		LZO_E_LOOKBEHIND_OVERRUN,NULL,
		"a match before the output start is refused");
	for(unsigned i=0;i<3U;i++){
		size_t capacity=i==0U?0U:i==1U?1U:4U;
		if(!decode_poison_case(hello,sizeof(hello),capacity,
			LZO_E_OUTPUT_OVERRUN,NULL,"undersized hello output is refused"))
			ok=false;
	}
	check(ok,"undersized output for the hello vector is refused");
	r=lzo1x_1_compress_safe(lzo_input,256U,lzo_compressed,&clen,lzo_work);
	if(!check(r==LZO_E_OK&&clen>0U,"fixture compression succeeds"))return;
	ok=true;
	for(size_t cut=0;cut<clen;cut++){
		int rr; size_t uu;
		if(!decode_poison_raw(lzo_compressed,cut,256U,&rr,&uu,
			"truncated stream")||rr>=0){
			ok=false;
			break;
		}
	}
	check(ok,"every truncated stream is rejected without output corruption");
	ok=true;
	for(unsigned i=0;i<sizeof(output_caps)/sizeof(output_caps[0]);i++){
		size_t capacity=output_caps[i];
		int rr; size_t uu;
		if(!decode_poison_raw(lzo_compressed,clen,capacity,&rr,&uu,
			"undersized output")||rr!=LZO_E_OUTPUT_OVERRUN){
			ok=false;
			break;
		}
	}
	check(ok,"undersized outputs report LZO_E_OUTPUT_OVERRUN without overrun");
	ok=true;
	for(size_t i=0;i<clen&&ok;i++){
		memcpy(lzo_corrupt,lzo_compressed,clen);
		for(unsigned bit=0;bit<8U;bit++){
			size_t capacity=(bit&1U)?16U:256U;
			int rr; size_t uu;
			lzo_corrupt[i]^=(uint8_t)(1U<<bit);
			if(!decode_poison_raw(lzo_corrupt,clen,capacity,&rr,&uu,
				"bit-flipped stream")||!lzo_result_valid(rr))ok=false;
			lzo_corrupt[i]^=(uint8_t)(1U<<bit);
			if(!ok)break;
		}
	}
	check(ok,"bit-flipped streams never write beyond the output bound");
	ok=true;
	uint32_t seed=0x6c5a1234U;
	for(unsigned i=0;i<512U;i++){
		size_t length;
		size_t capacity=i%4U==0U?16U:64U;
		int rr; size_t uu;
		seed=seed*1664525U+1013904223U;
		length=(size_t)(seed%65U);
		for(size_t j=0;j<length;j++){
			seed=seed*1664525U+1013904223U;
			lzo_corrupt[j]=(uint8_t)(seed>>24);
		}
		if(!decode_poison_raw(lzo_corrupt,length,capacity,&rr,&uu,
			"malformed random stream")||!lzo_result_valid(rr)){
			ok=false;
			break;
		}
	}
	check(ok,"malformed random streams stay within the output bound");
	ok=true;
	for(unsigned i=0;i<sizeof(small_caps)/sizeof(small_caps[0]);i++){
		size_t capacity=small_caps[i];
		size_t out_len=capacity;
		fill_guards(lzo_out_guard,capacity);
		r=lzo1x_1_compress_safe(lzo_input,256U,lzo_out_guard+LZO_GUARD,
			&out_len,lzo_work);
		if(r!=LZO_E_OUTPUT_OVERRUN||!guards_intact(lzo_out_guard,capacity)){
			ok=false;
			break;
		}
	}
	check(ok,"safe compressor refuses undersized outputs");
	ok=true;
	if(clen>0U&&clen-1U<=512U){
		size_t out_len=clen-1U;
		fill_guards(lzo_out_guard,clen-1U);
		r=lzo1x_1_compress_safe(lzo_input,256U,lzo_out_guard+LZO_GUARD,
			&out_len,lzo_work);
		ok=r==LZO_E_OUTPUT_OVERRUN&&guards_intact(lzo_out_guard,clen-1U);
	}
	check(ok,"safe compressor stops one byte before the stream end");
	ok=true;
	if(clen<=512U){
		size_t out_len=clen;
		fill_guards(lzo_out_guard,clen);
		r=lzo1x_1_compress_safe(lzo_input,256U,lzo_out_guard+LZO_GUARD,
			&out_len,lzo_work);
		ok=r==LZO_E_OK&&out_len==clen&&guards_intact(lzo_out_guard,clen);
	}
	check(ok,"safe compressor fills an exact output buffer");
	{
		size_t out_len=1U;
		fill_guards(lzo_out_guard,1U);
		r=lzorle1x_1_compress_safe(lzo_input,256U,lzo_out_guard+LZO_GUARD,
			&out_len,lzo_work);
		check(r==LZO_E_OUTPUT_OVERRUN&&guards_intact(lzo_out_guard,1U),
			"RLE compressor checks its version prologue");
	}
}

static void zero_extension_tests(void){
	uint8_t zeros[64];
	memset(zeros,0,sizeof(zeros));
	(void)decode_poison_case(zeros,3U,64U,LZO_E_INPUT_OVERRUN,NULL,
		"all-zero t=0 length extension runs out of input");
	(void)decode_poison_case(zeros,sizeof(zeros),64U,LZO_E_INPUT_OVERRUN,NULL,
		"long all-zero t=0 length extension runs out of input");
	(void)decode_poison_case(lzo_zeros,sizeof(lzo_zeros),512U,
		LZO_E_INPUT_OVERRUN,NULL,
		"8KB all-zero length extension runs out of input");
	zeros[0]=0x12U;
	zeros[1]=0x41U;
	zeros[2]=0x20U;
	(void)decode_poison_case(zeros,sizeof(zeros),64U,LZO_E_INPUT_OVERRUN,NULL,
		"all-zero M3 length extension runs out of input");
	zeros[0]=0x10U;
	zeros[1]=0x00U;
	zeros[2]=0x00U;
	(void)decode_poison_case(zeros,sizeof(zeros),64U,LZO_E_INPUT_OVERRUN,NULL,
		"all-zero M4 length extension runs out of input");
}

static void state4_tests(void){
	uint8_t*stream=lzo_compressed_safe;
	size_t n=0,literal_len=2053U;
	stream[n++]=0x00U;
	memset(stream+n,0,7U);
	n+=7U;
	stream[n++]=250U;
	for(size_t i=0;i<literal_len;i++)stream[n++]=(uint8_t)((i*13U+7U)&0xffU);
	stream[n++]=0x00U;
	stream[n++]=0x00U;
	stream[n++]=0x11U;
	stream[n++]=0x00U;
	stream[n++]=0x00U;
	memcpy(lzo_bench_out,stream+9U,literal_len);
	memcpy(lzo_bench_out+literal_len,lzo_bench_out+4U,3U);
	(void)decode_poison_expected(stream,n,lzo_bench_out,literal_len+3U,
		2064U,LZO_E_OK,"state==4 match after a zero-extended literal run");
	{
		static const uint8_t before_output[]={
			0x16,0x68,0x65,0x6c,0x6c,0x6f,0x00,0x00,0x11,0x00,0x00,
		};
		(void)decode_poison_case(before_output,sizeof(before_output),64U,
			LZO_E_LOOKBEHIND_OVERRUN,NULL,
			"state==4 match before the output start is refused");
	}
}

static const uint8_t rle_four[]={
	0x11,0x01,0x03,0x41,0x42,0x43,0x44,0x45,0x46,
	0x18,0xfc,0xff,0x00,0x11,0x00,0x00,
};
static const uint8_t rle_max_run[]={
	0x11,0x01,0x03,0x41,0x42,0x43,0x44,0x45,0x46,
	0x1f,0xfc,0xff,0xff,0x11,0x00,0x00,
};

static void rle_tests(void){
	static const int cut_expected[15]={
		LZO_E_INPUT_OVERRUN,LZO_E_INPUT_OVERRUN,LZO_E_INPUT_OVERRUN,
		LZO_E_LOOKBEHIND_OVERRUN,LZO_E_LOOKBEHIND_OVERRUN,
		LZO_E_INPUT_OVERRUN,LZO_E_INPUT_OVERRUN,LZO_E_INPUT_OVERRUN,
		LZO_E_INPUT_OVERRUN,LZO_E_INPUT_OVERRUN,LZO_E_INPUT_OVERRUN,
		LZO_E_INPUT_OVERRUN,LZO_E_INPUT_OVERRUN,LZO_E_INPUT_OVERRUN,
		LZO_E_INPUT_OVERRUN,
	};
	memset(lzo_bench_out,0,10U);
	memcpy(lzo_bench_out,"ABCDEF",6U);
	(void)decode_poison_expected(rle_four,sizeof(rle_four),lzo_bench_out,10U,64U,
		LZO_E_OK,"RLE zero-run stream decodes");
	for(size_t cut=0;cut<sizeof(rle_four)-1U;cut++)
		(void)decode_poison_case(rle_four,cut,64U,cut_expected[cut],NULL,
			"truncated RLE stream is rejected without overrun");
	memset(lzo_bench_out,0,2057U);
	memcpy(lzo_bench_out,"ABCDEF",6U);
	(void)decode_poison_expected(rle_max_run,sizeof(rle_max_run),lzo_bench_out,
		2057U,2064U,LZO_E_OK,"maximum RLE zero run decodes");
	(void)decode_poison_case(rle_max_run,sizeof(rle_max_run),2050U,
		LZO_E_OUTPUT_OVERRUN,NULL,"RLE zero run respects the output bound");
}

static void rle_bitflip_tests(void){
	size_t clen;
	int r;
	bool ok=true;
	clen=sizeof(lzo_compressed_safe);
	r=lzorle1x_1_compress_safe(lzo_zeros,4096U,lzo_compressed_safe,
		&clen,lzo_work);
	if(!check(r==LZO_E_OK&&clen>0U&&clen<=sizeof(lzo_corrupt),
		"RLE zero fixture compresses"))return;
	for(size_t i=0;i<clen&&ok;i++){
		memcpy(lzo_corrupt,lzo_compressed_safe,clen);
		for(unsigned bit=0;bit<8U;bit++){
			int rr; size_t uu;
			size_t capacity=(bit&1U)?64U:4096U;
			lzo_corrupt[i]^=(uint8_t)(1U<<bit);
			if(!decode_poison_raw(lzo_corrupt,clen,capacity,&rr,&uu,
				"lzorle bit-flipped stream")||!lzo_result_valid(rr))ok=false;
			lzo_corrupt[i]^=(uint8_t)(1U<<bit);
			if(!ok)break;
		}
	}
	check(ok,"lzorle bit-flipped zero stream stays within bounds");
	ok=true;
	clen=sizeof(lzo_compressed_safe);
	r=lzorle1x_1_compress_safe(lzo_input,4096U,lzo_compressed_safe,
		&clen,lzo_work);
	if(!check(r==LZO_E_OK&&clen>0U&&clen<=sizeof(lzo_corrupt),
		"RLE pattern fixture compresses"))return;
	for(size_t i=0;i<clen&&ok;i++){
		memcpy(lzo_corrupt,lzo_compressed_safe,clen);
		for(unsigned bit=0;bit<8U;bit++){
			int rr; size_t uu;
			size_t capacity=(bit&1U)?64U:4096U;
			lzo_corrupt[i]^=(uint8_t)(1U<<bit);
			if(!decode_poison_raw(lzo_corrupt,clen,capacity,&rr,&uu,
				"lzorle bit-flipped pattern")||!lzo_result_valid(rr))ok=false;
			lzo_corrupt[i]^=(uint8_t)(1U<<bit);
			if(!ok)break;
		}
	}
	check(ok,"lzorle bit-flipped pattern stays within bounds");
}

static void not_consumed_tests(void){
	static const uint8_t trailing[]={0x11,0x00,0x00,0x00};
	(void)decode_poison_expected(trailing,sizeof(trailing),
		(const uint8_t*)"",0U,64U,LZO_E_INPUT_NOT_CONSUMED,
		"trailing input after EOF reports LZO_E_INPUT_NOT_CONSUMED");
}

static void m4_64k_tests(void){
	uint8_t*stream=lzo_compressed_safe;
	size_t n=0,used;
	int r;
	const size_t literal_len=49152U;
	stream[n++]=0x00U;
	memset(stream+n,0,192U);
	n+=192U;
	stream[n++]=174U;
	for(size_t i=0;i<literal_len;i++)stream[n++]=(uint8_t)((i*29U+3U)&0xffU);
	stream[n++]=0x18U;
	memset(stream+n,0,64U);
	n+=64U;
	stream[n++]=55U;
	stream[n++]=0xfcU;
	stream[n++]=0xffU;
	stream[n++]=0x11U;
	stream[n++]=0x00U;
	stream[n++]=0x00U;
	r=decode_guard(lzo_out_full,65536U,stream,n,&used);
	check(r==LZO_E_OK&&used==65536U&&guards_intact(lzo_out_full,65536U)&&
		!memcmp(lzo_out_full+LZO_GUARD,stream+194U,literal_len)&&
		!memcmp(lzo_out_full+LZO_GUARD+literal_len,
			lzo_out_full+LZO_GUARD+1U,65536U-literal_len),
		"64KB M4 max-offset stream decodes exactly");
	r=decode_guard(lzo_out_full,65536U,stream,n-5U,&used);
	check(r==LZO_E_INPUT_OVERRUN&&used==literal_len&&
		guards_intact(lzo_out_full,65536U),
		"64KB M4 stream truncated before its offset is refused");
	r=decode_guard(lzo_out_full,65535U,stream,n,&used);
	check(r==LZO_E_OUTPUT_OVERRUN&&used==literal_len&&
		guards_intact(lzo_out_full,65535U),
		"64KB M4 stream respects an undersized output");
}

static uint64_t lzo_mbps(uint64_t bytes,uint64_t ticks,uint64_t frequency){
	if(!ticks||!frequency)return 0;
	return bytes*frequency/ticks/(1024U*1024U);
}

static uint64_t lzo_bench_compress(void){
	const unsigned iterations=32U;
	size_t length=sizeof(lzo_compressed);
	uint64_t frequency=timer_read_freq();
	(void)lzo1x_1_compress(lzo_input,sizeof(lzo_input),lzo_compressed,
		&length,lzo_work);
	uint64_t start=timer_read_tick();
	for(unsigned i=0;i<iterations;i++){
		length=sizeof(lzo_compressed);
		(void)lzo1x_1_compress(lzo_input,sizeof(lzo_input),lzo_compressed,
			&length,lzo_work);
		lzo_sink+=length;
	}
	uint64_t ticks=timer_read_tick()-start;
	return lzo_mbps((uint64_t)sizeof(lzo_input)*iterations,ticks,frequency);
}

static uint64_t lzo_bench_decompress(void){
	const unsigned iterations=256U;
	size_t compressed=sizeof(lzo_compressed),out_len;
	uint64_t frequency=timer_read_freq();
	int r=lzo1x_1_compress_safe(lzo_input,sizeof(lzo_input),lzo_compressed,
		&compressed,lzo_work);
	if(r!=LZO_E_OK)return 0;
	uint64_t start=timer_read_tick();
	for(unsigned i=0;i<iterations;i++){
		out_len=sizeof(lzo_bench_out);
		r=lzo1x_decompress_safe(lzo_compressed,compressed,lzo_bench_out,&out_len);
		if(r!=LZO_E_OK)break;
		lzo_sink+=out_len;
	}
	uint64_t ticks=timer_read_tick()-start;
	return lzo_mbps((uint64_t)sizeof(lzo_bench_out)*iterations,ticks,frequency);
}

static int lzo_selftest(void){
	static const size_t lengths[]={
		0U,1U,2U,3U,4U,5U,15U,16U,17U,18U,19U,20U,21U,31U,32U,33U,
		63U,64U,65U,255U,256U,1023U,1024U,4096U,16384U,65535U,65536U,
	};
	static const size_t random_lengths[]={
		0U,1U,15U,20U,21U,64U,255U,1024U,4096U,
	};
	passed=failed=0;
	fill_compressible(lzo_input,sizeof(lzo_input));
	fill_pattern(lzo_random,sizeof(lzo_random),0xa57c3e19U);
	for(unsigned i=0;i<sizeof(lengths)/sizeof(lengths[0]);i++)
		(void)roundtrip(lzo_input,lengths[i],"compressible pattern",false);
	for(unsigned i=0;i<sizeof(random_lengths)/sizeof(random_lengths[0]);i++)
		(void)roundtrip(lzo_random,random_lengths[i],"incompressible pattern",false);
	(void)roundtrip(lzo_zeros,0U,"RLE empty",true);
	(void)roundtrip(lzo_zeros,4096U,"RLE zero run",true);
	(void)roundtrip(lzo_input,4096U,"RLE pattern",true);
	known_vector_tests();
	testmgr_vector_tests();
	corrupted_bounds_tests();
	zero_extension_tests();
	state4_tests();
	rle_tests();
	rle_bitflip_tests();
	not_consumed_tests();
	m4_64k_tests();
	fill_pattern(lzo_input,sizeof(lzo_input),0x6f3a9c21U);
	memcpy(lzo_input+0x803fU,lzo_input,264U);
	memcpy(lzo_input+0xb000U,lzo_input+0x1000U,512U);
	(void)roundtrip(lzo_input,sizeof(lzo_input),"64KB M4 pattern",false);
	(void)roundtrip(lzo_input,sizeof(lzo_input),"64KB M4 RLE pattern",true);
	fill_compressible(lzo_input,sizeof(lzo_input));
	uint64_t compress=lzo_bench_compress();
	uint64_t decompress=lzo_bench_decompress();
	log_info("lzo benchmark: compress %llu MB/s, decompress %llu MB/s",
		(unsigned long long)compress,(unsigned long long)decompress);
	if(failed)log_error("lzo self test done: %u passed, %u failed",passed,failed);
	else log_info("lzo self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(lzo,"lzo",
	"LZO1X vectors, corrupted-input bounds and benchmarks",lzo_selftest,SELFTEST_EXPLICIT);
