/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<compress.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include"internal.h"

static const char*const bzip2_names[]={"bzip2","bz2",NULL};
static const char*const bzip2_exts[]={"bz2","tbz","tbz2",NULL};
static const char*const bzip2_mimes[]={"application/x-bzip2","application/bzip2",NULL};

static int bzip2_probe(const void*data,size_t len){
	const uint8_t*b=data;
	if(len<4||b[0]!='B'||b[1]!='Z'||b[2]!='h'||b[3]<'1'||b[3]>'9')
		return ENOENT;
	return 0;
}

static int bzip2_open(compressor_stream*s){
	(void)s;
	return 0;
}

static void bzip2_close(compressor_stream*s){
	(void)s;
}

static void bzip2_reset(compressor_stream*s){
	(void)s;
}

static int bzip2_encode_header(compressor_stream*s){
	(void)s;
#ifdef KERNEL
	return ENOTSUP;
#else
	s->stage_len=0;
	s->stage_used=0;
	return compressor_codec_open(s,0);
#endif
}

static int bzip2_decode_header(compressor_stream*s,compressor_io*io,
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

static int bzip2_encode_trailer(compressor_stream*s){
	(void)s;
#ifdef KERNEL
	return ENOTSUP;
#else
	s->stage_len=0;
	s->stage_used=0;
	return 0;
#endif
}

static int bzip2_decode_trailer(compressor_stream*s,compressor_io*io,
	compressor_step*step
){
	(void)s;
	(void)io;
	(void)step;
	return EBADMSG;
}

static int bzip2_boundary(compressor_stream*s,compressor_io*io,
	compressor_step*step
){
	size_t avail=io->input_size-io->input_used;
	const uint8_t*bytes=(const uint8_t*)io->input+io->input_used;
	for(size_t i=0;i<avail&&i<4;i++){
		bool match=i==0?bytes[i]=='B':i==1?bytes[i]=='Z':
			i==2?bytes[i]=='h':bytes[i]>='1'&&bytes[i]<='9';
		if(match)continue;
		if(s->opts.flags&COMPRESSOR_F_ALLOW_TRAILING){
			s->state=COMPRESSOR_STREAM_DONE;
			*step=COMPRESSOR_STEP_DONE;
			return 0;
		}
		return EBADMSG;
	}
	if(avail<4){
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

static int bzip2_finish_boundary(compressor_stream*s,compressor_io*io){
	if(io&&io->input_used<io->input_size&&
		!(s->opts.flags&COMPRESSOR_F_ALLOW_TRAILING))return EBADMSG;
	return 0;
}

static int bzip2_validate(const compressor*desc,const compressor_options*opts){
	(void)desc;
	return opts->checksum==COMPRESSOR_CHECKSUM_DEFAULT?0:ENOTSUP;
}

static const compressor_format_ops bzip2_ops={
	.probe=bzip2_probe,
	.open=bzip2_open,
	.close=bzip2_close,
	.reset=bzip2_reset,
	.encode_header=bzip2_encode_header,
	.decode_header=bzip2_decode_header,
	.encode_trailer=bzip2_encode_trailer,
	.decode_trailer=bzip2_decode_trailer,
	.boundary=bzip2_boundary,
	.finish_boundary=bzip2_finish_boundary,
	.validate_options=bzip2_validate,
};

static compressor bzip2_desc={
	.name="bzip2",
	.names=bzip2_names,
	.exts=bzip2_exts,
	.mimes=bzip2_mimes,
	.codec=&compressor_bzip2_codec,
	.ops=&bzip2_ops,
#ifdef KERNEL
	.capabilities=COMPRESSOR_CAP_DECOMPRESS|COMPRESSOR_CAP_MULTI,
#else
	.capabilities=COMPRESSOR_CAP_COMPRESS|COMPRESSOR_CAP_DECOMPRESS|
		COMPRESSOR_CAP_MULTI,
#endif
	.check=COMPRESSOR_CHECK_NONE,
	.trailer_size=0,
	.min_window=0,
	.checks_input=false,
	.level_min=1,
	.level_max=9,
};

REGISTER_COMPRESSOR(bzip2_desc);
