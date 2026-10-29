/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<compress.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include"internal.h"

typedef struct zlib_context{
	uint8_t header[6];
	size_t header_len,header_need;
}zlib_context;

static const char*const zlib_names[]={"zlib",NULL};
static const char*const zlib_exts[]={"zlib",NULL};
static const char*const zlib_mimes[]={"application/zlib","application/x-zlib",NULL};

static int zlib_probe(const void*data,size_t len){
	const uint8_t*b=data;
	if(len<2||(b[0]&0x0f)!=8||(b[0]>>4)>7||
		(((unsigned)b[0]<<8|b[1])%31))return ENOENT;
	return 0;
}

static int zlib_open(compressor_stream*s){
	s->format_ctx=calloc(1,sizeof(zlib_context));
	if(!s->format_ctx)return ENOMEM;
	return 0;
}

static void zlib_close(compressor_stream*s){
	free(s->format_ctx);
	s->format_ctx=NULL;
}

static void zlib_reset(compressor_stream*s){
	memset(s->format_ctx,0,sizeof(zlib_context));
}

static int zlib_encode_header(compressor_stream*s){
	unsigned level=s->opts.level<0?6:(unsigned)s->opts.level;
	unsigned cmf=0x78;
	unsigned flg=(level<=1?0:level<=5?1:level==6?2:3)<<6;
	int r;
	if(s->opts.dictionary){
		if(!s->opts.dictionary_size)return EINVAL;
		flg|=0x20;
		s->use_dictionary=true;
	}
	flg+=(31-(((cmf<<8)|flg)%31))%31;
	s->stage[0]=cmf;
	s->stage[1]=flg;
	s->stage_len=2;
	if(s->use_dictionary){
		compressor_put_be32(s->stage+2,
			compressor_adler32(1,s->opts.dictionary,s->opts.dictionary_size));
		s->stage_len=6;
	}
	s->stage_used=0;
	if((r=compressor_codec_open(s,15)))return r;
	return 0;
}

static int zlib_decode_header(compressor_stream*s,compressor_io*io,
	compressor_step*step
){
	zlib_context*c=s->format_ctx;
	uint8_t byte;
	int r;
	c->header_need=2;
	while(c->header_len<c->header_need){
		if(!compressor_take_input(s,io,&byte)){
			*step=COMPRESSOR_STEP_INPUT;
			return 0;
		}
		c->header[c->header_len++]=byte;
		if(c->header_len==2){
			unsigned cmf=c->header[0],flg=c->header[1],window;
			if((cmf&0x0f)!=8||(cmf>>4)>7)return EBADMSG;
			if(((cmf<<8)|flg)%31)return EBADMSG;
			window=1U<<((cmf>>4)+8);
			if(window>s->opts.window_limit)return EFBIG;
			if(flg&0x20){
				if(!(s->desc->capabilities&COMPRESSOR_CAP_DICTIONARY)||
					!s->opts.dictionary||!s->opts.dictionary_size)return ENOTSUP;
				s->use_dictionary=true;
				c->header_need=6;
			}else if(s->opts.dictionary)return EINVAL;
		}
	}
	if(s->use_dictionary){
		uint32_t id=compressor_get_be32(c->header+2);
		if(id!=compressor_adler32(1,s->opts.dictionary,
			s->opts.dictionary_size))return EBADMSG;
	}
	if((r=compressor_member_begin(s)))return r;
	if((r=compressor_codec_open(s,c->header_len>=2?
		(c->header[0]>>4)+8:15)))return r;
	s->state=COMPRESSOR_STREAM_DATA;
	*step=COMPRESSOR_STEP_MORE;
	return 0;
}

static int zlib_encode_trailer(compressor_stream*s){
	compressor_put_be32(s->stage,s->check);
	s->stage_len=4;
	s->stage_used=0;
	return 0;
}

static int zlib_decode_trailer(compressor_stream*s,compressor_io*io,
	compressor_step*step
){
	uint8_t byte;
	while(s->trailer_used<s->trailer_len){
		if(!compressor_take_input(s,io,&byte)){
			*step=COMPRESSOR_STEP_INPUT;
			return 0;
		}
		s->trailer[s->trailer_used++]=byte;
	}
	if(compressor_get_be32(s->trailer)!=s->check)return EBADMSG;
	s->trailer_used=0;
	s->trailer_len=0;
	s->state=COMPRESSOR_STREAM_BOUNDARY;
	*step=COMPRESSOR_STEP_MORE;
	return 0;
}

static int zlib_boundary(compressor_stream*s,compressor_io*io,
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

static int zlib_finish_boundary(compressor_stream*s,compressor_io*io){
	if(io&&io->input_used<io->input_size&&
		!(s->opts.flags&COMPRESSOR_F_ALLOW_TRAILING))return EBADMSG;
	return 0;
}

static int zlib_validate(const compressor*desc,const compressor_options*opts){
	(void)desc;
	return opts->checksum==COMPRESSOR_CHECKSUM_DEFAULT?0:ENOTSUP;
}

static const compressor_format_ops zlib_ops={
	.probe=zlib_probe,
	.open=zlib_open,
	.close=zlib_close,
	.reset=zlib_reset,
	.encode_header=zlib_encode_header,
	.decode_header=zlib_decode_header,
	.encode_trailer=zlib_encode_trailer,
	.decode_trailer=zlib_decode_trailer,
	.boundary=zlib_boundary,
	.finish_boundary=zlib_finish_boundary,
	.validate_options=zlib_validate,
};

static compressor zlib_desc={
	.name="zlib",
	.names=zlib_names,
	.exts=zlib_exts,
	.mimes=zlib_mimes,
	.codec=&compressor_zlib_codec,
	.ops=&zlib_ops,
#ifdef KERNEL
	.capabilities=COMPRESSOR_CAP_DECOMPRESS,
#else
	.capabilities=COMPRESSOR_CAP_COMPRESS|COMPRESSOR_CAP_DECOMPRESS|
		COMPRESSOR_CAP_DICTIONARY,
#endif
	.check=COMPRESSOR_CHECK_ADLER32,
	.trailer_size=4,
	.min_window=32768,
	.checks_input=true,
	.level_min=0,
	.level_max=9,
};

REGISTER_COMPRESSOR(zlib_desc);
