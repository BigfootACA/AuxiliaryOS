/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<compress.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include"internal.h"

static const char*const lzma_names[]={"lzma",NULL};
static const char*const lzma_exts[]={"lzma",NULL};
static const char*const lzma_mimes[]={"application/x-lzma",NULL};

static int lzma_probe(const void*data,size_t len){
	const uint8_t*b=data;
	if(len<2||b[0]!=0x5d||b[1]!=0x00)return ENOENT;
	return 0;
}

static int lzma_open(compressor_stream*s){
	(void)s;
	return 0;
}

static void lzma_close(compressor_stream*s){
	(void)s;
}

static void lzma_reset(compressor_stream*s){
	(void)s;
}

static int lzma_encode_header(compressor_stream*s){
	(void)s;
	return ENOTSUP;
}

static int lzma_decode_header(compressor_stream*s,compressor_io*io,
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

static int lzma_encode_trailer(compressor_stream*s){
	(void)s;
	return ENOTSUP;
}

static int lzma_decode_trailer(compressor_stream*s,compressor_io*io,
	compressor_step*step
){
	(void)s;
	(void)io;
	(void)step;
	return EBADMSG;
}

static int lzma_boundary(compressor_stream*s,compressor_io*io,
	compressor_step*step
){
	size_t avail=io->input_size-io->input_used;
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

static int lzma_finish_boundary(compressor_stream*s,compressor_io*io){
	if(io&&io->input_used<io->input_size&&
		!(s->opts.flags&COMPRESSOR_F_ALLOW_TRAILING))return EBADMSG;
	return 0;
}

static int lzma_validate(const compressor*desc,const compressor_options*opts){
	(void)desc;
	if(opts->checksum!=COMPRESSOR_CHECKSUM_DEFAULT&&
		opts->checksum!=COMPRESSOR_CHECKSUM_NONE)return ENOTSUP;
	return 0;
}

static const compressor_format_ops lzma_ops={
	.probe=lzma_probe,
	.open=lzma_open,
	.close=lzma_close,
	.reset=lzma_reset,
	.encode_header=lzma_encode_header,
	.decode_header=lzma_decode_header,
	.encode_trailer=lzma_encode_trailer,
	.decode_trailer=lzma_decode_trailer,
	.boundary=lzma_boundary,
	.finish_boundary=lzma_finish_boundary,
	.validate_options=lzma_validate,
};

static compressor lzma_desc={
	.name="lzma",
	.names=lzma_names,
	.exts=lzma_exts,
	.mimes=lzma_mimes,
	.codec=&compressor_lzma_codec,
	.ops=&lzma_ops,
	.capabilities=COMPRESSOR_CAP_DECOMPRESS,
	.check=COMPRESSOR_CHECK_NONE,
	.trailer_size=0,
	.min_window=0,
	.checks_input=false,
	.level_min=0,
	.level_max=9,
};

REGISTER_COMPRESSOR(lzma_desc);
