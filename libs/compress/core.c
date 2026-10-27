/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<compress.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<stdbool.h>
#include<crc.h>
#include"internal.h"
#ifdef KERNEL
#include<kernel/core/initdata.h>
#endif

#define COMPRESSOR_MEMBERS_DEFAULT 1024U
#ifdef KERNEL
#define COMPRESSOR_WINDOW_DEFAULT (16U<<20)
#define COMPRESSOR_MEMORY_DEFAULT (1U<<20)
#else
#define COMPRESSOR_WINDOW_DEFAULT (64U<<20)
#define COMPRESSOR_MEMORY_DEFAULT (128U<<20)
#endif

#define OPTIONS_MIN_SIZE offsetof(compressor_options,reserved)
#define RAW_WINDOW 32768U
#define PROBE_WINDOW 64U

typedef enum stream_state{
	ST_HEADER,
	ST_DATA,
	ST_FLUSH,
	ST_TRAILER,
	ST_BOUNDARY,
	ST_DONE,
	ST_ERROR,
}stream_state;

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

#define GZ_FTEXT 0x01
#define GZ_FHCRC 0x02
#define GZ_FEXTRA 0x04
#define GZ_FNAME 0x08
#define GZ_FCOMMENT 0x10

static const char*const gzip_names[]={"gzip","gz",NULL};
static const char*const gzip_exts[]={"gz","tgz",NULL};
static const char*const gzip_mimes[]={"application/gzip","application/x-gzip",NULL};
static const char*const zlib_names[]={"zlib",NULL};
static const char*const zlib_exts[]={"zlib",NULL};
static const char*const zlib_mimes[]={"application/zlib","application/x-zlib",NULL};
static const char*const deflate_names[]={"deflate","raw-deflate",NULL};
static const char*const deflate_exts[]={"deflate",NULL};
static const char*const deflate_mimes[]={"application/x-deflate",NULL};
static const char*const xz_names[]={"xz",NULL};
static const char*const xz_exts[]={"xz",NULL};
static const char*const xz_mimes[]={"application/x-xz",NULL};
static const char*const lzma_names[]={"lzma",NULL};
static const char*const lzma_exts[]={"lzma",NULL};
static const char*const lzma_mimes[]={"application/x-lzma",NULL};
static const char*const bzip2_names[]={"bzip2","bz2",NULL};
static const char*const bzip2_exts[]={"bz2","tbz","tbz2",NULL};
static const char*const bzip2_mimes[]={"application/x-bzip2","application/bzip2",NULL};

#ifdef KERNEL
#define FAMILY_CAPS COMPRESSOR_CAP_DECOMPRESS
#define ZLIB_CAPS COMPRESSOR_CAP_DECOMPRESS
#define XZ_CAPS COMPRESSOR_CAP_DECOMPRESS
#define LZMA_CAPS COMPRESSOR_CAP_DECOMPRESS
#define BZIP2_CAPS COMPRESSOR_CAP_DECOMPRESS
#else
#define FAMILY_CAPS (COMPRESSOR_CAP_COMPRESS|COMPRESSOR_CAP_DECOMPRESS)
#define ZLIB_CAPS (COMPRESSOR_CAP_COMPRESS|COMPRESSOR_CAP_DECOMPRESS|COMPRESSOR_CAP_DICTIONARY)
#define XZ_CAPS COMPRESSOR_CAP_DECOMPRESS
#define LZMA_CAPS COMPRESSOR_CAP_DECOMPRESS
#define BZIP2_CAPS (COMPRESSOR_CAP_COMPRESS|COMPRESSOR_CAP_DECOMPRESS)
#endif

static compressor descriptors[]={
	{
		.name="gzip",.names=gzip_names,.exts=gzip_exts,.mimes=gzip_mimes,
		.codec="zlib",.format=COMPRESSOR_FORMAT_GZIP,
		.capabilities=FAMILY_CAPS|COMPRESSOR_CAP_MULTI,
		.level_min=0,.level_max=9,
	},{
		.name="zlib",.names=zlib_names,.exts=zlib_exts,.mimes=zlib_mimes,
		.codec="zlib",.format=COMPRESSOR_FORMAT_ZLIB,
		.capabilities=ZLIB_CAPS,
		.level_min=0,.level_max=9,
	},{
		.name="deflate",.names=deflate_names,.exts=deflate_exts,.mimes=deflate_mimes,
		.codec="zlib",.format=COMPRESSOR_FORMAT_DEFLATE,
		.capabilities=FAMILY_CAPS,
		.level_min=0,.level_max=9,
	},{
		.name="xz",.names=xz_names,.exts=xz_exts,.mimes=xz_mimes,
		.codec="xz",.format=COMPRESSOR_FORMAT_XZ,
		.capabilities=XZ_CAPS|COMPRESSOR_CAP_MULTI,
		.level_min=0,.level_max=9,
	},{
		.name="lzma",.names=lzma_names,.exts=lzma_exts,.mimes=lzma_mimes,
		.codec="lzma",.format=COMPRESSOR_FORMAT_LZMA,
		.capabilities=LZMA_CAPS,
		.level_min=0,.level_max=9,
	},{
		.name="bzip2",.names=bzip2_names,.exts=bzip2_exts,.mimes=bzip2_mimes,
		.codec="bzip2",.format=COMPRESSOR_FORMAT_BZIP2,
		.capabilities=BZIP2_CAPS|COMPRESSOR_CAP_MULTI,
		.level_min=1,.level_max=9,
	},
};

static const compressor_codec*codecs[COMPRESSOR_CODECS_MAX];
static size_t codec_count;
static int start_state;

#define START_IDLE 0
#define START_BUSY 1
#define START_DONE 2

static void compressor_constructor(void);
#ifdef KERNEL
KERNEL_CONSTRUCTOR(compressor_constructor);
#else
cdecl_attr_constructor static void compressor_constructor(void);
#endif

