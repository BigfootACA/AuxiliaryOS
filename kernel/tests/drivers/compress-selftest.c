/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "compress-test"
#include<defines.h>
#include<compress.h>
#include<crc.h>
#include<errno.h>
#include<stdlib.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/mm/fault.h>
#include<kernel/tests/selftest.h>
#include"../fixtures/compress-vectors.h"
#include"../../../kernel/lib/compress/internal.h"
#define Z_PREFIX 1
#define Z_SOLO 1
#define ZLIB_CONST 1
#include"../../../libs/zlib/upstream/zlib.h"
#undef crc32

static unsigned passed,failed;

static bool check(bool ok,const char*name){
	if(ok)passed++;
	else{
		failed++;
		log_error("FAIL: %s (%d)",name,errno);
	}
	return ok;
}

static int decode_raw(compressor*c,const void*in,size_t in_len,void*out,size_t out_len,
	size_t*used,const compressor_options*opts
){
	compressor_io io={.input=in,.input_size=in_len,.output=out,.output_size=out_len};
	int r=compressor_decompress(c,opts,&io);
	if(used)*used=io.output_used;
	return r;
}

static void decode_expect(compressor*c,const void*in,size_t in_len,
	const void*expected,size_t expected_len,const compressor_options*opts,const char*name
){
	uint8_t out[256];
	size_t used=0;
	int r=decode_raw(c,in,in_len,out,sizeof(out),&used,opts);
	check(!r&&used==expected_len&&!memcmp(out,expected,expected_len),name);
}

static int stream_decode(compressor*c,const void*in,size_t in_len,void*out,size_t out_len,
	size_t*used,const compressor_options*opts
){
	compressor_stream*s=NULL;
	compressor_options local;
	compressor_io io={0};
	compressor_step step=COMPRESSOR_STEP_MORE;
	uint8_t byte;
	size_t in_pos=0,out_pos=0;
	bool finishing=false;
	int r;
	*used=0;
	if(!opts||!opts->output_limit){
		if(opts)local=*opts;
		else compressor_options_init(c,&local);
		local.output_limit=out_len;
		opts=&local;
	}
	if((r=compressor_stream_open(c,COMPRESSOR_OP_DECOMPRESS,opts,&s)))return r;
	for(;;){
		if(!io.input_size&&!finishing&&in_pos<in_len){
			io.input=(const uint8_t*)in+in_pos;
			io.input_size=1;
			io.input_used=0;
		}
		io.output=&byte;
		io.output_size=1;
		io.output_used=0;
		r=finishing?compressor_stream_finish(s,&io,&step):
			compressor_stream_process(s,&io,&step);
		if(io.output_used){
			if(out_pos>=out_len){r=ENOSPC;break;}
			((uint8_t*)out)[out_pos++]=byte;
		}
		if(io.input_size&&io.input_used==io.input_size){
			in_pos+=io.input_size;
			io.input_size=0;
			io.input_used=0;
		}
		if(r)break;
		if(step==COMPRESSOR_STEP_DONE||step==COMPRESSOR_STEP_MEMBER)break;
		if(step==COMPRESSOR_STEP_OUTPUT)continue;
		if(step!=COMPRESSOR_STEP_INPUT){r=EIO;break;}
		if(finishing){r=EIO;break;}
		if(io.input_size){
			if(in_pos+io.input_size<in_len){io.input_size++;continue;}
			finishing=true;
			continue;
		}
		if(in_pos>=in_len)finishing=true;
	}
	compressor_stream_close(s);
	*used=out_pos;
	return r;
}

static int prepared_stream_decode(compressor*c,const void*in,size_t in_len,
	void*out,size_t out_len,size_t*used,size_t*prepared,
	size_t*allocations)
{
	compressor_options opts;
	compressor_stream*s=NULL;
	compressor_io io={0};
	compressor_step step=COMPRESSOR_STEP_MORE;
	uint8_t byte;
	size_t in_pos=0,out_pos=0;
	bool finishing=false;
	int r;
	*used=0;
	*prepared=0;
	*allocations=0;
	if((r=compressor_options_init(c,&opts)))return r;
	opts.output_limit=out_len;
	if((r=compressor_stream_open(c,COMPRESSOR_OP_DECOMPRESS,&opts,&s)))return r;
	if((r=compressor_stream_prepare(s,0)))goto out;
	*prepared=compressor_stream_allocations(s);
	for(;;){
		if(!io.input_size&&!finishing&&in_pos<in_len){
			io.input=(const uint8_t*)in+in_pos;
			io.input_size=1;
			io.input_used=0;
		}
		io.output=&byte;
		io.output_size=1;
		io.output_used=0;
		r=finishing?compressor_stream_finish(s,&io,&step):
			compressor_stream_process(s,&io,&step);
		if(io.output_used){
			if(out_pos>=out_len){r=ENOSPC;break;}
			((uint8_t*)out)[out_pos++]=byte;
		}
		if(io.input_size&&io.input_used==io.input_size){
			in_pos+=io.input_size;
			io.input_size=0;
			io.input_used=0;
		}
		if(r)break;
		if(step==COMPRESSOR_STEP_DONE||step==COMPRESSOR_STEP_MEMBER)break;
		if(step==COMPRESSOR_STEP_OUTPUT)continue;
		if(step!=COMPRESSOR_STEP_INPUT){r=EIO;break;}
		if(finishing){r=EIO;break;}
		if(io.input_size){
			if(in_pos+io.input_size<in_len){io.input_size++;continue;}
			finishing=true;
			continue;
		}
		if(in_pos>=in_len)finishing=true;
	}
out:
	if(s)*allocations=compressor_stream_allocations(s);
	compressor_stream_close(s);
	*used=out_pos;
	return r;
}

#define ZLIB_DIRECT_GUARD 32U
#define ZLIB_DIRECT_SLACK (32U<<10)

typedef struct zlib_direct_allocation{
	size_t size;
	uint8_t before[ZLIB_DIRECT_GUARD];
}zlib_direct_allocation;

static bool zlib_direct_corrupted;

