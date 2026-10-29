/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<compress.h>
#include<crc.h>
#include<errno.h>
#include<pthread.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include"../../kernel/lib/compress/internal.h"
#include"../../kernel/tests/fixtures/compress-vectors.h"

static unsigned checks,failures;

#define INIT_THREADS 16

static volatile int init_go,init_ready;
static int init_result[INIT_THREADS];

static void check(bool ok,const char*name){
	if(ok)checks++;
	else{
		failures++;
		printf("FAIL compress: %s (%d)\n",name,errno);
	}
}

static int decode_raw(compressor*c,const void*in,size_t in_len,void*out,size_t out_len,
	size_t*used,const compressor_options*opts
){
	compressor_io io={.input=in,.input_size=in_len,.output=out,.output_size=out_len};
	int r=compressor_decompress(c,opts,&io);
	if(used)*used=io.output_used;
	return r;
}

static int encode_raw(compressor*c,const void*in,size_t in_len,void*out,size_t out_len,
	size_t*used,const compressor_options*opts
){
	compressor_io io={.input=in,.input_size=in_len,.output=out,.output_size=out_len};
	int r=compressor_compress(c,opts,&io);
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

static void*init_worker(void*data){
	int id=(int)(intptr_t)data;
	compressor*gzip;
	compressor*bzip2;
	__atomic_add_fetch(&init_ready,1,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&init_go,__ATOMIC_ACQUIRE));
	gzip=compressor_get_by_name("gzip");
	bzip2=compressor_get_by_name("bzip2");
	init_result[id]=gzip&&bzip2?0:1;
	return NULL;
}

static void init_race_test(void){
	pthread_t threads[INIT_THREADS];
	int started=0,ok=1;
	compressor_test_reset();
	__atomic_store_n(&init_ready,0,__ATOMIC_RELEASE);
	__atomic_store_n(&init_go,0,__ATOMIC_RELEASE);
	for(int i=0;i<INIT_THREADS;i++){
		init_result[i]=1;
		if(pthread_create(&threads[i],NULL,init_worker,(void*)(intptr_t)i))break;
		started++;
	}
	while(__atomic_load_n(&init_ready,__ATOMIC_ACQUIRE)<started);
	__atomic_store_n(&init_go,1,__ATOMIC_RELEASE);
	for(int i=0;i<started;i++){
		if(pthread_join(threads[i],NULL))ok=0;
		if(init_result[i])ok=0;
	}
	check(started==INIT_THREADS&&ok,"concurrent first registration");
}

static void lookups(void){
	compressor*gzip=compressor_get_by_name("GZIP");
	compressor*zlib=compressor_get_by_name("zlib");
	compressor*raw=compressor_get_by_ext(".DEFLATE");
	check(gzip&&gzip==compressor_get_by_name("gz"),"case insensitive name and alias");
	check(zlib&&raw,"all built-in descriptors are registered");
	check(compressor_get_by_ext(".GZ")==gzip,"extension lookup ignores case and dot");
	check(compressor_get_by_filename("archive.TAR.GZ")==gzip,"longest filename suffix lookup");
	check(compressor_get_by_filename("archive.tgz")==gzip,"short filename suffix lookup");
	check(compressor_get_by_mime("Application/GZip; charset=binary")==gzip,"MIME parameters are ignored");
	check(compressor_get_by_format(compress_gzip_hello,sizeof(compress_gzip_hello))==gzip,"gzip magic");
	check(compressor_get_by_format(compress_zlib_hello,2)==zlib,"zlib header magic");
	check(compressor_get_by_format(compress_deflate_hello,sizeof(compress_deflate_hello))==NULL,
		"raw deflate has no reliable magic");
	check(compressor_get_by_format(compress_lz4_frame_hello,4)==
		compressor_get_by_name("lz4"),"lz4 frame magic");
	check(compressor_get_by_format(compress_lz4_legacy_hello,4)==
		compressor_get_by_name("lz4-legacy"),"lz4 legacy magic");
	check(compressor_get_by_format(compress_zstd_hello,4)==
		compressor_get_by_name("zstd"),"zstd magic");
	check(compressor_is_compressed(compress_gzip_empty,sizeof(compress_gzip_empty)),"compressed probe");
	check(!compressor_is_compressed(compress_deflate_hello,sizeof(compress_deflate_hello)),
		"raw data is not reported as compressed");
	check(!compressor_get_by_name("no-such-codec")&&errno==ENOENT,"unknown lookup fails");
	check(gzip&&(compressor_capabilities(gzip)&COMPRESSOR_CAP_COMPRESS)&&
		(compressor_capabilities(gzip)&COMPRESSOR_CAP_DECOMPRESS),"userspace has both directions");
	check(gzip&&compressor_level_min(gzip)==0&&compressor_level_max(gzip)==9,"level range");
	check(!strcmp(compressor_primary_ext(gzip),"gz")&&
		!strcmp(compressor_primary_mime(gzip),"application/gzip"),"primary metadata");
}

