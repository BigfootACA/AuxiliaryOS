/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<compress.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include"internal.h"

static const uint8_t lz4_frame_magic[4]={0x04,0x22,0x4d,0x18};
static const char*const lz4_names[]={"lz4",NULL};
static const char*const lz4_exts[]={"lz4",NULL};
static const char*const lz4_mimes[]={"application/x-lz4",NULL};

static bool lz4_skippable(const uint8_t*b){
	return b[0]>=0x50&&b[0]<=0x5f&&b[1]==0x2a&&b[2]==0x4d&&b[3]==0x18;
}

static int lz4_probe(const void*data,size_t len){
	const uint8_t*b=data;
	if(len<4)return ENOENT;
	if(memcmp(b,lz4_frame_magic,4)&&!lz4_skippable(b))return ENOENT;
	return 0;
}

static int lz4_open(compressor_stream*s){
	(void)s;
	return 0;
}

static void lz4_close(compressor_stream*s){
	(void)s;
}

static void lz4_reset(compressor_stream*s){
	(void)s;
}

static int lz4_encode_header(compressor_stream*s){
	(void)s;
	return ENOTSUP;
}

static int lz4_decode_header(compressor_stream*s,compressor_io*io,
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

static int lz4_encode_trailer(compressor_stream*s){
	(void)s;
	return ENOTSUP;
}

static int lz4_decode_trailer(compressor_stream*s,compressor_io*io,
	compressor_step*step
){
	(void)s;
	(void)io;
	(void)step;
	return EBADMSG;
}

static int lz4_boundary(compressor_stream*s,compressor_io*io,
	compressor_step*step
){
	size_t avail=io->input_size-io->input_used;
	const uint8_t*bytes=(const uint8_t*)io->input+io->input_used;
	bool match=avail>=4&&(!memcmp(bytes,lz4_frame_magic,4)||lz4_skippable(bytes));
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

static int lz4_finish_boundary(compressor_stream*s,compressor_io*io){
	if(io&&io->input_used<io->input_size&&
		!(s->opts.flags&COMPRESSOR_F_ALLOW_TRAILING))return EBADMSG;
	return 0;
}

static int lz4_validate(const compressor*desc,const compressor_options*opts){
	(void)desc;
	(void)opts;
	return 0;
}

static const compressor_format_ops lz4_ops={
	.probe=lz4_probe,
	.open=lz4_open,
	.close=lz4_close,
	.reset=lz4_reset,
	.encode_header=lz4_encode_header,
	.decode_header=lz4_decode_header,
	.encode_trailer=lz4_encode_trailer,
	.decode_trailer=lz4_decode_trailer,
	.boundary=lz4_boundary,
	.finish_boundary=lz4_finish_boundary,
	.validate_options=lz4_validate,
};

static compressor lz4_desc={
	.name="lz4",
	.names=lz4_names,
	.exts=lz4_exts,
	.mimes=lz4_mimes,
	.codec=&compressor_lz4_frame_codec,
	.ops=&lz4_ops,
	.capabilities=COMPRESSOR_CAP_DECOMPRESS|COMPRESSOR_CAP_MULTI,
	.check=COMPRESSOR_CHECK_NONE,
	.trailer_size=0,
	.min_window=0,
	.checks_input=false,
	.level_min=0,
	.level_max=12,
};

REGISTER_COMPRESSOR(lz4_desc);