static voidpf zlib_direct_zalloc(voidpf opaque,uInt items,uInt size){
	zlib_direct_allocation*allocation;
	size_t bytes,total;
	(void)opaque;
	if(items&&size>SIZE_MAX/items)return NULL;
	bytes=(size_t)items*size;
	if(bytes>SIZE_MAX-sizeof(*allocation)-ZLIB_DIRECT_GUARD-
		ZLIB_DIRECT_SLACK)return NULL;
	total=sizeof(*allocation)+bytes+ZLIB_DIRECT_GUARD+ZLIB_DIRECT_SLACK;
	allocation=malloc(total);
	if(!allocation)return NULL;
	allocation->size=bytes;
	memset(allocation->before,0xa5,sizeof(allocation->before));
	memset((uint8_t*)(allocation+1)+bytes,0x5a,ZLIB_DIRECT_GUARD);
	return allocation+1;
}

static void zlib_direct_zfree(voidpf opaque,voidpf address){
	zlib_direct_allocation*allocation;
	uint8_t*guard;
	(void)opaque;
	if(!address)return;
	allocation=(zlib_direct_allocation*)((uint8_t*)address-
		sizeof(*allocation));
	guard=(uint8_t*)address+allocation->size;
	for(size_t i=0;i<sizeof(allocation->before);i++)
		if(allocation->before[i]!=0xa5)zlib_direct_corrupted=true;
	for(size_t i=0;i<ZLIB_DIRECT_GUARD;i++)
		if(guard[i]!=0x5a)zlib_direct_corrupted=true;
	free(allocation);
}

static void zlib_direct_zero_window_test(const void*encoded,size_t encoded_len,
	const void*expected,size_t expected_len){
	z_stream stream={0};
	static uint8_t output[32769];
	int init,inflate_result=Z_STREAM_ERROR,end=Z_STREAM_ERROR;
	size_t output_used=0;
	bool ok;
	stream.zalloc=zlib_direct_zalloc;
	stream.zfree=zlib_direct_zfree;
	stream.next_in=(const Bytef*)encoded;
	stream.avail_in=(uInt)encoded_len;
	zlib_direct_corrupted=false;
	init=inflateInit2(&stream,0);
	if(init==Z_OK){
		do{
			output_used=(size_t)stream.total_out;
			if(output_used>=sizeof(output))break;
			stream.next_out=output+output_used;
			stream.avail_out=(uInt)((sizeof(output)-output_used)<4096?
				sizeof(output)-output_used:4096);
			inflate_result=inflate(&stream,Z_NO_FLUSH);
		}while(inflate_result==Z_OK&&stream.avail_out==0);
		end=inflateEnd(&stream);
	}
	ok=init==Z_OK&&inflate_result==Z_STREAM_END&&end==Z_OK&&
		stream.total_out==(uLong)expected_len&&
		!memcmp(output,expected,expected_len)&&!zlib_direct_corrupted;
	log_info("inflateInit2(0): init=%d inflate=%d end=%d output=%lu guard=%s",
		init,inflate_result,end,stream.total_out,
		zlib_direct_corrupted?"corrupt":"intact");
	check(ok,"inflateInit2(0) decodes a 32 KiB window without corruption");
}

static void zlib_zero_window_tests(void){
	compressor*zlib=compressor_get_by_name("zlib");
	static uint8_t input[32768],encoded[65536],output[32768];
	compressor_options opts;
	compressor_io io;
	size_t encoded_used=0,used=0,prepared=0,allocations=0;
	int r;
	check(zlib!=NULL,"register zlib for zero-window stream test");
	if(!zlib)return;
	for(size_t i=0;i<sizeof(input);i++)input[i]=(uint8_t)i;
	compressor_options_init(zlib,&opts);
	opts.output_limit=sizeof(encoded);
	io=(compressor_io){.input=input,.input_size=sizeof(input),
		.output=encoded,.output_size=sizeof(encoded)};
	r=compressor_compress(zlib,&opts,&io);
	encoded_used=io.output_used;
	check(!r&&encoded_used>0&&(encoded[0]>>4)==7,
		"produce a zlib stream with a 32 KiB header window");
	if(r)return;
	r=prepared_stream_decode(zlib,encoded,encoded_used,output,sizeof(output),
		&used,&prepared,&allocations);
	check(!r&&!prepared&&allocations>0&&used==sizeof(input)&&
		!memcmp(input,output,sizeof(input)),
		"prepared stream decodes a large window without allocation");
	zlib_direct_zero_window_test(encoded,encoded_used,input,sizeof(input));
}

static void vector_tests(void){
	compressor*gzip=compressor_get_by_name("gzip");
	compressor*zlib=compressor_get_by_name("zlib");
	compressor*raw=compressor_get_by_name("deflate");
	uint8_t out[256];
	size_t used;
	check(gzip&&zlib&&raw,"register gzip, zlib and raw deflate");
	if(!gzip||!zlib||!raw)return;
	check((compressor_capabilities(gzip)&COMPRESSOR_CAP_COMPRESS)==0,
		"gzip kernel descriptor is decoder only");
	check((compressor_capabilities(zlib)&(COMPRESSOR_CAP_COMPRESS|
		COMPRESSOR_CAP_DECOMPRESS|COMPRESSOR_CAP_DICTIONARY))==
		(COMPRESSOR_CAP_COMPRESS|COMPRESSOR_CAP_DECOMPRESS|
		COMPRESSOR_CAP_DICTIONARY),"zlib kernel codec has full support");
	check(!decode_raw(gzip,compress_gzip_hello,sizeof(compress_gzip_hello),out,sizeof(out),
		&used,NULL)&&used==strlen(compress_text)&&!memcmp(out,compress_text,used),
		"gzip known answer");
	check(!decode_raw(zlib,compress_zlib_hello,sizeof(compress_zlib_hello),out,sizeof(out),
		&used,NULL)&&used==strlen(compress_text)&&!memcmp(out,compress_text,used),
		"zlib known answer");
	check(!decode_raw(raw,compress_deflate_hello,sizeof(compress_deflate_hello),out,sizeof(out),
		&used,NULL)&&used==strlen(compress_text)&&!memcmp(out,compress_text,used),
		"raw deflate known answer");
	check(!decode_raw(gzip,compress_gzip_empty,sizeof(compress_gzip_empty),out,sizeof(out),
		&used,NULL)&&!used,"empty gzip");
	check(!decode_raw(zlib,compress_zlib_empty,sizeof(compress_zlib_empty),out,sizeof(out),
		&used,NULL)&&!used,"empty zlib");
	check(!decode_raw(raw,compress_deflate_empty,sizeof(compress_deflate_empty),out,sizeof(out),
		&used,NULL)&&!used,"empty deflate");
	check(!decode_raw(gzip,compress_gzip_two,sizeof(compress_gzip_two),out,sizeof(out),
		&used,NULL)&&used==8&&!memcmp(out,"one\ntwo\n",8),"concatenated gzip members");
}

