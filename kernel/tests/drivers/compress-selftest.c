/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "compress-test"
#include<defines.h>
#include<compress.h>
#include<crc.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../fixtures/compress-vectors.h"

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
		if(step==COMPRESSOR_STEP_DONE)break;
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

static void vector_tests(void){
	compressor*gzip=compressor_get_by_name("gzip");
	compressor*zlib=compressor_get_by_name("zlib");
	compressor*raw=compressor_get_by_name("deflate");
	uint8_t out[256];
	size_t used;
	check(gzip&&zlib&&raw,"register gzip, zlib and raw deflate");
	if(!gzip||!zlib||!raw)return;
	check((compressor_capabilities(gzip)&COMPRESSOR_CAP_COMPRESS)==0,
		"kernel descriptors are decoder only");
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
	uint8_t input[256],out[256];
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
		&used,&opts)==ENOTSUP,"kernel rejects dictionary on a plain stream");
	compressor_options_init(zlib,&opts);
	opts.dictionary=compress_dictionary;
	opts.dictionary_size=strlen(compress_dictionary);
	check(decode_raw(zlib,compress_zlib_dictionary,sizeof(compress_zlib_dictionary),out,
		sizeof(out),&used,&opts)==ENOTSUP,"kernel has no preset dictionary decoder");
	check(decode_raw(zlib,compress_zlib_dictionary,sizeof(compress_zlib_dictionary),out,
		sizeof(out),&used,NULL)==ENOTSUP,"dictionary stream is rejected");
	compressor_io io={.input=compress_text,.input_size=strlen(compress_text),
		.output=out,.output_size=sizeof(out)};
	check(compressor_compress(gzip,NULL,&io)==ENOTSUP,"kernel has no encoder");
	compressor_stream*stream=NULL;
	compressor_options_init(gzip,&opts);
	opts.output_limit=0;
	check(compressor_stream_open(gzip,COMPRESSOR_OP_DECOMPRESS,&opts,&stream)==EINVAL&&!stream,
		"streaming decoder requires an output limit");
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
	header_tests();
	error_tests();
	stream_test();
	if(failed)log_error("compress self test: %u passed, %u failed",passed,failed);
	else log_info("compress self test: %u passed, 0 failed",passed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(compress,"compress",
	"zlib, gzip and raw deflate streaming decoders",compress_selftest,SELFTEST_DEFAULT);