struct compressor_stream{
	compressor*desc;
	const compressor_codec*codec;
	compressor_options opts;
	compressor_operation op;
	void*codec_ctx;
	stream_state state;
	int error;
	uint64_t total_in,total_out,member_out;
	uint32_t member_count;
	uint32_t check;
	bool use_dictionary;
	bool codec_end;
	uint8_t stage[16];
	size_t stage_len,stage_used;
	uint8_t trailer[8];
	size_t trailer_len,trailer_used;
	uint8_t hdr[10];
	size_t hdr_len,hdr_need;
	uint32_t header_crc;
	uint8_t gzip_flags;
	gzip_state gzip_state;
	uint16_t gzip_skip,gzip_xlen,gzip_hcrc;
	uint8_t probe[PROBE_WINDOW];
	size_t boundary_pad;
};

int compressor_codec_register(const compressor_codec*codec){
	size_t i;
	if(!codec||codec->abi!=COMPRESSOR_CODEC_ABI||!codec->name||!*codec->name||
		!codec->ops||!codec->ops->open||!codec->ops->process||
		!codec->ops->finish||!codec->ops->close||!codec->memory)return EINVAL;
	for(i=0;i<codec_count;i++)if(!strcmp(codecs[i]->name,codec->name))return EEXIST;
	if(codec_count>=ARRAY_SIZE(codecs))return ENOMEM;
	codecs[codec_count++]=codec;
	return 0;
}

const compressor_codec*compressor_codec_select(
	const char*name,compressor_operation op,unsigned capabilities
){
	const compressor_codec*best=NULL;
	unsigned need=op==COMPRESSOR_OP_COMPRESS?COMPRESSOR_CAP_COMPRESS:COMPRESSOR_CAP_DECOMPRESS;
	for(size_t i=0;i<codec_count;i++){
		const compressor_codec*codec=codecs[i];
		if(!name||strcmp(name,codec->name))continue;
		if((codec->capabilities&(need|capabilities))!=(need|capabilities))continue;
		if(!best||codec->priority>best->priority)best=codec;
	}
	return best;
}

static int compressor_start(void){
	int expected=START_IDLE,r,state;
	state=__atomic_load_n(&start_state,__ATOMIC_ACQUIRE);
	if(state==START_DONE)return 0;
	if(state<0)return -state;
	if(!__atomic_compare_exchange_n(&start_state,&expected,START_BUSY,false,
		__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)){
		while((state=__atomic_load_n(&start_state,__ATOMIC_ACQUIRE))==START_BUSY);
		return state==START_DONE?0:-state;
	}
	r=compressor_zlib_register();
	if(!r)r=compressor_xz_register();
	if(!r)r=compressor_lzma_register();
	if(!r)r=compressor_bzip2_register();
	__atomic_store_n(&start_state,r?-r:START_DONE,__ATOMIC_RELEASE);
	return r;
}

void compressor_test_reset(void){
	codec_count=0;
	__atomic_store_n(&start_state,START_IDLE,__ATOMIC_RELEASE);
}

static void compressor_constructor(void){
	(void)compressor_start();
}

static char lower_ascii(char c){
	return c>='A'&&c<='Z'?c+('a'-'A'):c;
}

static bool ieq_n(const char*a,size_t na,const char*b){
	if(!a||!b||strlen(b)!=na)return false;
	for(size_t i=0;i<na;i++)if(lower_ascii(a[i])!=lower_ascii(b[i]))return false;
	return true;
}

static bool ieq(const char*a,const char*b){
	return a&&b&&!strcasecmp(a,b);
}

const char*compressor_name(const compressor*c){
	if(!c){errno=EINVAL;return NULL;}
	return c->name;
}

const char*compressor_primary_ext(const compressor*c){
	if(!c||!c->exts||!c->exts[0]){errno=EINVAL;return NULL;}
	return c->exts[0];
}

const char*compressor_primary_mime(const compressor*c){
	if(!c||!c->mimes||!c->mimes[0]){errno=EINVAL;return NULL;}
	return c->mimes[0];
}

const char*const*compressor_names(const compressor*c){
	if(!c){errno=EINVAL;return NULL;}
	return c->names;
}

const char*const*compressor_exts(const compressor*c){
	if(!c){errno=EINVAL;return NULL;}
	return c->exts;
}

const char*const*compressor_mimes(const compressor*c){
	if(!c){errno=EINVAL;return NULL;}
	return c->mimes;
}

unsigned compressor_capabilities(const compressor*c){
	if(!c){errno=EINVAL;return 0;}
	return c->capabilities;
}

int compressor_level_min(const compressor*c){
	if(!c){errno=EINVAL;return -1;}
	return c->level_min;
}

int compressor_level_max(const compressor*c){
	if(!c){errno=EINVAL;return -1;}
	return c->level_max;
}

static compressor*lookup_failed(void){
	errno=ENOENT;
	return NULL;
}

compressor*compressor_get_by_name(const char*name){
	int r;
	if(!name||!*name)return lookup_failed();
	if((r=compressor_start())){errno=r;return NULL;}
	for(size_t i=0;i<ARRAY_SIZE(descriptors);i++)
		for(const char*const*n=descriptors[i].names;n&&*n;n++)
			if(ieq(name,*n))return &descriptors[i];
	return lookup_failed();
}

compressor*compressor_get_by_ext(const char*ext){
	int r;
	if(!ext)return lookup_failed();
	while(*ext=='.')ext++;
	if(!*ext)return lookup_failed();
	if((r=compressor_start())){errno=r;return NULL;}
	for(size_t i=0;i<ARRAY_SIZE(descriptors);i++)
		for(const char*const*e=descriptors[i].exts;e&&*e;e++)
			if(ieq(ext,*e))return &descriptors[i];
	return lookup_failed();
}

compressor*compressor_get_by_filename(const char*path){
	compressor*best=NULL;
	size_t best_len=0,path_len;
	int r;
	if(!path)return lookup_failed();
	path_len=strlen(path);
	if((r=compressor_start())){errno=r;return NULL;}
	for(size_t i=0;i<ARRAY_SIZE(descriptors);i++)
		for(const char*const*e=descriptors[i].exts;e&&*e;e++){
			size_t len=strlen(*e);
			if(len<=best_len||len>=path_len)continue;
			const char*suffix=path+path_len-len;
			if(suffix[-1]!='.'||!ieq_n(suffix,len,*e))continue;
			best=&descriptors[i];
			best_len=len;
		}
	return best?:lookup_failed();
}