static int byte_stream_decode(compressor*c,const void*in,size_t in_len,
	void*out,size_t out_len,size_t*used,bool allow_trailing
){
	compressor_stream*s=NULL;
	compressor_options opts;
	compressor_io io={0};
	compressor_step step=COMPRESSOR_STEP_MORE;
	size_t in_pos=0,out_pos=0;
	int r;
	*used=0;
	if((r=compressor_options_init(c,&opts)))return r;
	opts.output_limit=out_len;
	if(allow_trailing)opts.flags=COMPRESSOR_F_ALLOW_TRAILING;
	if((r=compressor_stream_open(c,COMPRESSOR_OP_DECOMPRESS,&opts,&s)))return r;
	while(in_pos<in_len){
		io.input=(const uint8_t*)in+in_pos;
		io.input_size=1;
		io.input_used=0;
		io.output=(uint8_t*)out+out_pos;
		io.output_size=out_len-out_pos;
		io.output_used=0;
		r=compressor_stream_process(s,&io,&step);
		if(io.input_used>io.input_size){r=EOVERFLOW;break;}
		if(io.input_used==io.input_size)in_pos++;
		out_pos+=io.output_used;
		if(r||step==COMPRESSOR_STEP_DONE)break;
		if(step==COMPRESSOR_STEP_OUTPUT)continue;
		if(step!=COMPRESSOR_STEP_INPUT||!io.input_used){r=EIO;break;}
	}
	compressor_stream_close(s);
	*used=out_pos;
	return r;
}

static void lz4_zstd_tests(void){
	compressor*lz4=compressor_get_by_name("lz4");
	compressor*legacy=compressor_get_by_name("lz4-legacy");
	compressor*zstd=compressor_get_by_name("zstd");
	uint8_t out[256];
	size_t used;
	check(lz4&&legacy&&zstd,"register lz4, lz4 legacy and zstd");
	if(!lz4||!legacy||!zstd)return;
	check(compressor_get_by_format(compress_lz4_frame_hello,4)==lz4,
		"lz4 frame magic probe");
	check(compressor_get_by_format(compress_lz4_legacy_hello,4)==legacy,
		"lz4 legacy magic probe");
	check(compressor_get_by_format(compress_zstd_hello,4)==zstd,
		"zstd magic probe");
	check(!decode_raw(lz4,compress_lz4_frame_hello,
		sizeof(compress_lz4_frame_hello),out,sizeof(out),&used,NULL)&&
		used==strlen(compress_text)&&!memcmp(out,compress_text,used),
		"lz4 frame known answer");
	check(!decode_raw(legacy,compress_lz4_legacy_hello,
		sizeof(compress_lz4_legacy_hello),out,sizeof(out),&used,NULL)&&
		used==strlen(compress_text)&&!memcmp(out,compress_text,used),
		"lz4 legacy known answer");
	check(!decode_raw(zstd,compress_zstd_hello,
		sizeof(compress_zstd_hello),out,sizeof(out),&used,NULL)&&
		used==strlen(compress_text)&&!memcmp(out,compress_text,used),
		"zstd known answer");
	check(!stream_decode(zstd,compress_zstd_hello,
		sizeof(compress_zstd_hello),out,sizeof(out),&used,NULL)&&
		used==strlen(compress_text)&&!memcmp(out,compress_text,used),
		"zstd frame decodes across split input calls");
	check(decode_raw(legacy,compress_lz4_legacy_hello,
		sizeof(compress_lz4_legacy_hello)-1,out,sizeof(out),&used,NULL)==
		EBADMSG,"truncated lz4 legacy block");
	uint8_t multi_legacy[sizeof(compress_lz4_legacy_hello)*2];
	size_t multi_size=sizeof(compress_lz4_legacy_hello)*2-5;
	memcpy(multi_legacy,compress_lz4_legacy_hello,
		sizeof(compress_lz4_legacy_hello));
	memcpy(multi_legacy+sizeof(compress_lz4_legacy_hello),
		compress_lz4_legacy_hello+4,sizeof(compress_lz4_legacy_hello)-5);
	check(decode_raw(legacy,multi_legacy,multi_size,out,sizeof(out),&used,NULL)==
		EBADMSG&&used==strlen(compress_text)&&
		!memcmp(out,compress_text,used),
		"truncated lz4 legacy final block after complete blocks");
	uint8_t chunked[sizeof(compress_lz4_legacy_hello)+4];
	memcpy(chunked,compress_lz4_legacy_hello,sizeof(compress_lz4_legacy_hello));
	memcpy(chunked+sizeof(compress_lz4_legacy_hello),
		(const uint8_t[]){0xff,0xff,0xff,0x7f},4);
	int chunk_error=byte_stream_decode(
		legacy,chunked,sizeof(chunked),out,sizeof(out),&used,true
	);
	if(chunk_error||used!=strlen(compress_text))
		log_error("lz4 byte stream: r=%d used=%zu",chunk_error,used);
	check(!chunk_error&&
		used==strlen(compress_text)&&!memcmp(out,compress_text,used),
		"byte-sized lz4 legacy input keeps a trailing header rollback in range");
	check(decode_raw(zstd,compress_zstd_hello,
		sizeof(compress_zstd_hello)-1,out,sizeof(out),&used,NULL)==
		EBADMSG,"truncated zstd frame");
	static const uint8_t zstd_huge_window[]={
		0x28,0xb5,0x2f,0xfd,0x00,0x88
	};
	compressor_options opts;
	compressor_options_init(zstd,&opts);
	opts.window_limit=1U<<20;
	check(decode_raw(zstd,zstd_huge_window,sizeof(zstd_huge_window),out,
		sizeof(out),&used,&opts)==EFBIG,
		"a malformed zstd frame cannot exceed the window limit");
	uint8_t*guarded=vmalloc(PAGE_SIZE);
	if(check(guarded!=NULL,"map a guarded zstd header buffer")){
		memcpy(guarded+PAGE_SIZE-5,compress_zstd_hello,5);
		check(decode_raw(zstd,guarded+PAGE_SIZE-5,5,out,sizeof(out),
			&used,NULL)==EBADMSG,
			"a five-byte zstd header does not read past its input");
		vfree(guarded);
	}
}

static void next_options(compressor*c,compressor_options*opts){
	compressor_options_init(c,opts);
	opts->memory_limit=16U<<20;
	opts->window_limit=16U<<20;
}

