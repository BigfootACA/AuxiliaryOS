/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<compress.h>
#include<crc.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include"../../libs/compress/internal.h"
#include"../../kernel/tests/fixtures/compress-vectors.h"

static unsigned checks,failures;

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
	compressor missing={
		.name="missing",.codec="missing",.format=COMPRESSOR_FORMAT_ZLIB,
		.capabilities=COMPRESSOR_CAP_DECOMPRESS,.level_min=0,.level_max=9,
	};
	compressor_options opts;
	compressor_stream*s=NULL;
	compressor_options_init(&missing,&opts);
	opts.output_limit=16;
	errno=EACCES;
	check(compressor_stream_open(&missing,COMPRESSOR_OP_DECOMPRESS,&opts,&s)==ENOTSUP&&
		errno==ENOTSUP&&!s,"provider failure is not masked by stale errno");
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
	decode_expect(zlib,compress_zlib_dictionary,sizeof(compress_zlib_dictionary),
		compress_text,strlen(compress_text),&opts,"zlib preset dictionary");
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
	lookups();
	api_tests();
	decode_vectors();
	header_tests();
	error_tests();
	encode_tests();
	printf("compress: %u checks, %u failures\n",checks,failures);
	return failures?1:0;
}