compressor*compressor_get_by_mime(const char*mime){
	const char*end;
	size_t len;
	int r;
	if(!mime||!*mime)return lookup_failed();
	end=strchr(mime,';');
	len=end?(size_t)(end-mime):strlen(mime);
	while(len&&(mime[len-1]==' '||mime[len-1]=='\t'))len--;
	if(!len)return lookup_failed();
	if((r=compressor_start())){errno=r;return NULL;}
	for(size_t i=0;i<ARRAY_SIZE(descriptors);i++)
		for(const char*const*m=descriptors[i].mimes;m&&*m;m++)
			if(ieq_n(mime,len,*m))return &descriptors[i];
	return lookup_failed();
}

compressor*compressor_get_by_format(const void*data,size_t len){
	const uint8_t*bytes=data;
	int r;
	if(!data)return lookup_failed();
	if((r=compressor_start())){errno=r;return NULL;}
	if(len>=3&&bytes[0]==0x1f&&bytes[1]==0x8b&&bytes[2]==0x08)return &descriptors[0];
	if(len>=2&&(bytes[0]&0x0f)==8&&(bytes[0]>>4)<=7&&
		(((unsigned)bytes[0]<<8|bytes[1])%31)==0)return &descriptors[1];
	if(len>=6&&bytes[0]==0xfd&&bytes[1]=='7'&&bytes[2]=='z'&&
		bytes[3]=='X'&&bytes[4]=='Z'&&bytes[5]==0)return &descriptors[3];
	if(len>=4&&bytes[0]=='B'&&bytes[1]=='Z'&&bytes[2]=='h'&&
		bytes[3]>='1'&&bytes[3]<='9')return &descriptors[5];
	return lookup_failed();
}

bool compressor_is_compressed(const void*data,size_t len){
	compressor*c=compressor_get_by_format(data,len);
	return c!=NULL;
}

static int options_defaults(const compressor*c,compressor_options*opts){
	if(!c||!opts){errno=EINVAL;return EINVAL;}
	memset(opts,0,sizeof(*opts));
	opts->size=sizeof(*opts);
	opts->level=COMPRESSOR_LEVEL_DEFAULT;
	opts->window_limit=COMPRESSOR_WINDOW_DEFAULT;
	opts->memory_limit=COMPRESSOR_MEMORY_DEFAULT;
	opts->member_limit=COMPRESSOR_MEMBERS_DEFAULT;
	opts->checksum=COMPRESSOR_CHECKSUM_DEFAULT;
	return 0;
}

int compressor_options_init(const compressor*c,compressor_options*opts){
	return options_defaults(c,opts);
}

static int normalize_options(compressor*c,const compressor_options*in,
	compressor_operation op,bool one_shot,compressor_options*out
){
	int r;
	if((r=options_defaults(c,out)))return r;
	if(in){
		if(in->size<OPTIONS_MIN_SIZE)return EINVAL;
		memset(out,0,sizeof(*out));
		memcpy(out,in,in->size<sizeof(*out)?in->size:sizeof(*out));
		if(!out->window_limit)out->window_limit=COMPRESSOR_WINDOW_DEFAULT;
		if(!out->memory_limit)out->memory_limit=COMPRESSOR_MEMORY_DEFAULT;
		if(!out->member_limit)out->member_limit=COMPRESSOR_MEMBERS_DEFAULT;
		if(out->flags&~(COMPRESSOR_F_ALLOW_TRAILING|COMPRESSOR_F_NO_CONCAT|
			COMPRESSOR_F_ACCELERATE))return EINVAL;
		if((out->flags&(COMPRESSOR_F_ALLOW_TRAILING|COMPRESSOR_F_NO_CONCAT))==
			(COMPRESSOR_F_ALLOW_TRAILING|COMPRESSOR_F_NO_CONCAT))return EINVAL;
		if((out->dictionary&&!out->dictionary_size)||
			(!out->dictionary&&out->dictionary_size))return EINVAL;
	}else if(op==COMPRESSOR_OP_DECOMPRESS&&!one_shot)return EINVAL;
	if(!out->output_limit&&one_shot)out->output_limit=SIZE_MAX;
	if(!out->output_limit&&op==COMPRESSOR_OP_COMPRESS)out->output_limit=SIZE_MAX;
	if(out->block_size)return ENOTSUP;
	if(out->level!=COMPRESSOR_LEVEL_DEFAULT&&
		(out->level<c->level_min||out->level>c->level_max))return EINVAL;
	if(out->dictionary&&(c->capabilities&COMPRESSOR_CAP_DICTIONARY)==0)return ENOTSUP;
	if(out->dictionary_size>RAW_WINDOW)return EFBIG;
	switch(c->format){
		case COMPRESSOR_FORMAT_GZIP:
			if(out->checksum!=COMPRESSOR_CHECKSUM_DEFAULT&&
				out->checksum!=COMPRESSOR_CHECKSUM_CRC32)return ENOTSUP;
			break;
		case COMPRESSOR_FORMAT_ZLIB:
			if(out->checksum!=COMPRESSOR_CHECKSUM_DEFAULT)return ENOTSUP;
			break;
		case COMPRESSOR_FORMAT_DEFLATE:
			if(out->checksum!=COMPRESSOR_CHECKSUM_DEFAULT&&
				out->checksum!=COMPRESSOR_CHECKSUM_NONE)return ENOTSUP;
			break;
		case COMPRESSOR_FORMAT_XZ:
			if(out->checksum>COMPRESSOR_CHECKSUM_SHA256)return ENOTSUP;
			break;
		case COMPRESSOR_FORMAT_LZMA:
			if(out->checksum!=COMPRESSOR_CHECKSUM_DEFAULT&&
				out->checksum!=COMPRESSOR_CHECKSUM_NONE)return ENOTSUP;
			break;
		case COMPRESSOR_FORMAT_BZIP2:
			if(out->checksum!=COMPRESSOR_CHECKSUM_DEFAULT)return ENOTSUP;
			break;
	}
	return 0;
}