static void xz_padding_tests(compressor*xz){
	uint8_t input[sizeof(compress_xz_hello)+11],out[64];
	compressor_options opts;
	size_t used;
	int r;
	next_options(xz,&opts);
	opts.flags=COMPRESSOR_F_ALLOW_TRAILING;
	memcpy(input,compress_xz_hello,sizeof(compress_xz_hello));
	for(size_t pad=0;pad<8;pad++){
		size_t len=sizeof(compress_xz_hello)+pad;
		int expected=(pad&3)?EBADMSG:0;
		memset(input+sizeof(compress_xz_hello),0,pad);
		r=decode_raw(xz,input,len,out,sizeof(out),&used,&opts);
		check(r==expected&&used==strlen(compress_text)&&
			!memcmp(out,compress_text,used),"xz final padding alignment");
		r=stream_decode(xz,input,len,out,sizeof(out),&used,&opts);
		check(r==expected&&used==strlen(compress_text)&&
			!memcmp(out,compress_text,used),"streamed xz final padding alignment");
		memcpy(input+len,"junk",4);
		r=decode_raw(xz,input,len+4,out,sizeof(out),&used,&opts);
		check(r==expected&&used==strlen(compress_text)&&
			!memcmp(out,compress_text,used),"xz trailing padding alignment");
		r=stream_decode(xz,input,len+4,out,sizeof(out),&used,&opts);
		check(r==expected&&used==strlen(compress_text)&&
			!memcmp(out,compress_text,used),"streamed xz trailing padding alignment");
	}
}

static void lzma_finish_tests(compressor*lzma){
	compressor_options opts;
	uint8_t out[256];
	size_t used;
	bool prefixes=true;
	next_options(lzma,&opts);
	decode_expect(lzma,compress_lzma_known_hello,sizeof(compress_lzma_known_hello),
		compress_text,strlen(compress_text),&opts,"lzma known-size stream without marker");
	decode_expect(lzma,compress_lzma_known_empty,sizeof(compress_lzma_known_empty),"",0,&opts,
		"lzma empty known-size stream");
	decode_expect(lzma,compress_lzma_known_marker,sizeof(compress_lzma_known_marker),
		compress_text,strlen(compress_text),&opts,"lzma known-size stream with marker");
	decode_expect(lzma,compress_lzma_known_empty_marker,
		sizeof(compress_lzma_known_empty_marker),"",0,&opts,
		"lzma empty known-size stream with marker");
	check(decode_raw(lzma,compress_lzma_known_empty,13,out,sizeof(out),
		&used,&opts)==EBADMSG,"lzma empty known-size missing range-coder tail");
	opts.output_limit=strlen(compress_text);
	decode_expect(lzma,compress_lzma_known_hello,sizeof(compress_lzma_known_hello),
		compress_text,strlen(compress_text),&opts,"lzma known-size exact output limit");
	opts.output_limit=strlen(compress_text)-1;
	check(decode_raw(lzma,compress_lzma_known_hello,
		sizeof(compress_lzma_known_hello),out,sizeof(out),&used,&opts)==EFBIG,
		"lzma known-size output limit probe");
	next_options(lzma,&opts);
	check(decode_raw(lzma,compress_lzma_known_hello,sizeof(compress_lzma_known_hello),
		out,strlen(compress_text)-1,&used,&opts)==ENOSPC,
		"lzma known-size output backpressure");
	check(decode_raw(lzma,compress_lzma_known_short,sizeof(compress_lzma_known_short),
		out,sizeof(out),&used,&opts)==EBADMSG,"lzma declared size too small");
	check(decode_raw(lzma,compress_lzma_known_long,sizeof(compress_lzma_known_long),
		out,sizeof(out),&used,&opts)==EBADMSG,"lzma declared size too large");
	check(decode_raw(lzma,compress_lzma_known_hello,
		sizeof(compress_lzma_known_hello)-1,out,sizeof(out),&used,&opts)==EBADMSG,
		"lzma known-size residual range-coder tail");
	for(size_t len=0;len<sizeof(compress_lzma_known_hello);len++){
		if(decode_raw(lzma,compress_lzma_known_hello,len,out,sizeof(out),&used,
			&opts)!=EBADMSG)prefixes=false;
	}
	check(prefixes,"lzma known-size truncation at every boundary");
	prefixes=true;
	for(size_t len=0;len<sizeof(compress_lzma_known_empty);len++){
		if(decode_raw(lzma,compress_lzma_known_empty,len,out,sizeof(out),&used,
			&opts)!=EBADMSG)prefixes=false;
	}
	check(prefixes,"lzma empty known-size truncation at every boundary");
	next_options(lzma,&opts);
	check(!stream_decode(lzma,compress_lzma_known_hello,
		sizeof(compress_lzma_known_hello),out,sizeof(out),&used,&opts)&&
		used==strlen(compress_text),"streamed lzma known-size without marker");
	check(stream_decode(lzma,compress_lzma_known_hello,
		sizeof(compress_lzma_known_hello)-1,out,sizeof(out),&used,&opts)==EBADMSG,
		"streamed lzma truncated range-coder tail");
	check(stream_decode(lzma,compress_lzma_known_short,
		sizeof(compress_lzma_known_short),out,sizeof(out),&used,&opts)==EBADMSG,
		"streamed lzma declared size too small");
	check(stream_decode(lzma,compress_lzma_known_long,
		sizeof(compress_lzma_known_long),out,sizeof(out),&used,&opts)==EBADMSG,
		"streamed lzma declared size too large");
	check(stream_decode(lzma,compress_lzma_known_empty,13,out,
		sizeof(out),&used,&opts)==EBADMSG,
		"streamed lzma empty known-size missing range-coder tail");
}