static void api_tests(void){
	compressor*xz=compressor_get_by_name("xz");
	compressor_options opts;
	compressor_stream*s=NULL;
	compressor_options_init(xz,&opts);
	opts.output_limit=16;
	errno=EACCES;
	check(compressor_stream_open(xz,COMPRESSOR_OP_COMPRESS,&opts,&s)==ENOTSUP&&
		errno==ENOTSUP&&!s,"decoder-only codec is not masked by stale errno");
	errno=EACCES;
	check(!compressor_get_by_name("no-such-codec")&&errno==ENOENT,
		"lookup failure does not depend on stale errno");
}

static void decode_vectors(void){
	compressor*gzip=compressor_get_by_name("gzip");
	compressor*zlib=compressor_get_by_name("zlib");
	compressor*raw=compressor_get_by_name("deflate");
	compressor_options opts;
	compressor_options_init(zlib,&opts);
	opts.dictionary=compress_dictionary;
	opts.dictionary_size=strlen(compress_dictionary);
	decode_expect(gzip,compress_gzip_hello,sizeof(compress_gzip_hello),
		compress_text,strlen(compress_text),NULL,"gzip vector");
	decode_expect(zlib,compress_zlib_hello,sizeof(compress_zlib_hello),
		compress_text,strlen(compress_text),NULL,"zlib vector");
	decode_expect(raw,compress_deflate_hello,sizeof(compress_deflate_hello),
		compress_text,strlen(compress_text),NULL,"raw deflate vector");
	decode_expect(gzip,compress_gzip_empty,sizeof(compress_gzip_empty),"",0,NULL,"empty gzip");
	decode_expect(zlib,compress_zlib_empty,sizeof(compress_zlib_empty),"",0,NULL,"empty zlib");
	decode_expect(raw,compress_deflate_empty,sizeof(compress_deflate_empty),"",0,NULL,"empty deflate");
	decode_expect(gzip,compress_gzip_two,sizeof(compress_gzip_two),"one\ntwo\n",8,NULL,
		"concatenated gzip members");
	decode_expect(compressor_get_by_name("lz4"),compress_lz4_frame_hello,
		sizeof(compress_lz4_frame_hello),compress_text,strlen(compress_text),
		NULL,"lz4 frame vector");
	decode_expect(compressor_get_by_name("lz4-legacy"),compress_lz4_legacy_hello,
		sizeof(compress_lz4_legacy_hello),compress_text,strlen(compress_text),
		NULL,"lz4 legacy vector");
	decode_expect(compressor_get_by_name("zstd"),compress_zstd_hello,
		sizeof(compress_zstd_hello),compress_text,strlen(compress_text),
		NULL,"zstd vector");
	decode_expect(zlib,compress_zlib_dictionary,sizeof(compress_zlib_dictionary),
		compress_text,strlen(compress_text),&opts,"zlib preset dictionary");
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

static int stream_encode(compressor*c,const void*in,size_t in_len,void*out,size_t out_len,
	size_t*used,const compressor_options*opts);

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
	uint8_t input[256],out[256],compressed[256];
	char expected[64];
	size_t used,compressed_len;
	check(xz&&lzma&&bzip2,"register xz, lzma and bzip2");
	if(!xz||!lzma||!bzip2)return;
	check(compressor_get_by_ext(".XZ")==xz&&compressor_get_by_ext("lzma")==lzma&&
		compressor_get_by_ext("tbz2")==bzip2,"new codec extension lookup");
	check(compressor_get_by_name("bz2")==bzip2&&
		compressor_get_by_mime("application/x-xz")==xz&&
		compressor_get_by_filename("archive.tar.lzma")==lzma,"new codec aliases and MIME");
	check(compressor_get_by_format(compress_xz_hello,sizeof(compress_xz_hello))==xz,
		"xz magic");
	check(compressor_get_by_format(compress_bzip2_hello,sizeof(compress_bzip2_hello))==bzip2,
		"bzip2 magic");
	check((compressor_capabilities(xz)&COMPRESSOR_CAP_COMPRESS)==0&&
		(compressor_capabilities(lzma)&COMPRESSOR_CAP_COMPRESS)==0&&
		(compressor_capabilities(bzip2)&COMPRESSOR_CAP_COMPRESS),
		"xz and lzma are decoder only while bzip2 encodes");
	check(compressor_level_min(bzip2)==1&&compressor_level_max(bzip2)==9,
		"bzip2 level range");

	next_options(xz,&opts);
	decode_expect(xz,compress_xz_hello,sizeof(compress_xz_hello),
		compress_text,strlen(compress_text),&opts,"xz known answer");
	decode_expect(xz,compress_xz_empty,sizeof(compress_xz_empty),"",0,&opts,
		"empty xz stream");
	decode_expect(xz,compress_xz_two,sizeof(compress_xz_two),"one\ntwo\n",8,&opts,
		"concatenated xz streams");
	xz_padding_tests(xz);
	memcpy(input,compress_xz_hello,sizeof(compress_xz_hello));
	memset(input+sizeof(compress_xz_hello),0,4);
	memcpy(input+sizeof(compress_xz_hello)+4,compress_xz_hello,
		sizeof(compress_xz_hello));
	memcpy(expected,compress_text,strlen(compress_text));
	memcpy(expected+strlen(compress_text),compress_text,strlen(compress_text));
	decode_expect(xz,input,sizeof(compress_xz_hello)*2+4,expected,
		strlen(compress_text)*2,&opts,"xz stream padding");
	memcpy(input,compress_xz_hello,sizeof(compress_xz_hello));
	input[sizeof(compress_xz_hello)]=0;
	memcpy(input+sizeof(compress_xz_hello)+1,compress_xz_hello,
		sizeof(compress_xz_hello));
	check(decode_raw(xz,input,sizeof(compress_xz_hello)*2+1,out,sizeof(out),&used,&opts)==
		EBADMSG,"xz invalid stream padding");
	next_options(lzma,&opts);
	decode_expect(lzma,compress_lzma_hello,sizeof(compress_lzma_hello),
		compress_text,strlen(compress_text),&opts,"lzma known answer");
	decode_expect(lzma,compress_lzma_empty,sizeof(compress_lzma_empty),"",0,&opts,
		"empty lzma stream");
	lzma_finish_tests(lzma);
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
	next_options(lzma,&opts);
	opts.output_limit=strlen(compress_text);
	decode_expect(lzma,compress_lzma_hello,sizeof(compress_lzma_hello),
		compress_text,strlen(compress_text),&opts,"lzma exact output limit");
	opts.output_limit=strlen(compress_text)-1;
	check(decode_raw(lzma,compress_lzma_hello,sizeof(compress_lzma_hello),out,sizeof(out),
		&used,&opts)==EFBIG,"lzma output limit probe");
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
	opts.flags=COMPRESSOR_F_NO_CONCAT;
	opts.member_limit=0;
	check(!decode_raw(xz,compress_xz_two,sizeof(compress_xz_two),out,sizeof(out),
		&used,&opts)&&used==4&&!memcmp(out,"one\n",4),"xz no concatenation");
	next_options(bzip2,&opts);
	opts.member_limit=1;
	check(decode_raw(bzip2,compress_bzip2_two,sizeof(compress_bzip2_two),out,sizeof(out),
		&used,&opts)==EFBIG,"bzip2 member limit");
	opts.flags=COMPRESSOR_F_NO_CONCAT;
	opts.member_limit=0;
	check(!decode_raw(bzip2,compress_bzip2_two,sizeof(compress_bzip2_two),out,sizeof(out),
		&used,&opts)&&used==4&&!memcmp(out,"one\n",4),"bzip2 no concatenation");

	memcpy(input,compress_xz_hello,sizeof(compress_xz_hello));
	memcpy(input+sizeof(compress_xz_hello),"junk",4);
	next_options(xz,&opts);
	opts.flags=COMPRESSOR_F_ALLOW_TRAILING;
	check(!decode_raw(xz,input,sizeof(compress_xz_hello)+4,out,sizeof(out),&used,&opts)&&
		used==strlen(compress_text),"xz trailing data");
	next_options(xz,&opts);
	check(decode_raw(xz,input,sizeof(compress_xz_hello)+4,out,sizeof(out),&used,&opts)==
		EBADMSG,"xz trailing data rejected");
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
	memcpy(input,compress_xz_hello,sizeof(compress_xz_hello));
	input[sizeof(compress_xz_hello)-8]^=1;
	check(decode_raw(xz,input,sizeof(compress_xz_hello),out,sizeof(out),&used,&opts)==EBADMSG,
		"corrupt xz index checksum");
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
	memcpy(input,compress_bzip2_hello,sizeof(compress_bzip2_hello));
	input[sizeof(compress_bzip2_hello)-2]^=1;
	check(decode_raw(bzip2,input,sizeof(compress_bzip2_hello),out,sizeof(out),
		&used,&opts)==EBADMSG,"corrupt bzip2 checksum");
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
	next_options(lzma,&opts);
	opts.memory_limit=64U<<10;
	check(decode_raw(lzma,compress_lzma_hello,sizeof(compress_lzma_hello),out,sizeof(out),
		&used,&opts)==EFBIG,"lzma memory limit");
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

	next_options(bzip2,&opts);
	check(!encode_raw(bzip2,compress_text,strlen(compress_text),compressed,
		sizeof(compressed),&compressed_len,&opts)&&
		compressed_len==sizeof(compress_bzip2_hello)&&
		!memcmp(compressed,compress_bzip2_hello,compressed_len),
		"bzip2 encoder matches reference tool");
	check(!decode_raw(bzip2,compressed,compressed_len,out,sizeof(out),&used,&opts)&&
		used==strlen(compress_text)&&!memcmp(out,compress_text,used),
		"bzip2 encoded data round trip");
	check(!encode_raw(bzip2,"",0,compressed,sizeof(compressed),&compressed_len,&opts)&&
		compressed_len==sizeof(compress_bzip2_empty)&&
		!memcmp(compressed,compress_bzip2_empty,compressed_len),
		"empty bzip2 encoder matches reference tool");
	opts.level=1;
	check(!encode_raw(bzip2,compress_text,strlen(compress_text),compressed,
		sizeof(compressed),&compressed_len,&opts)&&compressed_len>4&&
		!memcmp(compressed,"BZh1",4)&&
		!decode_raw(bzip2,compressed,compressed_len,out,sizeof(out),&used,&opts)&&
		used==strlen(compress_text),"bzip2 level one round trip");
	next_options(bzip2,&opts);
	check(encode_raw(bzip2,compress_text,strlen(compress_text),compressed,4,
		&compressed_len,&opts)==ENOSPC,"bzip2 encoded output backpressure");
	check(!encode_raw(bzip2,compress_text,strlen(compress_text),compressed,
		sizeof(compressed),&compressed_len,&opts),"bzip2 encoded output baseline");
	opts.output_limit=compressed_len;
	check(!encode_raw(bzip2,compress_text,strlen(compress_text),compressed,
		sizeof(compressed),&used,&opts)&&used==compressed_len,
		"bzip2 exact encoded output limit");
	next_options(bzip2,&opts);
	check(!stream_encode(bzip2,compress_text,strlen(compress_text),compressed,
		sizeof(compressed),&compressed_len,&opts),"streamed bzip2 encoder");
	check(!decode_raw(bzip2,compressed,compressed_len,out,sizeof(out),&used,&opts)&&
		used==strlen(compress_text)&&!memcmp(out,compress_text,used),
		"streamed bzip2 data decodes");
	next_options(bzip2,&opts);
	opts.window_limit=100000;
	check(encode_raw(bzip2,compress_text,strlen(compress_text),compressed,
		sizeof(compressed),&compressed_len,&opts)==EFBIG,"bzip2 encoder block limit");
	next_options(bzip2,&opts);
	opts.memory_limit=512U<<10;
	check(encode_raw(bzip2,compress_text,strlen(compress_text),compressed,
		sizeof(compressed),&compressed_len,&opts)==EFBIG,"bzip2 encoder memory limit");

	next_options(xz,&opts);
	check(encode_raw(xz,compress_text,strlen(compress_text),compressed,
		sizeof(compressed),&compressed_len,&opts)==ENOTSUP,"xz has no encoder");
	check(encode_raw(lzma,compress_text,strlen(compress_text),compressed,
		sizeof(compressed),&compressed_len,&opts)==ENOTSUP,"lzma has no encoder");

	next_options(xz,&opts);
	opts.output_limit=sizeof(out);
	if(compressor_stream_open(xz,COMPRESSOR_OP_DECOMPRESS,&opts,&stream)||!stream){
		check(false,"open xz stream for cancellation");
		return;
	}
	check(true,"open xz stream for cancellation");
	io.input=compress_xz_hello;
	io.input_size=12;
	io.output=out;
	io.output_size=sizeof(out);
	compressor_stream_process(stream,&io,&step);
	compressor_stream_close(stream);
	check(true,"cancel xz stream after header");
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
	uint8_t input[256];
	uint8_t out[256];
	size_t header=0,length=optional_gzip(input,sizeof(input),&header);
	check(length>0,"construct optional gzip header");
	if(length)decode_expect(gzip,input,length,compress_text,strlen(compress_text),NULL,
		"optional gzip fields and header CRC");
	if(header)input[header-1]^=1;
	if(length)check(decode_raw(gzip,input,length,out,sizeof(out),NULL,NULL)==EBADMSG,
		"corrupt gzip header CRC is rejected");
}