static int stream_fail(compressor_stream*s,int error){
	if(!s->error)s->error=error;
	s->state=ST_ERROR;
	errno=s->error;
	return s->error;
}

static int io_validate(const compressor_io*io){
	if(!io||io->input_used>io->input_size||io->output_used>io->output_size)
		return EINVAL;
	if(io->input_size&&!io->input)return EINVAL;
	if(io->output_size&&!io->output)return EINVAL;
	return 0;
}

static bool take_input(compressor_stream*s,compressor_io*io,uint8_t*byte){
	if(io->input_used>=io->input_size)return false;
	*byte=((const uint8_t*)io->input)[io->input_used++];
	s->total_in++;
	return true;
}

static bool put_output(compressor_stream*s,compressor_io*io,uint8_t byte){
	if(io->output_used>=io->output_size)return false;
	((uint8_t*)io->output)[io->output_used++]=byte;
	s->total_out++;
	return true;
}

static uint32_t get_le32(const uint8_t*b){
	return (uint32_t)b[0]|(uint32_t)b[1]<<8|(uint32_t)b[2]<<16|(uint32_t)b[3]<<24;
}

static uint32_t get_be32(const uint8_t*b){
	return (uint32_t)b[0]<<24|(uint32_t)b[1]<<16|(uint32_t)b[2]<<8|b[3];
}

static void put_le32(uint8_t*b,uint32_t v){
	b[0]=v;b[1]=v>>8;b[2]=v>>16;b[3]=v>>24;
}

static void put_be32(uint8_t*b,uint32_t v){
	b[0]=v>>24;b[1]=v>>16;b[2]=v>>8;b[3]=v;
}

static uint32_t adler32_update(uint32_t adler,const uint8_t*data,size_t len){
	uint32_t s1=adler&0xffff,s2=(adler>>16)&0xffff;
	if(!data)return 1;
	while(len){
		size_t block=len<5552?len:5552;
		len-=block;
		while(block--){
			s1+=*data++;
			s2+=s1;
		}
		s1%=65521;
		s2%=65521;
	}
	return s2<<16|s1;
}

static bool format_has_trailer(compressor_format format){
	return format==COMPRESSOR_FORMAT_GZIP||format==COMPRESSOR_FORMAT_ZLIB;
}

static uint32_t format_check_init(compressor_format format){
	return format==COMPRESSOR_FORMAT_GZIP?0:1;
}

static bool format_checks_input(compressor_format format){
	return format==COMPRESSOR_FORMAT_GZIP||format==COMPRESSOR_FORMAT_ZLIB;
}

static int gzip_next_field(compressor_stream*s){
	if(s->gzip_flags&GZ_FEXTRA){
		s->gzip_flags&=~GZ_FEXTRA;
		s->gzip_state=GZ_XLEN0;
	}else if(s->gzip_flags&GZ_FNAME){
		s->gzip_flags&=~GZ_FNAME;
		s->gzip_state=GZ_NAME;
	}else if(s->gzip_flags&GZ_FCOMMENT){
		s->gzip_flags&=~GZ_FCOMMENT;
		s->gzip_state=GZ_COMMENT;
	}else if(s->gzip_flags&GZ_FHCRC){
		s->gzip_flags&=~GZ_FHCRC;
		s->gzip_state=GZ_HCRC0;
	}else s->gzip_state=GZ_DONE;
	return 0;
}

static int gzip_header_byte(compressor_stream*s,uint8_t byte){
	bool checksum=true;
	int r=0;
	switch(s->gzip_state){
		case GZ_MAGIC0:
			if(byte!=0x1f)return EBADMSG;
			s->gzip_state=GZ_MAGIC1;
			break;
		case GZ_MAGIC1:
			if(byte!=0x8b)return EBADMSG;
			s->gzip_state=GZ_METHOD;
			break;
		case GZ_METHOD:
			if(byte!=8)return ENOTSUP;
			s->gzip_state=GZ_FLAGS;
			break;
		case GZ_FLAGS:
			if(byte&0xe0)return EBADMSG;
			s->gzip_flags=byte;
			s->gzip_state=GZ_TIME0;
			break;
		case GZ_TIME0:s->gzip_state=GZ_TIME1;break;
		case GZ_TIME1:s->gzip_state=GZ_TIME2;break;
		case GZ_TIME2:s->gzip_state=GZ_TIME3;break;
		case GZ_TIME3:s->gzip_state=GZ_XFL;break;
		case GZ_XFL:s->gzip_state=GZ_OS;break;
		case GZ_OS:
			if(s->hdr_len<sizeof(s->hdr))s->hdr[s->hdr_len]=byte;
			s->hdr_len++;
			r=gzip_next_field(s);
			break;
		case GZ_XLEN0:
			s->gzip_xlen=byte;
			s->gzip_state=GZ_XLEN1;
			break;
		case GZ_XLEN1:
			s->gzip_xlen|=(uint16_t)byte<<8;
			s->gzip_skip=s->gzip_xlen;
			s->gzip_state=GZ_EXTRA;
			if(!s->gzip_skip)r=gzip_next_field(s);
			break;
		case GZ_EXTRA:
			if(!--s->gzip_skip)r=gzip_next_field(s);
			break;
		case GZ_NAME:
			if(!byte)r=gzip_next_field(s);
			break;
		case GZ_COMMENT:
			if(!byte)r=gzip_next_field(s);
			break;
		case GZ_HCRC0:
			s->gzip_hcrc=byte;
			s->gzip_state=GZ_HCRC1;
			checksum=false;
			break;
		case GZ_HCRC1:
			s->gzip_hcrc|=(uint16_t)byte<<8;
			if(s->gzip_hcrc!=(uint16_t)s->header_crc)return EBADMSG;
			s->gzip_state=GZ_DONE;
			checksum=false;
			break;
		case GZ_DONE:break;
	}
	if(checksum)s->header_crc=crc32_update(s->header_crc,&byte,1);
	return r;
}