static void next_codec_tests(void){
	compressor*xz=compressor_get_by_name("xz");
	compressor*lzma=compressor_get_by_name("lzma");
	compressor*bzip2=compressor_get_by_name("bzip2");
	compressor_options opts;
	compressor_stream*stream=NULL;
	compressor_io io={0};
	compressor_step step;
	uint8_t input[256],out[256];
	size_t used;
	if(!check(xz&&lzma&&bzip2,"register xz, lzma and bzip2"))return;
	next_options(xz,&opts);
	decode_expect(xz,compress_xz_hello,sizeof(compress_xz_hello),
		compress_text,strlen(compress_text),&opts,"xz known answer");
	decode_expect(xz,compress_xz_empty,sizeof(compress_xz_empty),"",0,&opts,
		"empty xz stream");
	decode_expect(xz,compress_xz_two,sizeof(compress_xz_two),"one\ntwo\n",8,&opts,
		"concatenated xz streams");
	xz_padding_tests(xz);
	next_options(lzma,&opts);
	decode_expect(lzma,compress_lzma_hello,sizeof(compress_lzma_hello),
		compress_text,strlen(compress_text),&opts,"lzma known answer");
	decode_expect(lzma,compress_lzma_empty,sizeof(compress_lzma_empty),"",0,&opts,
		"empty lzma stream");
	lzma_finish_tests(lzma);
	next_options(lzma,&opts);
	next_options(bzip2,&opts);
	decode_expect(bzip2,compress_bzip2_hello,sizeof(compress_bzip2_hello),
		compress_text,strlen(compress_text),&opts,"bzip2 known answer");
	decode_expect(bzip2,compress_bzip2_empty,sizeof(compress_bzip2_empty),"",0,&opts,
		"empty bzip2 stream");
	decode_expect(bzip2,compress_bzip2_two,sizeof(compress_bzip2_two),"one\ntwo\n",8,&opts,
		"concatenated bzip2 streams");

	next_options(xz,&opts);
	opts.output_limit=strlen(compress_text);
	decode_expect(xz,compress_xz_hello,sizeof(compress_xz_hello),
		compress_text,strlen(compress_text),&opts,"xz exact output limit");
	opts.output_limit=strlen(compress_text)-1;
	check(decode_raw(xz,compress_xz_hello,sizeof(compress_xz_hello),out,sizeof(out),
		&used,&opts)==EFBIG,"xz output limit probe");
	next_options(bzip2,&opts);
	opts.output_limit=strlen(compress_text);
	decode_expect(bzip2,compress_bzip2_hello,sizeof(compress_bzip2_hello),
		compress_text,strlen(compress_text),&opts,"bzip2 exact output limit");
	opts.output_limit=strlen(compress_text)-1;
	check(decode_raw(bzip2,compress_bzip2_hello,sizeof(compress_bzip2_hello),out,sizeof(out),
		&used,&opts)==EFBIG,"bzip2 output limit probe");

	next_options(xz,&opts);
	opts.member_limit=1;
	check(decode_raw(xz,compress_xz_two,sizeof(compress_xz_two),out,sizeof(out),
		&used,&opts)==EFBIG,"xz member limit");
	next_options(bzip2,&opts);
	opts.member_limit=1;
	check(decode_raw(bzip2,compress_bzip2_two,sizeof(compress_bzip2_two),out,sizeof(out),
		&used,&opts)==EFBIG,"bzip2 member limit");

	next_options(xz,&opts);
	opts.flags=COMPRESSOR_F_NO_CONCAT;
	check(!decode_raw(xz,compress_xz_two,sizeof(compress_xz_two),out,sizeof(out),
		&used,&opts)&&used==4&&!memcmp(out,"one\n",4),"xz no concatenation");
	next_options(bzip2,&opts);
	opts.flags=COMPRESSOR_F_NO_CONCAT;
	check(!decode_raw(bzip2,compress_bzip2_two,sizeof(compress_bzip2_two),out,sizeof(out),
		&used,&opts)&&used==4&&!memcmp(out,"one\n",4),"bzip2 no concatenation");

	memcpy(input,compress_xz_hello,sizeof(compress_xz_hello));
	memcpy(input+sizeof(compress_xz_hello),"junk",4);
	next_options(xz,&opts);
	opts.flags=COMPRESSOR_F_ALLOW_TRAILING;
	check(!decode_raw(xz,input,sizeof(compress_xz_hello)+4,out,sizeof(out),&used,&opts)&&
		used==strlen(compress_text),"xz trailing data");
	next_options(xz,&opts);
	check(decode_raw(xz,input,sizeof(compress_xz_hello)+4,out,sizeof(out),&used,&opts)==EBADMSG,
		"xz trailing data rejected");

	memcpy(input,compress_bzip2_hello,sizeof(compress_bzip2_hello));
	memcpy(input+sizeof(compress_bzip2_hello),"junk",4);
	next_options(bzip2,&opts);
	opts.flags=COMPRESSOR_F_ALLOW_TRAILING;
	check(!decode_raw(bzip2,input,sizeof(compress_bzip2_hello)+4,out,sizeof(out),&used,&opts)&&
		used==strlen(compress_text),"bzip2 trailing data");
	next_options(bzip2,&opts);
	check(decode_raw(bzip2,input,sizeof(compress_bzip2_hello)+4,out,sizeof(out),&used,&opts)==
		EBADMSG,"bzip2 trailing data rejected");

	memcpy(input,compress_xz_hello,sizeof(compress_xz_hello));
	input[40]^=1;
	next_options(xz,&opts);
	check(decode_raw(xz,input,sizeof(compress_xz_hello),out,sizeof(out),&used,&opts)==EBADMSG,
		"corrupt xz payload");
	memcpy(input,compress_lzma_hello,sizeof(compress_lzma_hello));
	input[20]^=1;
	next_options(lzma,&opts);
	check(decode_raw(lzma,input,sizeof(compress_lzma_hello),out,sizeof(out),
		&used,&opts)==EBADMSG,"corrupt lzma payload");
	memcpy(input,compress_bzip2_hello,sizeof(compress_bzip2_hello));
	input[20]^=1;
	next_options(bzip2,&opts);
	check(decode_raw(bzip2,input,sizeof(compress_bzip2_hello),out,sizeof(out),
		&used,&opts)==EBADMSG,"corrupt bzip2 payload");
	next_options(xz,&opts);
	check(decode_raw(xz,compress_xz_hello,sizeof(compress_xz_hello)-1,out,sizeof(out),
		&used,&opts)==EBADMSG,"truncated xz stream");
	next_options(lzma,&opts);
	check(decode_raw(lzma,compress_lzma_hello,sizeof(compress_lzma_hello)-1,out,sizeof(out),
		&used,&opts)==EBADMSG,"truncated lzma stream");
	next_options(bzip2,&opts);
	check(decode_raw(bzip2,compress_bzip2_hello,sizeof(compress_bzip2_hello)-1,out,sizeof(out),
		&used,&opts)==EBADMSG,"truncated bzip2 stream");

	next_options(xz,&opts);
	opts.window_limit=1U<<20;
	check(decode_raw(xz,compress_xz_hello,sizeof(compress_xz_hello),out,sizeof(out),
		&used,&opts)==EFBIG,"xz dictionary limit");
	next_options(lzma,&opts);
	opts.window_limit=1U<<20;
	check(decode_raw(lzma,compress_lzma_hello,sizeof(compress_lzma_hello),out,sizeof(out),
		&used,&opts)==EFBIG,"lzma dictionary limit");
	next_options(bzip2,&opts);
	opts.window_limit=100000;
	check(decode_raw(bzip2,compress_bzip2_hello,sizeof(compress_bzip2_hello),out,sizeof(out),
		&used,&opts)==EFBIG,"bzip2 block limit");
	next_options(xz,&opts);
	opts.memory_limit=64U<<10;
	check(decode_raw(xz,compress_xz_hello,sizeof(compress_xz_hello),out,sizeof(out),
		&used,&opts)==EFBIG,"xz memory limit");
	next_options(bzip2,&opts);
	opts.memory_limit=512U<<10;
	check(decode_raw(bzip2,compress_bzip2_hello,sizeof(compress_bzip2_hello),out,sizeof(out),
		&used,&opts)==EFBIG,"bzip2 memory limit");

	next_options(xz,&opts);
	check(!stream_decode(xz,compress_xz_two,sizeof(compress_xz_two),out,sizeof(out),
		&used,&opts)&&used==8&&!memcmp(out,"one\ntwo\n",8),
		"streamed xz with one-byte buffers");
	next_options(lzma,&opts);
	check(!stream_decode(lzma,compress_lzma_hello,sizeof(compress_lzma_hello),out,sizeof(out),
		&used,&opts)&&used==strlen(compress_text),"streamed lzma with one-byte buffers");
	next_options(bzip2,&opts);
	check(!stream_decode(bzip2,compress_bzip2_two,sizeof(compress_bzip2_two),out,sizeof(out),
		&used,&opts)&&used==8&&!memcmp(out,"one\ntwo\n",8),
		"streamed bzip2 with one-byte buffers");

	next_options(xz,&opts);
	opts.output_limit=sizeof(out);
	if(!check(!compressor_stream_open(xz,COMPRESSOR_OP_DECOMPRESS,&opts,&stream)&&stream,
		"open xz stream for cancellation"))return;
	io.input=compress_xz_hello;
	io.input_size=12;
	io.output=out;
	io.output_size=sizeof(out);
	compressor_stream_process(stream,&io,&step);
	compressor_stream_close(stream);
	check(true,"cancel xz stream after header");

	io.input=compress_text;
	io.input_size=strlen(compress_text);
	io.input_used=0;
	io.output=out;
	io.output_size=sizeof(out);
	io.output_used=0;
	check(compressor_compress(xz,NULL,&io)==ENOTSUP,"xz has no encoder");
	check(compressor_compress(lzma,NULL,&io)==ENOTSUP,"lzma has no encoder");
	check(compressor_compress(bzip2,NULL,&io)==ENOTSUP,"kernel bzip2 has no encoder");
}

