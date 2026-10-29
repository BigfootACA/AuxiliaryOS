/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<compress.h>
#include<crc.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include"internal.h"

#define GZ_FTEXT 0x01
#define GZ_FHCRC 0x02
#define GZ_FEXTRA 0x04
#define GZ_FNAME 0x08
#define GZ_FCOMMENT 0x10

typedef enum gzip_state{
	GZ_MAGIC0,
	GZ_MAGIC1,
	GZ_METHOD,
	GZ_FLAGS,
	GZ_TIME0,
	GZ_TIME1,
	GZ_TIME2,
	GZ_TIME3,
	GZ_XFL,
	GZ_OS,
	GZ_XLEN0,
	GZ_XLEN1,
	GZ_EXTRA,
	GZ_NAME,
	GZ_COMMENT,
	GZ_HCRC0,
	GZ_HCRC1,
	GZ_DONE,
}gzip_state;

typedef struct gzip_context{
	gzip_state state;
	uint32_t header_crc;
	uint16_t skip,xlen,hcrc;
	uint8_t flags;
}gzip_context;

static const char*const gzip_names[]={"gzip","gz",NULL};
static const char*const gzip_exts[]={"gz","tgz",NULL};
static const char*const gzip_mimes[]={"application/gzip","application/x-gzip",NULL};

static int gzip_probe(const void*data,size_t len){
	const uint8_t*b=data;
	if(len<3||b[0]!=0x1f||b[1]!=0x8b||b[2]!=8)return ENOENT;
	return 0;
}

static int gzip_open(compressor_stream*s){
	s->format_ctx=calloc(1,sizeof(gzip_context));
	if(!s->format_ctx)return ENOMEM;
	return 0;
}

static void gzip_close(compressor_stream*s){
	free(s->format_ctx);
	s->format_ctx=NULL;
}

static void gzip_reset(compressor_stream*s){
	gzip_context*c=s->format_ctx;
	memset(c,0,sizeof(*c));
}

static int gzip_next_field(gzip_context*c){
	if(c->flags&GZ_FEXTRA){
		c->flags&=~GZ_FEXTRA;
		c->state=GZ_XLEN0;
	}else if(c->flags&GZ_FNAME){
		c->flags&=~GZ_FNAME;
		c->state=GZ_NAME;
	}else if(c->flags&GZ_FCOMMENT){
		c->flags&=~GZ_FCOMMENT;
		c->state=GZ_COMMENT;
	}else if(c->flags&GZ_FHCRC){
		c->flags&=~GZ_FHCRC;
		c->state=GZ_HCRC0;
	}else c->state=GZ_DONE;
	return 0;
}

static int gzip_header_byte(gzip_context*c,uint8_t byte){
	bool checksum=true;
	int r=0;
	switch(c->state){
		case GZ_MAGIC0:
			if(byte!=0x1f)return EBADMSG;
			c->state=GZ_MAGIC1;
			break;
		case GZ_MAGIC1:
			if(byte!=0x8b)return EBADMSG;
			c->state=GZ_METHOD;
			break;
		case GZ_METHOD:
			if(byte!=8)return ENOTSUP;
			c->state=GZ_FLAGS;
			break;
		case GZ_FLAGS:
			if(byte&0xe0)return EBADMSG;
			c->flags=byte;
			c->state=GZ_TIME0;
			break;
		case GZ_TIME0:c->state=GZ_TIME1;break;
		case GZ_TIME1:c->state=GZ_TIME2;break;
		case GZ_TIME2:c->state=GZ_TIME3;break;
		case GZ_TIME3:c->state=GZ_XFL;break;
		case GZ_XFL:c->state=GZ_OS;break;
		case GZ_OS:r=gzip_next_field(c);break;
		case GZ_XLEN0:
			c->xlen=byte;
			c->state=GZ_XLEN1;
			break;
		case GZ_XLEN1:
			c->xlen|=(uint16_t)byte<<8;
			c->skip=c->xlen;
			c->state=GZ_EXTRA;
			if(!c->skip)r=gzip_next_field(c);
			break;
		case GZ_EXTRA:
			if(!--c->skip)r=gzip_next_field(c);
			break;
		case GZ_NAME:
			if(!byte)r=gzip_next_field(c);
			break;
		case GZ_COMMENT:
			if(!byte)r=gzip_next_field(c);
			break;
		case GZ_HCRC0:
			c->hcrc=byte;
			c->state=GZ_HCRC1;
			checksum=false;
			break;
		case GZ_HCRC1:
			c->hcrc|=(uint16_t)byte<<8;
			if(c->hcrc!=(uint16_t)c->header_crc)return EBADMSG;
			c->state=GZ_DONE;
			checksum=false;
			break;
		case GZ_DONE:break;
	}
	if(checksum)c->header_crc=crc32_update(c->header_crc,&byte,1);
	return r;
}