static int codec_open(compressor_stream*s,unsigned window){
	int r;
	size_t memory,budget;
	if(window>s->opts.window_limit)return EFBIG;
	memory=s->codec->memory(s->op);
	if(s->opts.memory_limit<sizeof(*s))return EFBIG;
	budget=s->opts.memory_limit-sizeof(*s);
	if(memory>budget)return EFBIG;
	budget-=memory;
	r=s->codec->ops->open(&s->codec_ctx,s->op,(int)window,
		s->opts.level,s->opts.window_limit,budget,
		s->use_dictionary?s->opts.dictionary:NULL,
		s->use_dictionary?s->opts.dictionary_size:0);
	if(r)s->codec_ctx=NULL;
	return r;
}

static void reset_member(compressor_stream*s){
	if(s->codec_ctx&&s->codec->ops->close)s->codec->ops->close(s->codec_ctx);
	s->codec_ctx=NULL;
	s->member_out=0;
	s->check=format_check_init(s->desc->format);
	s->use_dictionary=false;
	s->codec_end=false;
	s->hdr_len=0;
	s->hdr_need=0;
	s->header_crc=0;
	s->gzip_flags=0;
	s->gzip_state=GZ_MAGIC0;
	s->boundary_pad=0;
	s->stage_len=s->stage_used=0;
	s->trailer_len=s->trailer_used=0;
	s->state=ST_HEADER;
}

static int decode_header(compressor_stream*s,compressor_io*io,compressor_step*step){
	unsigned window_bits=15;
	uint8_t byte;
	int r;
	if(s->desc->format==COMPRESSOR_FORMAT_GZIP){
		while(s->gzip_state!=GZ_DONE){
			if(!take_input(s,io,&byte)){*step=COMPRESSOR_STEP_INPUT;return 0;}
			if((r=gzip_header_byte(s,byte)))return r;
		}
		if(s->member_count>=s->opts.member_limit)return EFBIG;
		s->member_count++;
		if((r=codec_open(s,15)))return r;
		s->state=ST_DATA;
		*step=COMPRESSOR_STEP_MORE;
		return 0;
	}
	if(s->desc->format==COMPRESSOR_FORMAT_ZLIB){
		s->hdr_need=2;
		while(s->hdr_len<s->hdr_need){
			if(!take_input(s,io,&byte)){*step=COMPRESSOR_STEP_INPUT;return 0;}
			s->hdr[s->hdr_len++]=byte;
			if(s->hdr_len==2){
				unsigned cmf=s->hdr[0],flg=s->hdr[1],window;
				if((cmf&0x0f)!=8||(cmf>>4)>7)return EBADMSG;
				if(((cmf<<8)|flg)%31)return EBADMSG;
				window_bits=(cmf>>4)+8;
				window=1U<<window_bits;
				if(window>s->opts.window_limit)return EFBIG;
				if(flg&0x20){
					if(!(s->desc->capabilities&COMPRESSOR_CAP_DICTIONARY)||
						!s->opts.dictionary||!s->opts.dictionary_size)return ENOTSUP;
					s->use_dictionary=true;
					s->hdr_need=6;
				}else if(s->opts.dictionary)return EINVAL;
			}
		}
		if(s->use_dictionary){
			uint32_t dictid=get_be32(s->hdr+2);
			if(dictid!=adler32_update(1,s->opts.dictionary,s->opts.dictionary_size))
				return EBADMSG;
		}
		if(s->member_count>=s->opts.member_limit)return EFBIG;
		s->member_count++;
		if((r=codec_open(s,window_bits)))return r;
		s->state=ST_DATA;
		*step=COMPRESSOR_STEP_MORE;
		return 0;
	}
	if(s->member_count>=s->opts.member_limit)return EFBIG;
	s->member_count++;
	if((r=codec_open(s,0)))return r;
	s->state=ST_DATA;
	*step=COMPRESSOR_STEP_MORE;
	return 0;
}

static int run_codec(compressor_stream*s,compressor_io*io,compressor_step*step,bool finish){
	size_t in_before=io->input_used,out_before=io->output_used,out_size=io->output_size;
	size_t produced=0,consumed,probe_produced=0;
	void*out_ptr=io->output;
	bool probe=false;
	bool end=false;
	int r;
	if(s->total_out>s->opts.output_limit)return EFBIG;
	if(s->total_out==s->opts.output_limit){
		if(s->op==COMPRESSOR_OP_DECOMPRESS){
			probe=true;
			io->output=s->probe;
			io->output_size=sizeof(s->probe);
			io->output_used=0;
		}else io->output_size=io->output_used;
	}else if(s->op==COMPRESSOR_OP_DECOMPRESS){
		size_t allowed=(size_t)(s->opts.output_limit-s->total_out);
		if(allowed<out_size-io->output_used)
			io->output_size=io->output_used+allowed;
	}
	r=finish?s->codec->ops->finish(s->codec_ctx,io,step,&end):
		s->codec->ops->process(s->codec_ctx,io,step,&end);
	if(probe)probe_produced=io->output_used;
	else produced=io->output_used-out_before;
	io->output=out_ptr;
	io->output_size=out_size;
	io->output_used=probe?out_before:out_before+produced;
	if(r)return r;
	if(probe_produced>sizeof(s->probe))return EIO;
	consumed=io->input_used-in_before;
	s->total_in+=consumed;
	if(produced){
		const uint8_t*data=(const uint8_t*)io->output+out_before;
		s->total_out+=produced;
		if(s->op==COMPRESSOR_OP_DECOMPRESS){
			s->member_out+=produced;
		}
		if(s->op==COMPRESSOR_OP_DECOMPRESS&&format_has_trailer(s->desc->format))
			s->check=s->desc->format==COMPRESSOR_FORMAT_GZIP?
				crc32_update(s->check,data,produced):
				adler32_update(s->check,data,produced);
	}
	if(consumed&&s->op==COMPRESSOR_OP_COMPRESS&&format_checks_input(s->desc->format)){
		s->member_out+=consumed;
		s->check=s->desc->format==COMPRESSOR_FORMAT_GZIP?
			crc32_update(s->check,(const uint8_t*)io->input+in_before,consumed):
			adler32_update(s->check,(const uint8_t*)io->input+in_before,consumed);
	}
	if(s->total_out>s->opts.output_limit)return EFBIG;
	if(probe_produced)return EFBIG;
	if(end){
		s->codec_end=true;
		return 0;
	}
	if(*step==COMPRESSOR_STEP_MORE&&!produced&&!consumed)return EIO;
	return 0;
}