static size_t optional_gzip(uint8_t*out,size_t size,size_t*header_len){
	static const uint8_t extra[]={0x04,0x00,'A','B','C','D'};
	size_t payload=sizeof(compress_gzip_hello)-18;
	size_t p=10;
	uint32_t hcrc;
	if(size<10+sizeof(extra)+6+8+payload+8)return 0;
	memcpy(out,compress_gzip_hello,10);
	out[3]=0x04|0x08|0x10|0x02;
	memcpy(out+p,extra,sizeof(extra));
	p+=sizeof(extra);
	memcpy(out+p,"name",5);
	p+=5;
	memcpy(out+p,"comment",8);
	p+=8;
	hcrc=crc32(out,p);
	out[p++]=hcrc;
	out[p++]=hcrc>>8;
	if(header_len)*header_len=p;
	memcpy(out+p,compress_gzip_hello+10,payload+8);
	return p+payload+8;
}

static void header_tests(void){
	compressor*gzip=compressor_get_by_name("gzip");
	uint8_t input[256],out[256];
	size_t header=0,length=optional_gzip(input,sizeof(input),&header);
	check(length&&!decode_raw(gzip,input,length,out,sizeof(out),NULL,NULL)&&
		!memcmp(out,compress_text,strlen(compress_text)),"optional gzip header fields");
	if(header)input[header-1]^=1;
	check(length&&decode_raw(gzip,input,length,out,sizeof(out),NULL,NULL)==EBADMSG,
		"corrupt gzip header CRC");
}

