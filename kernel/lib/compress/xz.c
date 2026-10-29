/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<compress.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include"internal.h"

static const uint8_t xz_magic[6]={0xfd,'7','z','X','Z',0};
static const char*const xz_names[]={"xz",NULL};
static const char*const xz_exts[]={"xz",NULL};
static const char*const xz_mimes[]={"application/x-xz",NULL};

static int xz_probe(const void*data,size_t len){
	if(len<sizeof(xz_magic)||memcmp(data,xz_magic,sizeof(xz_magic)))return ENOENT;
	return 0;
}

static int xz_open(compressor_stream*s){
	(void)s;
	return 0;
}

static void xz_close(compressor_stream*s){
	(void)s;
}

static void xz_reset(compressor_stream*s){
	(void)s;
}

static int xz_encode_header(compressor_stream*s){
	(void)s;
	return ENOTSUP;
}

static int xz_decode_header(compressor_stream*s,compressor_io*io,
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

static int xz_encode_trailer(compressor_stream*s){
	(void)s;
	return ENOTSUP;
}

static int xz_decode_trailer(compressor_stream*s,compressor_io*io,
	compressor_step*step
){
	(void)s;
	(void)io;
	(void)step;
	return EBADMSG;
}

static int xz_boundary(compressor_stream*s,compressor_io*io,
	compressor_step*step
){
	uint8_t byte;
	size_t avail;
	const uint8_t*bytes;
	while(io->input_used<io->input_size&&
		((const uint8_t*)io->input)[io->input_used]==0){
		compressor_take_input(s,io,&byte);
		s->boundary_pad++;
	}
	avail=io->input_size-io->input_used;
	bytes=(const uint8_t*)io->input+io->input_used;
	if(avail&&(s->boundary_pad&3))return EBADMSG;
	for(size_t i=0;i<avail&&i<sizeof(xz_magic);i++){
		if(bytes[i]==xz_magic[i])continue;
		if(s->opts.flags&COMPRESSOR_F_ALLOW_TRAILING){
			s->state=COMPRESSOR_STREAM_DONE;
			*step=COMPRESSOR_STEP_DONE;
			return 0;
		}
		return EBADMSG;
	}
	if(avail<sizeof(xz_magic)){
		*step=COMPRESSOR_STEP_INPUT;
		return 0;
	}
	if(s->opts.flags&COMPRESSOR_F_NO_CONCAT){
		*step=COMPRESSOR_STEP_MEMBER;
		return 0;
	}
	compressor_member_reset(s);
	*step=COMPRESSOR_STEP_MORE;
	return 0;
}

static int xz_finish_boundary(compressor_stream*s,compressor_io*io){
	if(s->boundary_pad&3)return EBADMSG;
	if(io&&io->input_used<io->input_size&&
		!(s->opts.flags&COMPRESSOR_F_ALLOW_TRAILING))return EBADMSG;
	return 0;
}

static int xz_validate(const compressor*desc,const compressor_options*opts){
	(void)desc;
	if(opts->checksum>COMPRESSOR_CHECKSUM_SHA256)return ENOTSUP;
	return 0;
}

static const compressor_format_ops xz_ops={
	.probe=xz_probe,
	.open=xz_open,
	.close=xz_close,
	.reset=xz_reset,
	.encode_header=xz_encode_header,
	.decode_header=xz_decode_header,
	.encode_trailer=xz_encode_trailer,
	.decode_trailer=xz_decode_trailer,
	.boundary=xz_boundary,
	.finish_boundary=xz_finish_boundary,
	.validate_options=xz_validate,
};

static compressor xz_desc={
	.name="xz",
	.names=xz_names,
	.exts=xz_exts,
	.mimes=xz_mimes,
	.codec=&compressor_xz_codec,
	.ops=&xz_ops,
	.capabilities=COMPRESSOR_CAP_DECOMPRESS|COMPRESSOR_CAP_MULTI,
	.check=COMPRESSOR_CHECK_NONE,
	.trailer_size=0,
	.min_window=0,
	.checks_input=false,
	.level_min=0,
	.level_max=9,
};

REGISTER_COMPRESSOR(xz_desc);