static int decode_trailer(compressor_stream*s,compressor_io*io,compressor_step*step){
	uint8_t byte;
	s->trailer_len=s->desc->format==COMPRESSOR_FORMAT_GZIP?8:4;
	while(s->trailer_used<s->trailer_len){
		if(!take_input(s,io,&byte)){*step=COMPRESSOR_STEP_INPUT;return 0;}
		s->trailer[s->trailer_used++]=byte;
	}
	if(s->desc->format==COMPRESSOR_FORMAT_GZIP){
		if(get_le32(s->trailer)!=s->check||get_le32(s->trailer+4)!=(uint32_t)s->member_out)
			return EBADMSG;
	}else if(get_be32(s->trailer)!=s->check)return EBADMSG;
	s->trailer_used=0;
	s->trailer_len=0;
	s->state=ST_BOUNDARY;
	*step=COMPRESSOR_STEP_MORE;
	return 0;
}

static int no_concat_boundary(compressor_stream*s,compressor_io*io,compressor_step*step){
	static const uint8_t gzip_magic[3]={0x1f,0x8b,8};
	static const uint8_t xz_magic[6]={0xfd,'7','z','X','Z',0};
	static const uint8_t bzip2_magic[4]={'B','Z','h',0};
	size_t avail=io->input_size-io->input_used;
	const uint8_t*bytes=(const uint8_t*)io->input+io->input_used;
	if(!avail){*step=COMPRESSOR_STEP_INPUT;return 0;}
	if(s->desc->format==COMPRESSOR_FORMAT_GZIP){
		for(size_t i=0;i<avail&&i<sizeof(gzip_magic);i++)
			if(bytes[i]!=gzip_magic[i])return EBADMSG;
		if(avail<sizeof(gzip_magic)){*step=COMPRESSOR_STEP_INPUT;return 0;}
	}else if(s->desc->format==COMPRESSOR_FORMAT_XZ){
		uint8_t byte;
		while(io->input_used<io->input_size&&
			((const uint8_t*)io->input)[io->input_used]==0){
			take_input(s,io,&byte);
			s->boundary_pad++;
		}
		avail=io->input_size-io->input_used;
		bytes=(const uint8_t*)io->input+io->input_used;
		if(!avail){*step=COMPRESSOR_STEP_INPUT;return 0;}
		if(s->boundary_pad&3)return EBADMSG;
		for(size_t i=0;i<avail&&i<sizeof(xz_magic);i++)
			if(bytes[i]!=xz_magic[i])return EBADMSG;
		if(avail<sizeof(xz_magic)){*step=COMPRESSOR_STEP_INPUT;return 0;}
	}else if(s->desc->format==COMPRESSOR_FORMAT_BZIP2){
		for(size_t i=0;i<avail&&i<sizeof(bzip2_magic);i++){
			bool match=i==3?bytes[i]>='1'&&bytes[i]<='9':bytes[i]==bzip2_magic[i];
			if(!match)return EBADMSG;
		}
		if(avail<sizeof(bzip2_magic)){*step=COMPRESSOR_STEP_INPUT;return 0;}
	}else return EBADMSG;
	*step=COMPRESSOR_STEP_MEMBER;
	return 0;
}

static int decode_boundary(compressor_stream*s,compressor_io*io,compressor_step*step){
	static const uint8_t xz_magic[6]={0xfd,'7','z','X','Z',0};
	size_t avail;
	const uint8_t*bytes;
	if(s->opts.flags&COMPRESSOR_F_NO_CONCAT)return no_concat_boundary(s,io,step);
	avail=io->input_size-io->input_used;
	bytes=(const uint8_t*)io->input+io->input_used;
	if(s->desc->format==COMPRESSOR_FORMAT_GZIP){
		bool maybe=avail>0&&bytes[0]==0x1f;
		if(avail>=2)maybe=maybe&&bytes[1]==0x8b;
		if(avail>=3)maybe=maybe&&bytes[2]==8;
		if(avail>=3&&maybe){
			if(s->member_count>=s->opts.member_limit)return EFBIG;
			reset_member(s);
			*step=COMPRESSOR_STEP_MORE;
			return 0;
		}
		if(avail&&(!maybe||avail>=3)){
			if(s->opts.flags&COMPRESSOR_F_ALLOW_TRAILING){
				s->state=ST_DONE;
				*step=COMPRESSOR_STEP_DONE;
				return 0;
			}
			return EBADMSG;
		}
		*step=COMPRESSOR_STEP_INPUT;
		return 0;
	}
	if(s->desc->format==COMPRESSOR_FORMAT_XZ){
		uint8_t byte;
		while(io->input_used<io->input_size&&
			((const uint8_t*)io->input)[io->input_used]==0){
			take_input(s,io,&byte);
			s->boundary_pad++;
		}
		avail=io->input_size-io->input_used;
		bytes=(const uint8_t*)io->input+io->input_used;
		if(avail&&(s->boundary_pad&3))
			return EBADMSG;
		for(size_t i=0;i<avail&&i<sizeof(xz_magic);i++){
			if(bytes[i]==xz_magic[i])continue;
			if(s->opts.flags&COMPRESSOR_F_ALLOW_TRAILING){
				s->state=ST_DONE;
				*step=COMPRESSOR_STEP_DONE;
				return 0;
			}
			return EBADMSG;
		}
		if(avail<sizeof(xz_magic)){
			*step=COMPRESSOR_STEP_INPUT;
			return 0;
		}
		if(s->member_count>=s->opts.member_limit)return EFBIG;
		reset_member(s);
		*step=COMPRESSOR_STEP_MORE;
		return 0;
	}
	if(s->desc->format==COMPRESSOR_FORMAT_BZIP2){
		avail=io->input_size-io->input_used;
		bytes=(const uint8_t*)io->input+io->input_used;
		for(size_t i=0;i<avail&&i<4;i++){
			bool match=i==0?bytes[i]=='B':i==1?bytes[i]=='Z':
				i==2?bytes[i]=='h':bytes[i]>='1'&&bytes[i]<='9';
			if(match)continue;
			if(s->opts.flags&COMPRESSOR_F_ALLOW_TRAILING){
				s->state=ST_DONE;
				*step=COMPRESSOR_STEP_DONE;
				return 0;
			}
			return EBADMSG;
		}
		if(avail<4){
			*step=COMPRESSOR_STEP_INPUT;
			return 0;
		}
		if(s->member_count>=s->opts.member_limit)return EFBIG;
		reset_member(s);
		*step=COMPRESSOR_STEP_MORE;
		return 0;
	}
	if(avail){
		if(s->opts.flags&COMPRESSOR_F_ALLOW_TRAILING){
			s->state=ST_DONE;
			*step=COMPRESSOR_STEP_DONE;
			return 0;
		}
		return EBADMSG;
	}
	*step=COMPRESSOR_STEP_INPUT;
	return 0;
}