static void error_tests(void){
	compressor*gzip=compressor_get_by_name("gzip");
	compressor*zlib=compressor_get_by_name("zlib");
	compressor_options opts;
	uint8_t input[256],out[256],encoded[256];
	size_t used;
	memcpy(input,compress_gzip_hello,sizeof(compress_gzip_hello));
	input[sizeof(compress_gzip_hello)-8]^=1;
	check(decode_raw(gzip,input,sizeof(compress_gzip_hello),out,sizeof(out),&used,NULL)==EBADMSG,
		"gzip CRC mismatch");
	memcpy(input,compress_zlib_hello,sizeof(compress_zlib_hello));
	input[sizeof(compress_zlib_hello)-1]^=1;
	check(decode_raw(zlib,input,sizeof(compress_zlib_hello),out,sizeof(out),&used,NULL)==EBADMSG,
		"zlib Adler mismatch");
	memcpy(input,compress_gzip_hello,sizeof(compress_gzip_hello));
	input[sizeof(compress_gzip_hello)-4]^=1;
	check(decode_raw(gzip,input,sizeof(compress_gzip_hello),out,sizeof(out),&used,NULL)==EBADMSG,
		"gzip ISIZE mismatch");
	check(decode_raw(gzip,compress_gzip_hello,sizeof(compress_gzip_hello)-1,out,sizeof(out),
		&used,NULL)==EBADMSG,"truncated stream");
	check(decode_raw(gzip,compress_gzip_hello,sizeof(compress_gzip_hello),out,5,&used,NULL)==ENOSPC,
		"output backpressure");
	compressor_options_init(gzip,&opts);
	opts.output_limit=10;
	check(decode_raw(gzip,compress_gzip_hello,sizeof(compress_gzip_hello),out,sizeof(out),
		&used,&opts)==EFBIG,"output limit");
	compressor_options_init(gzip,&opts);
	opts.output_limit=strlen(compress_text)-1;
	check(decode_raw(gzip,compress_gzip_hello,sizeof(compress_gzip_hello),out,sizeof(out),
		&used,&opts)==EFBIG,"probe rejects output ending at limit plus one");
	compressor_options_init(gzip,&opts);
	opts.output_limit=strlen(compress_text);
	check(!decode_raw(gzip,compress_gzip_hello,sizeof(compress_gzip_hello),out,sizeof(out),
		&used,&opts)&&used==strlen(compress_text),"exact output limit");
	compressor_options_init(gzip,&opts);
	opts.member_limit=1;
	check(decode_raw(gzip,compress_gzip_two,sizeof(compress_gzip_two),out,sizeof(out),
		&used,&opts)==EFBIG,"member limit");
	compressor_options_init(gzip,&opts);
	opts.flags=COMPRESSOR_F_NO_CONCAT;
	check(!decode_raw(gzip,compress_gzip_two,sizeof(compress_gzip_two),out,sizeof(out),
		&used,&opts)&&used==4&&!memcmp(out,"one\n",4),"no concat");
	memcpy(input,compress_gzip_hello,sizeof(compress_gzip_hello));
	memcpy(input+sizeof(compress_gzip_hello),"junk",4);
	compressor_options_init(gzip,&opts);
	opts.flags=COMPRESSOR_F_ALLOW_TRAILING;
	check(!decode_raw(gzip,input,sizeof(compress_gzip_hello)+4,out,sizeof(out),&used,&opts),
		"allowed trailing data");
	check(decode_raw(gzip,input,sizeof(compress_gzip_hello)+4,out,sizeof(out),&used,NULL)==EBADMSG,
		"trailing data rejected by default");
	compressor_options_init(gzip,&opts);
	opts.window_limit=16384;
	check(decode_raw(gzip,compress_gzip_hello,sizeof(compress_gzip_hello),out,sizeof(out),
		&used,&opts)==EFBIG,"gzip window limit");
	compressor_options_init(gzip,&opts);
	opts.memory_limit=1024;
	check(decode_raw(gzip,compress_gzip_hello,sizeof(compress_gzip_hello),out,sizeof(out),
		&used,&opts)==EFBIG,"kernel memory limit");
	compressor_options_init(gzip,&opts);
	opts.memory_limit=1;
	check(decode_raw(gzip,compress_gzip_hello,sizeof(compress_gzip_hello),out,sizeof(out),
		&used,&opts)==EFBIG,"memory limit below stream allocation");
	compressor_options_init(zlib,&opts);
	opts.dictionary=compress_dictionary;
	opts.dictionary_size=strlen(compress_dictionary);
	check(decode_raw(zlib,compress_zlib_hello,sizeof(compress_zlib_hello),out,sizeof(out),
		&used,&opts)==EINVAL,"reject a dictionary for a plain zlib stream");
	compressor_options_init(zlib,&opts);
	opts.dictionary=compress_dictionary;
	opts.dictionary_size=strlen(compress_dictionary);
	decode_expect(zlib,compress_zlib_dictionary,sizeof(compress_zlib_dictionary),
		compress_text,strlen(compress_text),&opts,"zlib preset dictionary decoder");
	check(decode_raw(zlib,compress_zlib_dictionary,sizeof(compress_zlib_dictionary),out,
		sizeof(out),&used,NULL)==ENOTSUP,"dictionary stream is rejected");
	compressor_io io={.input=compress_text,.input_size=strlen(compress_text),
		.output=out,.output_size=sizeof(out)};
	check(compressor_compress(gzip,NULL,&io)==ENOTSUP,"kernel has no encoder");
	compressor_options_init(zlib,&opts);
	io=(compressor_io){.input=compress_text,.input_size=strlen(compress_text),
		.output=encoded,.output_size=sizeof(encoded)};
	check(!compressor_compress(zlib,&opts,&io)&&io.output_used,
		"zlib kernel encoder produces a stream");
	check(!decode_raw(zlib,encoded,io.output_used,out,sizeof(out),&used,NULL)&&
		used==strlen(compress_text)&&!memcmp(out,compress_text,used),
		"zlib kernel encoder round trip");
	compressor_stream*stream=NULL;
	compressor_options_init(gzip,&opts);
	opts.output_limit=0;
	check(compressor_stream_open(gzip,COMPRESSOR_OP_DECOMPRESS,&opts,&stream)==EINVAL&&!stream,
		"streaming decoder requires an output limit");
}

static void allocator_tests(void){
	size_t bytes=0;
	check(compressor_memory_fits(0,0,0),"allocator accepts empty request");
	check(!compressor_memory_fits(9,8,0),"allocator rejects used above limit");
	check(!compressor_memory_fits(7,8,2),"allocator rejects request above budget");
	check(compressor_memory_fits(7,8,1),"allocator accepts request at budget");
	check(compressor_mul_overflow(SIZE_MAX,2,&bytes),"allocator rejects size overflow");
	check(!compressor_mul_overflow(10,20,&bytes)&&bytes==200,
		"allocator multiplies small allocation");
}

static size_t member_offset(compressor*c,const void*in,size_t len){
	const uint8_t*bytes=in;
	size_t need=!strcmp(c->name,"xz")?6:
		!strcmp(c->name,"bzip2")?4:3;
	for(size_t i=1;i+need<=len;i++){
		if(!strcmp(c->name,"gzip"))
			if(!memcmp(bytes+i,compress_gzip_hello,3))return i;
		if(!strcmp(c->name,"xz"))
			if(!memcmp(bytes+i,compress_xz_hello,6))return i;
		if(!strcmp(c->name,"bzip2")&&bytes[i]=='B'&&bytes[i+1]=='Z'&&
			bytes[i+2]=='h'&&bytes[i+3]>='1'&&bytes[i+3]<='9')return i;
	}
	return 0;
}

static void no_concat_boundary_tests(compressor*c,const void*in,size_t len,
	size_t first_len,const char*name
){
	compressor_options opts;
	compressor_stream*stream=NULL;
	compressor_io io={0};
	compressor_step step;
	uint8_t out[64];
	size_t next=member_offset(c,in,len);
	int r;
	next_options(c,&opts);
	opts.flags=COMPRESSOR_F_NO_CONCAT;
	opts.output_limit=sizeof(out);
	if(compressor_stream_open(c,COMPRESSOR_OP_DECOMPRESS,&opts,&stream)){
		check(false,name);
		return;
	}
	io.input=in;
	io.input_size=len;
	io.output=out;
	io.output_size=sizeof(out);
	r=compressor_stream_process(stream,&io,&step);
	check(!r,name);
	check(step==COMPRESSOR_STEP_MEMBER,"no concat reports a member step");
	check(io.output_used==first_len,"no concat stops output at the first member");
	check(next,"member boundary fixture contains a second member");
	check(io.input_used==next,"no concat leaves input at the next member");
	io.input_used=next;
	io.output_size=sizeof(out);
	io.output_used=0;
	check(compressor_stream_finish(stream,&io,&step)==EBADMSG,
		"finish rejects a member left by no concat");
	compressor_stream_close(stream);
}