static int gzip_encode_header(compressor_stream*s){
	unsigned level=s->opts.level<0?6:(unsigned)s->opts.level;
	int r;
	s->stage[0]=0x1f;
	s->stage[1]=0x8b;
	s->stage[2]=8;
	s->stage[3]=0;
	memset(s->stage+4,0,6);
	s->stage[8]=level==9?2:level==1?4:0;
	s->stage[9]=0xff;
	s->stage_len=10;
	s->stage_used=0;
	if((r=compressor_codec_open(s,15)))return r;
	return 0;
}

static int gzip_decode_header(compressor_stream*s,compressor_io*io,
	compressor_step*step
){
	gzip_context*c=s->format_ctx;
	uint8_t byte;
	int r;
	while(c->state!=GZ_DONE){
		if(!compressor_take_input(s,io,&byte)){
			*step=COMPRESSOR_STEP_INPUT;
			return 0;
		}
		if((r=gzip_header_byte(c,byte)))return r;
	}
	if((r=compressor_member_begin(s)))return r;
	if((r=compressor_codec_open(s,15)))return r;
	s->state=COMPRESSOR_STREAM_DATA;
	*step=COMPRESSOR_STEP_MORE;
	return 0;
}

static int gzip_encode_trailer(compressor_stream*s){
	compressor_put_le32(s->stage,s->check);
	compressor_put_le32(s->stage+4,(uint32_t)s->member_out);
	s->stage_len=8;
	s->stage_used=0;
	return 0;
}

static int gzip_decode_trailer(compressor_stream*s,compressor_io*io,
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
	if(compressor_get_le32(s->trailer)!=s->check||
		compressor_get_le32(s->trailer+4)!=(uint32_t)s->member_out)
		return EBADMSG;
	s->trailer_used=0;
	s->trailer_len=0;
	s->state=COMPRESSOR_STREAM_BOUNDARY;
	*step=COMPRESSOR_STEP_MORE;
	return 0;
}

static int gzip_boundary(compressor_stream*s,compressor_io*io,
	compressor_step*step
){
	size_t avail=io->input_size-io->input_used;
	const uint8_t*bytes=(const uint8_t*)io->input+io->input_used;
	bool maybe=avail>0&&bytes[0]==0x1f;
	if(avail>=2)maybe=maybe&&bytes[1]==0x8b;
	if(avail>=3)maybe=maybe&&bytes[2]==8;
	if(avail>=3&&maybe){
		if(s->opts.flags&COMPRESSOR_F_NO_CONCAT){
			*step=COMPRESSOR_STEP_MEMBER;
			return 0;
		}
		compressor_member_reset(s);
		*step=COMPRESSOR_STEP_MORE;
		return 0;
	}
	if(avail&&(!maybe||avail>=3)){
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

static int gzip_finish_boundary(compressor_stream*s,compressor_io*io){
	if(io&&io->input_used<io->input_size&&
		!(s->opts.flags&COMPRESSOR_F_ALLOW_TRAILING))return EBADMSG;
	return 0;
}

static int gzip_validate(const compressor*desc,const compressor_options*opts){
	(void)desc;
	if(opts->checksum!=COMPRESSOR_CHECKSUM_DEFAULT&&
		opts->checksum!=COMPRESSOR_CHECKSUM_CRC32)return ENOTSUP;
	return 0;
}

static const compressor_format_ops gzip_ops={
	.probe=gzip_probe,
	.open=gzip_open,
	.close=gzip_close,
	.reset=gzip_reset,
	.encode_header=gzip_encode_header,
	.decode_header=gzip_decode_header,
	.encode_trailer=gzip_encode_trailer,
	.decode_trailer=gzip_decode_trailer,
	.boundary=gzip_boundary,
	.finish_boundary=gzip_finish_boundary,
	.validate_options=gzip_validate,
};

static compressor gzip_desc={
	.name="gzip",
	.names=gzip_names,
	.exts=gzip_exts,
	.mimes=gzip_mimes,
	.codec=&compressor_zlib_codec,
	.ops=&gzip_ops,
#ifdef KERNEL
	.capabilities=COMPRESSOR_CAP_DECOMPRESS|COMPRESSOR_CAP_MULTI,
#else
	.capabilities=COMPRESSOR_CAP_COMPRESS|COMPRESSOR_CAP_DECOMPRESS|
		COMPRESSOR_CAP_MULTI,
#endif
	.check=COMPRESSOR_CHECK_CRC32,
	.trailer_size=8,
	.min_window=32768,
	.checks_input=true,
	.level_min=0,
	.level_max=9,
};

REGISTER_COMPRESSOR(gzip_desc);