static int boundary_finish(compressor_stream*s,compressor_io*io){
	bool trailing=!!(s->opts.flags&COMPRESSOR_F_ALLOW_TRAILING);
	if(s->codec_ctx){
		compressor_step local=COMPRESSOR_STEP_MORE;
		bool end=false;
		int r=s->codec->ops->finish(s->codec_ctx,io,&local,&end);
		if(r)return r;
		if(!end)return EBADMSG;
	}
	if(s->desc->format==COMPRESSOR_FORMAT_XZ&&(s->boundary_pad&3))
		return EBADMSG;
	if(io&&io->input_used<io->input_size&&!trailing)return EBADMSG;
	return 0;
}

static int build_header(compressor_stream*s){
	s->stage_used=0;
	if(s->desc->format==COMPRESSOR_FORMAT_GZIP){
		unsigned level=s->opts.level<0?6:(unsigned)s->opts.level;
		s->stage[0]=0x1f;
		s->stage[1]=0x8b;
		s->stage[2]=8;
		s->stage[3]=0;
		memset(s->stage+4,0,6);
		s->stage[8]=level==9?2:level==1?4:0;
		s->stage[9]=0xff;
		s->stage_len=10;
	}else if(s->desc->format==COMPRESSOR_FORMAT_ZLIB){
		unsigned level=s->opts.level<0?6:(unsigned)s->opts.level;
		unsigned cmf=0x78;
		unsigned flg=(level<=1?0:level<=5?1:level==6?2:3)<<6;
		if(s->opts.dictionary){
			if(s->op!=COMPRESSOR_OP_COMPRESS||!s->opts.dictionary_size)return EINVAL;
			flg|=0x20;
			s->use_dictionary=true;
		}
		flg+=(31-(((cmf<<8)|flg)%31))%31;
		s->stage[0]=cmf;
		s->stage[1]=flg;
		s->stage_len=2;
		if(s->use_dictionary){
			put_be32(s->stage+2,adler32_update(1,s->opts.dictionary,
				s->opts.dictionary_size));
			s->stage_len=6;
		}
	}else s->stage_len=0;
	s->stage_used=0;
	return 0;
}

static int build_trailer(compressor_stream*s){
	s->stage_used=0;
	if(s->desc->format==COMPRESSOR_FORMAT_GZIP){
		put_le32(s->stage,s->check);
		put_le32(s->stage+4,(uint32_t)s->member_out);
		s->stage_len=8;
	}else if(s->desc->format==COMPRESSOR_FORMAT_ZLIB){
		put_be32(s->stage,s->check);
		s->stage_len=4;
	}else s->stage_len=0;
	s->stage_used=0;
	return 0;
}

static int copy_stage(compressor_stream*s,compressor_io*io,compressor_step*step,
	stream_state next
){
	while(s->stage_used<s->stage_len){
		if(s->total_out>=s->opts.output_limit)return EFBIG;
		if(!put_output(s,io,s->stage[s->stage_used])){
			*step=COMPRESSOR_STEP_OUTPUT;
			return 0;
		}
		s->stage_used++;
	}
	s->stage_len=0;
	s->stage_used=0;
	s->state=next;
	*step=next==ST_DONE?COMPRESSOR_STEP_DONE:COMPRESSOR_STEP_MORE;
	return 0;
}

int compressor_stream_open(compressor*c,compressor_operation op,
	const compressor_options*opts,compressor_stream**out
){
	compressor_options o;
	const compressor_codec*codec;
	compressor_stream*s;
	unsigned need,capabilities;
	int r;
	if(!c||!out||(op!=COMPRESSOR_OP_COMPRESS&&op!=COMPRESSOR_OP_DECOMPRESS)){
		errno=EINVAL;
		return EINVAL;
	}
	*out=NULL;
	if((r=normalize_options(c,opts,op,false,&o))){errno=r;return r;}
	if(op==COMPRESSOR_OP_DECOMPRESS&&!o.output_limit){errno=EINVAL;return EINVAL;}
	need=op==COMPRESSOR_OP_COMPRESS?COMPRESSOR_CAP_COMPRESS:COMPRESSOR_CAP_DECOMPRESS;
	if((c->capabilities&need)!=need){errno=ENOTSUP;return ENOTSUP;}
	capabilities=o.dictionary?COMPRESSOR_CAP_DICTIONARY:0;
	if(!(codec=compressor_codec_select(c->codec,op,capabilities))){
		errno=ENOTSUP;
		return ENOTSUP;
	}
	if((c->format==COMPRESSOR_FORMAT_GZIP||c->format==COMPRESSOR_FORMAT_DEFLATE)&&
		o.window_limit<RAW_WINDOW){
		errno=EFBIG;
		return EFBIG;
	}
	s=calloc(1,sizeof(*s));
	if(!s){errno=ENOMEM;return ENOMEM;}
	s->desc=c;
	s->codec=codec;
	s->opts=o;
	s->op=op;
	s->check=format_check_init(c->format);
	if(op==COMPRESSOR_OP_COMPRESS){
		if((r=build_header(s))){free(s);errno=r;return r;}
		if((r=codec_open(s,15))){free(s);errno=r;return r;}
		s->state=ST_HEADER;
	}else if(c->format==COMPRESSOR_FORMAT_DEFLATE){
		if((r=codec_open(s,15))){free(s);errno=r;return r;}
		s->state=ST_DATA;
	}else s->state=ST_HEADER;
	*out=s;
	return 0;
}