static void boundary_tests(void){
	compressor*gzip=compressor_get_by_name("gzip");
	compressor*xz=compressor_get_by_name("xz");
	compressor*lzma=compressor_get_by_name("lzma");
	compressor*bzip2=compressor_get_by_name("bzip2");
	compressor_options opts;
	uint8_t input[256],out[256];
	size_t used,next;
	memcpy(input,compress_gzip_two,sizeof(compress_gzip_two));
	next_options(gzip,&opts);
	opts.flags=COMPRESSOR_F_NO_CONCAT;
	check(!decode_raw(gzip,input,sizeof(compress_gzip_two),out,sizeof(out),&used,&opts)&&
		used==4,"gzip no concat keeps the next member");
	memcpy(input,compress_lzma_hello,sizeof(compress_lzma_hello));
	memcpy(input+sizeof(compress_lzma_hello),"junk",4);
	next_options(lzma,&opts);
	check(decode_raw(lzma,input,sizeof(compress_lzma_hello)+4,out,sizeof(out),&used,&opts)==
		EBADMSG,"lzma trailing data is rejected");
	opts.flags=COMPRESSOR_F_ALLOW_TRAILING;
	check(!decode_raw(lzma,input,sizeof(compress_lzma_hello)+4,out,sizeof(out),&used,&opts)&&
		used==strlen(compress_text),"lzma allowed trailing data");
	opts.flags=COMPRESSOR_F_NO_CONCAT;
	check(decode_raw(lzma,input,sizeof(compress_lzma_hello)+4,out,sizeof(out),&used,&opts)==
		EBADMSG,"lzma no concat rejects trailing data");
	no_concat_boundary_tests(gzip,compress_gzip_two,sizeof(compress_gzip_two),4,
		"gzip no concat reports next member");
	no_concat_boundary_tests(xz,compress_xz_two,sizeof(compress_xz_two),4,
		"xz no concat reports next member");
	no_concat_boundary_tests(bzip2,compress_bzip2_two,sizeof(compress_bzip2_two),4,
		"bzip2 no concat reports next member");
	memcpy(input,compress_gzip_hello,sizeof(compress_gzip_hello));
	memcpy(input+sizeof(compress_gzip_hello),"junk",4);
	next_options(gzip,&opts);
	opts.flags=COMPRESSOR_F_NO_CONCAT;
	check(decode_raw(gzip,input,sizeof(compress_gzip_hello)+4,out,sizeof(out),&used,&opts)==
		EBADMSG,"gzip no concat rejects trailing data");
	next=member_offset(xz,compress_xz_two,sizeof(compress_xz_two));
	next_options(xz,&opts);
	opts.member_limit=1;
	memcpy(input,compress_xz_two,next+6);
	check(decode_raw(xz,input,next+6,out,sizeof(out),&used,&opts)==EFBIG,
		"member limit counts a recognized next header");
	next_options(xz,&opts);
	opts.member_limit=2;
	check(decode_raw(xz,input,next+6,out,sizeof(out),&used,&opts)==EBADMSG,
		"truncated next member is rejected after the limit check");
	next=member_offset(bzip2,compress_bzip2_two,sizeof(compress_bzip2_two));
	next_options(bzip2,&opts);
	opts.member_limit=1;
	memcpy(input,compress_bzip2_two,next+4);
	check(decode_raw(bzip2,input,next+4,out,sizeof(out),&used,&opts)==EFBIG,
		"bzip2 member limit counts a recognized next header");
	next_options(bzip2,&opts);
	opts.member_limit=2;
	check(decode_raw(bzip2,input,next+4,out,sizeof(out),&used,&opts)==EBADMSG,
		"truncated bzip2 next member is rejected");
	for(size_t len=0;len<8;len++)
		check(decode_raw(bzip2,compress_bzip2_hello,len,out,sizeof(out),&used,&opts)==EBADMSG,
			"truncated bzip2 header and magic");
}

static void stream_test(void){
	compressor*gzip=compressor_get_by_name("gzip");
	compressor_options opts;
	compressor_stream*stream=NULL;
	compressor_io io={0};
	compressor_step step;
	uint8_t out[256];
	size_t used;
	int r;
	compressor_options_init(gzip,&opts);
	opts.output_limit=sizeof(out);
	if(!check(!compressor_stream_open(gzip,COMPRESSOR_OP_DECOMPRESS,&opts,&stream)&&stream,
		"open streaming decoder"))return;
	io.input=compress_gzip_hello;
	io.input_size=sizeof(compress_gzip_hello);
	io.output=out;
	io.output_size=sizeof(out);
	r=compressor_stream_process(stream,&io,&step);
	check(!r&&step==COMPRESSOR_STEP_INPUT&&io.output_used==strlen(compress_text)&&
		!memcmp(out,compress_text,io.output_used),"streaming decoder drains input");
	io.input=NULL;
	io.input_size=0;
	io.input_used=0;
	io.output_size=sizeof(out);
	io.output_used=0;
	r=compressor_stream_finish(stream,&io,&step);
	check(!r&&step==COMPRESSOR_STEP_DONE,"streaming decoder finalizes at end of input");
	compressor_stream_close(stream);
	check(!stream_decode(gzip,compress_gzip_two,sizeof(compress_gzip_two),out,sizeof(out),
		&used,NULL)&&used==8&&!memcmp(out,"one\ntwo\n",8),
		"streamed concatenated members with one-byte buffers");
}

static int compress_selftest(void){
	passed=failed=0;
	vector_tests();
	zlib_zero_window_tests();
	lz4_zstd_tests();
	allocator_tests();
	next_codec_tests();
	boundary_tests();
	header_tests();
	error_tests();
	stream_test();
	if(failed)log_error("compress self test: %u passed, %u failed",passed,failed);
	else log_info("compress self test: %u passed, 0 failed",passed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(compress,"compress",
	"zlib, xz, lzma and bzip2 streaming decoders",compress_selftest,SELFTEST_DEFAULT);
