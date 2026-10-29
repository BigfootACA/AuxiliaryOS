/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<compress.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include"internal.h"

static const char*const deflate_names[]={"deflate","raw-deflate",NULL};
static const char*const deflate_exts[]={"deflate",NULL};
static const char*const deflate_mimes[]={"application/x-deflate",NULL};

static int deflate_probe(const void*data,size_t len){
	(void)data;
	(void)len;
	return ENOENT;
}

static int deflate_open(compressor_stream*s){
	(void)s;
	return 0;
}

static void deflate_close(compressor_stream*s){
	(void)s;
}

static void deflate_reset(compressor_stream*s){
	(void)s;
}

static int deflate_encode_header(compressor_stream*s){
	s->stage_len=0;
	s->stage_used=0;
	return compressor_codec_open(s,15);
}

static int deflate_decode_header(compressor_stream*s,compressor_io*io,
	compressor_step*step
){
	int r;
	(void)io;
	if((r=compressor_member_begin(s)))return r;
	if((r=compressor_codec_open(s,15)))return r;
	s->state=COMPRESSOR_STREAM_DATA;
	*step=COMPRESSOR_STEP_MORE;
	return 0;
}

static int deflate_encode_trailer(compressor_stream*s){
	s->stage_len=0;
	s->stage_used=0;
	return 0;
}

static int deflate_decode_trailer(compressor_stream*s,compressor_io*io,
	compressor_step*step
){
	(void)s;
	(void)io;
	(void)step;
	return EBADMSG;
}

static int deflate_boundary(compressor_stream*s,compressor_io*io,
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

static int deflate_finish_boundary(compressor_stream*s,compressor_io*io){
	if(io&&io->input_used<io->input_size&&
		!(s->opts.flags&COMPRESSOR_F_ALLOW_TRAILING))return EBADMSG;
	return 0;
}

static int deflate_validate(const compressor*desc,const compressor_options*opts){
	(void)desc;
	if(opts->checksum!=COMPRESSOR_CHECKSUM_DEFAULT&&
		opts->checksum!=COMPRESSOR_CHECKSUM_NONE)return ENOTSUP;
	return 0;
}

static const compressor_format_ops deflate_ops={
	.probe=deflate_probe,
	.open=deflate_open,
	.close=deflate_close,
	.reset=deflate_reset,
	.encode_header=deflate_encode_header,
	.decode_header=deflate_decode_header,
	.encode_trailer=deflate_encode_trailer,
	.decode_trailer=deflate_decode_trailer,
	.boundary=deflate_boundary,
	.finish_boundary=deflate_finish_boundary,
	.validate_options=deflate_validate,
};

static compressor deflate_desc={
	.name="deflate",
	.names=deflate_names,
	.exts=deflate_exts,
	.mimes=deflate_mimes,
	.codec=&compressor_zlib_codec,
	.ops=&deflate_ops,
#ifdef KERNEL
	.capabilities=COMPRESSOR_CAP_DECOMPRESS,
#else
	.capabilities=COMPRESSOR_CAP_COMPRESS|COMPRESSOR_CAP_DECOMPRESS,
#endif
	.check=COMPRESSOR_CHECK_NONE,
	.trailer_size=0,
	.min_window=32768,
	.checks_input=false,
	.level_min=0,
	.level_max=9,
};

REGISTER_COMPRESSOR(deflate_desc);