int compressor_stream_process(compressor_stream*s,compressor_io*io,compressor_step*step){
	int r;
	if(!s||!step||(r=io_validate(io))){errno=EINVAL;return EINVAL;}
	if(s->error){errno=s->error;return s->error;}
	if(s->state==ST_DONE){errno=EINVAL;return EINVAL;}
	for(;;){
		size_t in=io->input_used,out=io->output_used;
		stream_state before=s->state;
		*step=COMPRESSOR_STEP_MORE;
		switch(s->state){
			case ST_HEADER:
				if(s->op==COMPRESSOR_OP_DECOMPRESS)r=decode_header(s,io,step);
				else r=copy_stage(s,io,step,ST_DATA);
				break;
			case ST_DATA:
				r=run_codec(s,io,step,false);
				if(!r&&s->codec_end){
					if(s->op==COMPRESSOR_OP_DECOMPRESS&&
						format_has_trailer(s->desc->format))
						s->state=ST_TRAILER;
					else s->state=ST_BOUNDARY;
					*step=COMPRESSOR_STEP_MORE;
				}
				break;
			case ST_TRAILER:
				if(s->op==COMPRESSOR_OP_DECOMPRESS)r=decode_trailer(s,io,step);
				else r=copy_stage(s,io,step,ST_DONE);
				break;
			case ST_BOUNDARY:
				r=decode_boundary(s,io,step);
				break;
			case ST_ERROR:return s->error;
			case ST_DONE:
			case ST_FLUSH:
				errno=EINVAL;
				return EINVAL;
		}
		if(r)return stream_fail(s,r);
		if(*step!=COMPRESSOR_STEP_MORE)return 0;
		if(in==io->input_used&&out==io->output_used&&s->state==before)
			return stream_fail(s,EIO);
	}
}

int compressor_stream_finish(compressor_stream*s,compressor_io*io,compressor_step*step){
	int r;
	if(!s||!step){errno=EINVAL;return EINVAL;}
	if(s->error){errno=s->error;return s->error;}
	if(s->state==ST_DONE){errno=EINVAL;return EINVAL;}
	if(s->op==COMPRESSOR_OP_DECOMPRESS){
		if(io&&(r=io_validate(io))){errno=r;return r;}
		if(s->state!=ST_BOUNDARY)return stream_fail(s,EBADMSG);
		if((r=boundary_finish(s,io)))return stream_fail(s,r);
		s->state=ST_DONE;
		*step=COMPRESSOR_STEP_DONE;
		return 0;
	}
	if((r=io_validate(io))||io->input_used!=io->input_size){
		errno=EINVAL;
		return EINVAL;
	}
	if(s->state==ST_HEADER||s->state==ST_TRAILER){
		r=copy_stage(s,io,step,s->state==ST_HEADER?ST_DATA:ST_DONE);
		if(r)return stream_fail(s,r);
		if(*step!=COMPRESSOR_STEP_MORE)return 0;
	}
	if(s->state==ST_DATA)s->state=ST_FLUSH;
	if(s->state!=ST_FLUSH){errno=EINVAL;return EINVAL;}
	for(;;){
		size_t out=io->output_used;
		r=run_codec(s,io,step,true);
		if(r)return stream_fail(s,r);
		if(s->codec_end){
			build_trailer(s);
			s->state=ST_TRAILER;
			r=copy_stage(s,io,step,ST_DONE);
			if(r)return stream_fail(s,r);
			return 0;
		}
		if(*step!=COMPRESSOR_STEP_MORE)return 0;
		if(out==io->output_used)return stream_fail(s,EIO);
	}
}

void compressor_stream_close(compressor_stream*s){
	if(!s)return;
	if(s->codec_ctx&&s->codec&&s->codec->ops->close)s->codec->ops->close(s->codec_ctx);
	s->codec_ctx=NULL;
	free(s);
}

static int compressor_once(compressor*c,compressor_operation op,
	const compressor_options*opts,compressor_io*io
){
	compressor_options o;
	compressor_stream*s=NULL;
	compressor_step step;
	int r;
	if(!c||!io){errno=EINVAL;return EINVAL;}
	if((r=io_validate(io))){errno=r;return r;}
	if((r=normalize_options(c,opts,op,true,&o))){errno=r;return r;}
	io->input_used=0;
	io->output_used=0;
	if((r=compressor_stream_open(c,op,&o,&s)))return r;
	for(;;){
		if((r=compressor_stream_process(s,io,&step)))break;
		if(step==COMPRESSOR_STEP_DONE||step==COMPRESSOR_STEP_MEMBER){r=0;break;}
		if(step==COMPRESSOR_STEP_OUTPUT){
			if(op==COMPRESSOR_OP_DECOMPRESS&&o.output_limit!=SIZE_MAX&&
				io->output_used>=o.output_limit)continue;
			if(op==COMPRESSOR_OP_COMPRESS&&o.output_limit!=SIZE_MAX&&
				io->output_used>=o.output_limit){r=EFBIG;break;}
			r=ENOSPC;
			break;
		}
		if(step==COMPRESSOR_STEP_INPUT){
			if((r=compressor_stream_finish(s,io,&step)))break;
			if(step==COMPRESSOR_STEP_DONE){r=0;break;}
			if(step==COMPRESSOR_STEP_OUTPUT){r=ENOSPC;break;}
			if(step==COMPRESSOR_STEP_INPUT){r=EIO;break;}
			continue;
		}
		if(step!=COMPRESSOR_STEP_MORE){r=EIO;break;}
	}
	compressor_stream_close(s);
	if(r)errno=r;
	return r;
}

int compressor_compress(compressor*c,const compressor_options*opts,compressor_io*io){
	return compressor_once(c,COMPRESSOR_OP_COMPRESS,opts,io);
}

int compressor_decompress(compressor*c,const compressor_options*opts,compressor_io*io){
	return compressor_once(c,COMPRESSOR_OP_DECOMPRESS,opts,io);
}
