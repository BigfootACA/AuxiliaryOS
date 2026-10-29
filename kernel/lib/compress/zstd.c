/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<compress.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include"internal.h"

static const uint8_t zstd_magic[4]={0x28,0xb5,0x2f,0xfd};
static const char*const zstd_names[]={"zstd","zst",NULL};
static const char*const zstd_exts[]={"zst","zstd",NULL};
static const char*const zstd_mimes[]={"application/zstd","application/x-zstd",NULL};

static bool zstd_skippable(const uint8_t*b){
	return b[0]>=0x50&&b[0]<=0x5f&&b[1]==0x2a&&b[2]==0x4d&&b[3]==0x18;
}

static int zstd_probe(const void*data,size_t len){
	const uint8_t*b=data;
	if(len<4)return ENOENT;
	if(memcmp(b,zstd_magic,4)&&!zstd_skippable(b))return ENOENT;
	return 0;
}

static int zstd_open(compressor_stream*s){
	(void)s;
	return 0;
}

static void zstd_close(compressor_stream*s){
	(void)s;
}

static void zstd_reset(compressor_stream*s){
	(void)s;
}

static int zstd_encode_header(compressor_stream*s){
	(void)s;
	return ENOTSUP;
}

static int zstd_decode_header(compressor_stream*s,compressor_io*io,
	compressor_step*step
){
	int r;
	(void)io;
	if((r=compressor_member_begin(s)))return r;
	if((r=compressor_codec_open(s,0)))return r;
	s->state=COMPRESSOR_STREAM_DATA;
	*step=COMPRESSOR_STEP_MORE;
	return 0;
}

static int zstd_encode_trailer(compressor_stream*s){
	(void)s;
	return ENOTSUP;
}

static int zstd_decode_trailer(compressor_stream*s,compressor_io*io,
	compressor_step*step
){
	(void)s;
	(void)io;
	(void)step;
	return EBADMSG;
}

static int zstd_boundary(compressor_stream*s,compressor_io*io,
	compressor_step*step
){
	size_t avail=io->input_size-io->input_used;
	const uint8_t*bytes=(const uint8_t*)io->input+io->input_used;
	bool match=avail>=4&&(!memcmp(bytes,zstd_magic,4)||zstd_skippable(bytes));
	if(match){
		if(s->opts.flags&COMPRESSOR_F_NO_CONCAT){
			*step=COMPRESSOR_STEP_MEMBER;
			return 0;
		}
		compressor_member_reset(s);
		*step=COMPRESSOR_STEP_MORE;
		return 0;
	}
	if(avail){
		if(s->opts.flags&COMPRESSOR_F_ALLOW_TRAILING){
			s->state=COMPRESSOR_STREAM_DONE;
			*step=COMPRESSOR_STEP_DONE;
			return 0;
		}
		return EBADMSG;
	}
	*step=COMPRESSOR_STEP_INPUT;
	return 0;
}

static int zstd_finish_boundary(compressor_stream*s,compressor_io*io){
	if(io&&io->input_used<io->input_size&&
		!(s->opts.flags&COMPRESSOR_F_ALLOW_TRAILING))return EBADMSG;
	return 0;
}

static int zstd_validate(const compressor*desc,const compressor_options*opts){
	(void)desc;
	(void)opts;
	return 0;
}

static const compressor_format_ops zstd_ops={
	.probe=zstd_probe,
	.open=zstd_open,
	.close=zstd_close,
	.reset=zstd_reset,
	.encode_header=zstd_encode_header,
	.decode_header=zstd_decode_header,
	.encode_trailer=zstd_encode_trailer,
	.decode_trailer=zstd_decode_trailer,
	.boundary=zstd_boundary,
	.finish_boundary=zstd_finish_boundary,
	.validate_options=zstd_validate,
};

static compressor zstd_desc={
	.name="zstd",
	.names=zstd_names,
	.exts=zstd_exts,
	.mimes=zstd_mimes,
	.codec=&compressor_zstd_codec,
	.ops=&zstd_ops,
	.capabilities=COMPRESSOR_CAP_DECOMPRESS|COMPRESSOR_CAP_MULTI,
	.check=COMPRESSOR_CHECK_NONE,
	.trailer_size=0,
	.min_window=0,
	.checks_input=false,
	.level_min=0,
	.level_max=22,
};

REGISTER_COMPRESSOR(zstd_desc);