static void error_tests(void){
	compressor*gzip=compressor_get_by_name("gzip");
	compressor*zlib=compressor_get_by_name("zlib");
	compressor_options opts;
	uint8_t input[256],out[256];
	static uint8_t oversize[32769];
	size_t used;
	memcpy(input,compress_gzip_hello,sizeof(compress_gzip_hello));
	input[sizeof(compress_gzip_hello)-8]^=1;
	check(decode_raw(gzip,input,sizeof(compress_gzip_hello),out,sizeof(out),&used,NULL)==EBADMSG,
		"gzip CRC mismatch");
	memcpy(input,compress_zlib_hello,sizeof(compress_zlib_hello));
	input[sizeof(compress_zlib_hello)-1]^=1;
	check(decode_raw(zlib,input,sizeof(compress_zlib_hello),out,sizeof(out),&used,NULL)==EBADMSG,
		"zlib Adler mismatch");
	check(decode_raw(gzip,compress_gzip_hello,sizeof(compress_gzip_hello)-1,out,sizeof(out),
		&used,NULL)==EBADMSG,"truncated gzip trailer");
	check(decode_raw(gzip,compress_gzip_hello,sizeof(compress_gzip_hello),out,5,&used,NULL)==ENOSPC,
		"output buffer backpressure");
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
		&used,&opts)&&used==4&&!memcmp(out,"one\n",4),"no concat stops after one member");
	memcpy(input,compress_gzip_hello,sizeof(compress_gzip_hello));
	memcpy(input+sizeof(compress_gzip_hello),"junk",4);
	compressor_options_init(gzip,&opts);
	opts.flags=COMPRESSOR_F_ALLOW_TRAILING;
	check(!decode_raw(gzip,input,sizeof(compress_gzip_hello)+4,out,sizeof(out),&used,&opts),
		"allowed trailing data");
	check(decode_raw(gzip,input,sizeof(compress_gzip_hello)+4,out,sizeof(out),&used,NULL)==EBADMSG,
		"trailing data is rejected by default");
	compressor_options_init(gzip,&opts);
	opts.flags=COMPRESSOR_F_ALLOW_TRAILING|COMPRESSOR_F_NO_CONCAT;
	check(decode_raw(gzip,compress_gzip_hello,sizeof(compress_gzip_hello),out,sizeof(out),
		&used,&opts)==EINVAL,"conflicting trailing flags");
	compressor_options_init(gzip,&opts);
	opts.block_size=1024;
	check(decode_raw(gzip,compress_gzip_hello,sizeof(compress_gzip_hello),out,sizeof(out),
		&used,&opts)==ENOTSUP,"unsupported encoder block size");
	compressor_options_init(gzip,&opts);
	opts.memory_limit=1024;
	check(decode_raw(gzip,compress_gzip_hello,sizeof(compress_gzip_hello),out,sizeof(out),
		&used,&opts)==EFBIG,"context memory limit");
	compressor_options_init(gzip,&opts);
	opts.memory_limit=1;
	check(decode_raw(gzip,compress_gzip_hello,sizeof(compress_gzip_hello),out,sizeof(out),
		&used,&opts)==EFBIG,"memory limit below stream allocation");
	compressor_options_init(gzip,&opts);
	opts.window_limit=16384;
	check(decode_raw(gzip,compress_gzip_hello,sizeof(compress_gzip_hello),out,sizeof(out),
		&used,&opts)==EFBIG,"gzip window limit");
	compressor_options_init(zlib,&opts);
	opts.window_limit=16384;
	check(decode_raw(zlib,compress_zlib_hello,sizeof(compress_zlib_hello),out,sizeof(out),
		&used,&opts)==EFBIG,"declared zlib window limit");
	compressor_options_init(zlib,&opts);
	opts.dictionary=NULL;
	opts.dictionary_size=0;
	check(decode_raw(zlib,compress_zlib_dictionary,sizeof(compress_zlib_dictionary),out,
		sizeof(out),&used,&opts)==ENOTSUP,"preset dictionary required");
	compressor_options_init(zlib,&opts);
	opts.dictionary="wrong dictionary";
	opts.dictionary_size=strlen("wrong dictionary");
	check(decode_raw(zlib,compress_zlib_dictionary,sizeof(compress_zlib_dictionary),out,
		sizeof(out),&used,&opts)==EBADMSG,"preset dictionary checksum");
	compressor_options_init(zlib,&opts);
	opts.dictionary=compress_dictionary;
	opts.dictionary_size=strlen(compress_dictionary);
	check(decode_raw(zlib,compress_zlib_hello,sizeof(compress_zlib_hello),out,sizeof(out),
		&used,&opts)==EINVAL,"dictionary rejected for a stream without FDICT");
	compressor_options_init(zlib,&opts);
	opts.dictionary=oversize;
	opts.dictionary_size=sizeof(oversize);
	check(decode_raw(zlib,compress_zlib_hello,sizeof(compress_zlib_hello),out,sizeof(out),
		&used,&opts)==EFBIG,"oversized dictionary");
	compressor_options_init(zlib,&opts);
	opts.dictionary=compress_dictionary;
	opts.dictionary_size=0;
	check(decode_raw(zlib,compress_zlib_dictionary,sizeof(compress_zlib_dictionary),out,
		sizeof(out),&used,&opts)==EINVAL,"dictionary without size");
	compressor_options_init(gzip,&opts);
	opts.size=0;
	check(decode_raw(gzip,compress_gzip_hello,sizeof(compress_gzip_hello),out,sizeof(out),
		&used,&opts)==EINVAL,"invalid options size");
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
	size_t used;
	memcpy(input,compress_gzip_two,sizeof(compress_gzip_two));
	next_options(gzip,&opts);
	opts.flags=COMPRESSOR_F_NO_CONCAT;
	check(decode_raw(gzip,input,sizeof(compress_gzip_two),out,sizeof(out),&used,&opts)==0&&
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
	size_t next=member_offset(xz,compress_xz_two,sizeof(compress_xz_two));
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

static int stream_encode(compressor*c,const void*in,size_t in_len,void*out,size_t out_len,
	size_t*used,const compressor_options*opts
){
	compressor_stream*s=NULL;
	compressor_io io={0};
	compressor_step step=COMPRESSOR_STEP_MORE;
	uint8_t byte;
	size_t in_pos=0,out_pos=0;
	bool finishing=false;
	int r;
	*used=0;
	if((r=compressor_stream_open(c,COMPRESSOR_OP_COMPRESS,opts,&s)))return r;
	for(;;){
		if(finishing){
			io.input=NULL;
			io.input_size=0;
			io.input_used=0;
		}else if(io.input_used==io.input_size&&in_pos<in_len){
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
		if(step==COMPRESSOR_STEP_DONE)break;
		if(step==COMPRESSOR_STEP_OUTPUT)continue;
		if(step!=COMPRESSOR_STEP_INPUT){r=EIO;break;}
		if(finishing||io.input_size){r=EIO;break;}
		if(in_pos>=in_len)finishing=true;
	}
	compressor_stream_close(s);
	*used=out_pos;
	return r;
}

static void encode_tests(void){
	static compressor*formats[3];
	static uint8_t data[65536],compressed[70000],plain[70000];
	compressor_options opts;
	size_t compressed_len,plain_len,encoded_len;
	formats[0]=compressor_get_by_name("gzip");
	formats[1]=compressor_get_by_name("zlib");
	formats[2]=compressor_get_by_name("deflate");
	for(unsigned i=0;i<3;i++){
		check(!encode_raw(formats[i],compress_text,strlen(compress_text),compressed,
			sizeof(compressed),&compressed_len,NULL),"encode text");
		check(!decode_raw(formats[i],compressed,compressed_len,plain,sizeof(plain),
			&plain_len,NULL)&&plain_len==strlen(compress_text)&&
			!memcmp(plain,compress_text,plain_len),"encoded text round trip");
		check(!encode_raw(formats[i],"",0,compressed,sizeof(compressed),&compressed_len,NULL)&&
			!decode_raw(formats[i],compressed,compressed_len,plain,sizeof(plain),&plain_len,NULL)&&
			!plain_len,"empty stream round trip");
	}
	compressor_options_init(formats[0],&opts);
	opts.level=0;
	check(!encode_raw(formats[0],compress_text,strlen(compress_text),compressed,
		sizeof(compressed),&compressed_len,&opts)&&
		!decode_raw(formats[0],compressed,compressed_len,plain,sizeof(plain),&plain_len,NULL)&&
		plain_len==strlen(compress_text)&&!memcmp(plain,compress_text,plain_len),
		"level zero round trip");
	compressor_options_init(formats[0],&opts);
	opts.level=9;
	check(!encode_raw(formats[0],compress_text,strlen(compress_text),compressed,
		sizeof(compressed),&compressed_len,&opts)&&
		!decode_raw(formats[0],compressed,compressed_len,plain,sizeof(plain),&plain_len,NULL)&&
		plain_len==strlen(compress_text)&&!memcmp(plain,compress_text,plain_len),
		"level nine round trip");
	compressor_options_init(formats[1],&opts);
	opts.dictionary=compress_dictionary;
	opts.dictionary_size=strlen(compress_dictionary);
	check(!encode_raw(formats[1],compress_text,strlen(compress_text),compressed,
		sizeof(compressed),&compressed_len,&opts)&&
		compressed_len>2&&compressed[0]==0x78&&(compressed[1]&0x20)&&
		!decode_raw(formats[1],compressed,compressed_len,plain,sizeof(plain),&plain_len,&opts)&&
		plain_len==strlen(compress_text)&&!memcmp(plain,compress_text,plain_len),
		"preset dictionary header and round trip");
	check(decode_raw(formats[1],compressed,compressed_len,plain,sizeof(plain),&plain_len,NULL)==
		ENOTSUP,"preset dictionary stream requires dictionary");
	for(size_t i=0;i<sizeof(data);i++)data[i]=(uint8_t)(i*17+i/13);
	check(!encode_raw(formats[0],data,sizeof(data),compressed,sizeof(compressed),
		&compressed_len,NULL)&&!decode_raw(formats[0],compressed,compressed_len,plain,
		sizeof(plain),&plain_len,NULL)&&plain_len==sizeof(data)&&!memcmp(plain,data,plain_len),
		"64 KiB round trip");
	check(encode_raw(formats[0],compress_text,strlen(compress_text),compressed,4,
		&compressed_len,NULL)==ENOSPC,"encoded output backpressure");
	compressor_options_init(formats[0],&opts);
	opts.output_limit=4;
	check(encode_raw(formats[0],compress_text,strlen(compress_text),compressed,
		sizeof(compressed),&compressed_len,&opts)==EFBIG,"encoded output limit");
	check(!encode_raw(formats[0],compress_text,strlen(compress_text),compressed,
		sizeof(compressed),&encoded_len,NULL),"encoded output limit baseline");
	compressor_options_init(formats[0],&opts);
	opts.output_limit=encoded_len;
	check(!encode_raw(formats[0],compress_text,strlen(compress_text),compressed,
		sizeof(compressed),&plain_len,&opts)&&plain_len==encoded_len,
		"exact encoded output limit");
	check(!stream_encode(formats[0],compress_text,strlen(compress_text),compressed,
		sizeof(compressed),&compressed_len,NULL),"streamed encoder with one-byte buffers");
	check(!decode_raw(formats[0],compressed,compressed_len,plain,sizeof(plain),&plain_len,NULL)&&
		plain_len==strlen(compress_text)&&!memcmp(plain,compress_text,plain_len),
		"streamed encoded data decodes");
	check(!stream_decode(formats[0],compressed,compressed_len,plain,sizeof(plain),
		&plain_len,NULL)&&plain_len==strlen(compress_text)&&
		!memcmp(plain,compress_text,plain_len),"streamed decoder with one-byte buffers");
	check(!stream_decode(formats[0],compress_gzip_two,sizeof(compress_gzip_two),plain,
		sizeof(plain),&plain_len,NULL)&&plain_len==8&&!memcmp(plain,"one\ntwo\n",8),
		"streamed concatenated members");
	memcpy(data,compress_gzip_hello,sizeof(compress_gzip_hello));
	memcpy(data+sizeof(compress_gzip_hello),"junk",4);
	compressor_options_init(formats[0],&opts);
	opts.flags=COMPRESSOR_F_ALLOW_TRAILING;
	check(!stream_decode(formats[0],data,sizeof(compress_gzip_hello)+4,plain,sizeof(plain),
		&plain_len,&opts)&&plain_len==strlen(compress_text)&&
		!memcmp(plain,compress_text,plain_len),"streamed trailing data");
	compressor_stream*stream=NULL;
	compressor_io io={.input=compress_text,.input_size=strlen(compress_text),
		.output=compressed,.output_size=sizeof(compressed)};
	compressor_step step;
	compressor_options_init(formats[0],&opts);
	if(!compressor_stream_open(formats[0],COMPRESSOR_OP_COMPRESS,&opts,&stream)){
		check(compressor_stream_finish(stream,&io,&step)==EINVAL,
			"finish rejects new input in header state");
		io.input=compress_text;
		io.input_size=1;
		io.input_used=0;
		io.output_used=0;
		check(!compressor_stream_process(stream,&io,&step),"encoder advances to data state");
		io.input=compress_text+1;
		io.input_size=1;
		io.input_used=0;
		io.output_used=0;
		check(compressor_stream_finish(stream,&io,&step)==EINVAL,
			"finish rejects new input in data state");
	}else check(false,"open encoder for finish contract");
	compressor_stream_close(stream);
}

int main(void){
	init_race_test();
	lookups();
	api_tests();
	allocator_tests();
	decode_vectors();
	next_codec_tests();
	boundary_tests();
	header_tests();
	error_tests();
	encode_tests();
	printf("compress: %u checks, %u failures\n",checks,failures);
	return failures?1:0;
}
