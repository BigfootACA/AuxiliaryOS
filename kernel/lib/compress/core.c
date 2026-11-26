/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<compress.h>
#include<crc.h>
#include<errno.h>
#include<limits.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include"internal.h"

#define COMPRESSOR_MEMBERS_DEFAULT 1024U
#ifdef KERNEL
#define COMPRESSOR_WINDOW_DEFAULT (16U<<20)
#define COMPRESSOR_MEMORY_DEFAULT (32U<<20)
#else
#define COMPRESSOR_WINDOW_DEFAULT (64U<<20)
#define COMPRESSOR_MEMORY_DEFAULT (128U<<20)
#endif

#define OPTIONS_MIN_SIZE offsetof(compressor_options,reserved)

static compressor*formats[COMPRESSOR_FORMATS_MAX];
static size_t format_count;
static int start_state;

#define START_IDLE 0
#define START_BUSY 1
#define START_DONE 2

int compressor_register_format(compressor*desc){
	if(!desc||!desc->name||!*desc->name||!desc->codec||!desc->ops||
		!desc->ops->probe||!desc->ops->open||!desc->ops->close||
		!desc->ops->reset||
		!desc->ops->encode_header||!desc->ops->decode_header||
		!desc->ops->encode_trailer||!desc->ops->decode_trailer||
		!desc->ops->boundary||!desc->ops->finish_boundary||
		!desc->ops->validate_options)return EINVAL;
	for(size_t i=0;i<format_count;i++)
		if(!strcmp(formats[i]->name,desc->name))return EEXIST;
	if(format_count>=ARRAY_SIZE(formats))return ENOMEM;
	formats[format_count++]=desc;
	return 0;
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
#ifdef KERNEL
	r=0;
	FOREACH_INITDATA(INITDATA_COMPRESSOR,item){
		compressor*desc=item.data->value;
		if(desc&&(r=compressor_register_format(desc))==EEXIST)r=0;
		if(r)break;
	}
#else
	r=0;
#endif
	__atomic_store_n(&start_state,r?-r:START_DONE,__ATOMIC_RELEASE);
	return r;
}

void compressor_test_reset(void){
	__atomic_store_n(&start_state,START_IDLE,__ATOMIC_RELEASE);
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
	for(size_t i=0;i<format_count;i++)
		for(const char*const*n=formats[i]->names;n&&*n;n++)
			if(ieq(name,*n))return formats[i];
	return lookup_failed();
}

compressor*compressor_get_by_ext(const char*ext){
	int r;
	if(!ext)return lookup_failed();
	while(*ext=='.')ext++;
	if(!*ext)return lookup_failed();
	if((r=compressor_start())){errno=r;return NULL;}
	for(size_t i=0;i<format_count;i++)
		for(const char*const*e=formats[i]->exts;e&&*e;e++)
			if(ieq(ext,*e))return formats[i];
	return lookup_failed();
}

compressor*compressor_get_by_filename(const char*path){
	compressor*best=NULL;
	size_t best_len=0,path_len;
	int r;
	if(!path)return lookup_failed();
	path_len=strlen(path);
	if((r=compressor_start())){errno=r;return NULL;}
	for(size_t i=0;i<format_count;i++)
		for(const char*const*e=formats[i]->exts;e&&*e;e++){
			size_t len=strlen(*e);
			if(len<=best_len||len>=path_len)continue;
			const char*suffix=path+path_len-len;
			if(suffix[-1]!='.'||!ieq_n(suffix,len,*e))continue;
			best=formats[i];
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
	for(size_t i=0;i<format_count;i++)
		for(const char*const*m=formats[i]->mimes;m&&*m;m++)
			if(ieq_n(mime,len,*m))return formats[i];
	return lookup_failed();
}

compressor*compressor_get_by_format(const void*data,size_t len){
	int r;
	if(!data)return lookup_failed();
	if((r=compressor_start())){errno=r;return NULL;}
	for(size_t i=0;i<format_count;i++)
		if(formats[i]->ops->probe(data,len)==0)return formats[i];
	return lookup_failed();
}

bool compressor_is_compressed(const void*data,size_t len){
	return compressor_get_by_format(data,len)!=NULL;
}

static int options_defaults(compressor_options*opts){
	if(!opts){errno=EINVAL;return EINVAL;}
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
	if(!c){errno=EINVAL;return EINVAL;}
	return options_defaults(opts);
}

static int normalize_options(compressor*c,const compressor_options*in,
	compressor_operation op,bool one_shot,compressor_options*out
){
	int r;
	if((r=options_defaults(out)))return r;
	if(in){
		if(in->size<OPTIONS_MIN_SIZE)return EINVAL;
		memset(out,0,sizeof(*out));
		memcpy(out,in,in->size<sizeof(*out)?in->size:sizeof(*out));
		if(!out->window_limit)out->window_limit=COMPRESSOR_WINDOW_DEFAULT;
		if(!out->memory_limit)out->memory_limit=COMPRESSOR_MEMORY_DEFAULT;
		if(!out->member_limit)out->member_limit=COMPRESSOR_MEMBERS_DEFAULT;
		if(out->flags&~(COMPRESSOR_F_ALLOW_TRAILING|COMPRESSOR_F_NO_CONCAT|
			COMPRESSOR_F_ACCELERATE|COMPRESSOR_F_SINGLE_MEMBER))return EINVAL;
		if((out->flags&(COMPRESSOR_F_ALLOW_TRAILING|COMPRESSOR_F_NO_CONCAT))==
			(COMPRESSOR_F_ALLOW_TRAILING|COMPRESSOR_F_NO_CONCAT))return EINVAL;
		if((out->flags&COMPRESSOR_F_SINGLE_MEMBER)&&
			(out->flags&(COMPRESSOR_F_ALLOW_TRAILING|COMPRESSOR_F_NO_CONCAT)))
			return EINVAL;
		if((out->dictionary&&!out->dictionary_size)||
			(!out->dictionary&&out->dictionary_size))return EINVAL;
	}else if(op==COMPRESSOR_OP_DECOMPRESS&&!one_shot)return EINVAL;
	if(!out->output_limit&&one_shot)out->output_limit=SIZE_MAX;
	if(!out->output_limit&&op==COMPRESSOR_OP_COMPRESS)out->output_limit=SIZE_MAX;
	if(out->block_size)return ENOTSUP;
	if(out->level!=COMPRESSOR_LEVEL_DEFAULT&&
		(out->level<c->level_min||out->level>c->level_max))return EINVAL;
	if(out->dictionary&&(c->capabilities&COMPRESSOR_CAP_DICTIONARY)==0)return ENOTSUP;
	if(out->dictionary_size>32768U)return EFBIG;
	return c->ops->validate_options(c,out);
}

static int stream_fail(compressor_stream*s,int error){
	if(!s->error)s->error=error;
	s->state=COMPRESSOR_STREAM_ERROR;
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

bool compressor_take_input(compressor_stream*s,compressor_io*io,uint8_t*byte){
	if(io->input_used>=io->input_size)return false;
	*byte=((const uint8_t*)io->input)[io->input_used++];
	s->total_in++;
	return true;
}

bool compressor_put_output(compressor_stream*s,compressor_io*io,uint8_t byte){
	if(io->output_used>=io->output_size)return false;
	((uint8_t*)io->output)[io->output_used++]=byte;
	s->total_out++;
	return true;
}

int compressor_finish_output(compressor_stream*s,compressor_step*step){
	s->state=COMPRESSOR_STREAM_DONE;
	*step=COMPRESSOR_STEP_DONE;
	return 0;
}

uint32_t compressor_adler32(uint32_t adler,const void*bytes,size_t len){
	const uint8_t*data=bytes;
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

static uint32_t check_init(compressor*c){
	return c->check==COMPRESSOR_CHECK_ADLER32?1:0;
}

static uint32_t check_update(compressor*c,uint32_t check,
	const void*data,size_t len
){
	if(c->check==COMPRESSOR_CHECK_CRC32)
		return crc32_update(check,data,len);
	if(c->check==COMPRESSOR_CHECK_ADLER32)
		return compressor_adler32(check,data,len);
	return check;
}

int compressor_member_begin(compressor_stream*s){
	if(s->member_count>=s->opts.member_limit)return EFBIG;
	s->member_count++;
	return 0;
}

int compressor_codec_open(compressor_stream*s,unsigned window){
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

static void close_codec(compressor_stream*s){
	if(s->codec_ctx&&s->codec&&s->codec->ops->close)
		s->codec->ops->close(s->codec_ctx);
	s->codec_ctx=NULL;
}

int compressor_member_reset(compressor_stream*s){
	int r;
	if(s->codec_ctx&&s->codec->ops->reset)
		r=s->codec->ops->reset(s->codec_ctx);
	else{
		close_codec(s);
		r=0;
	}
	if(r)return r;
	s->member_out=0;
	s->check=check_init(s->desc);
	s->use_dictionary=false;
	s->codec_end=false;
	s->boundary_pad=0;
	s->stage_len=s->stage_used=0;
	s->trailer_len=s->trailer_used=0;
	s->desc->ops->reset(s);
	s->state=COMPRESSOR_STREAM_HEADER;
	return 0;
}

static int copy_stage(compressor_stream*s,compressor_io*io,compressor_step*step,
	enum compressor_stream_state next
){
	while(s->stage_used<s->stage_len){
		if(s->total_out>=s->opts.output_limit)return EFBIG;
		if(!compressor_put_output(s,io,s->stage[s->stage_used])){
			*step=COMPRESSOR_STEP_OUTPUT;
			return 0;
		}
		s->stage_used++;
	}
	s->stage_len=0;
	s->stage_used=0;
	s->state=next;
	*step=next==COMPRESSOR_STREAM_DONE?
		COMPRESSOR_STEP_DONE:COMPRESSOR_STEP_MORE;
	return 0;
}

static int run_codec(compressor_stream*s,compressor_io*io,compressor_step*step,
	bool finish
){
	size_t in_before=io->input_used,out_before=io->output_used;
	size_t out_size=io->output_size,produced=0,consumed,probe_produced=0;
	void*out_ptr=io->output;
	bool probe=false,end=false;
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
			s->check=check_update(s->desc,s->check,data,produced);
		}
	}
	if(consumed&&s->op==COMPRESSOR_OP_COMPRESS&&s->desc->checks_input){
		s->member_out+=consumed;
		s->check=check_update(s->desc,s->check,
			(const uint8_t*)io->input+in_before,consumed);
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

int compressor_stream_open(compressor*c,compressor_operation op,
	const compressor_options*opts,compressor_stream**out
){
	compressor_options o;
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
	if((c->codec->capabilities&capabilities)!=capabilities){
		errno=ENOTSUP;
		return ENOTSUP;
	}
	if(c->min_window&&o.window_limit<c->min_window){
		errno=EFBIG;
		return EFBIG;
	}
	s=calloc(1,sizeof(*s));
	if(!s){errno=ENOMEM;return ENOMEM;}
	s->desc=c;
	s->codec=c->codec;
	s->opts=o;
	s->op=op;
	s->check=check_init(c);
	if((r=c->ops->open(s))){free(s);errno=r;return r;}
	if(op==COMPRESSOR_OP_COMPRESS){
		if((r=c->ops->encode_header(s))){
			c->ops->close(s);
			free(s);
			errno=r;
			return r;
		}
	}
	s->state=COMPRESSOR_STREAM_HEADER;
	*out=s;
	return 0;
}

int compressor_stream_prepare(compressor_stream*s,unsigned window){
	if(!s||s->op!=COMPRESSOR_OP_DECOMPRESS||
		s->state!=COMPRESSOR_STREAM_HEADER)return EINVAL;
	/* A zero window is selected from a framed stream header. */
	if(!window)return 0;
	if(s->codec_ctx)return 0;
	return compressor_codec_open(s,window);
}

size_t compressor_stream_memory(const compressor_stream*s){
	if(!s||!s->codec||!s->codec->memory)return 0;
	return sizeof(*s)+s->codec->memory(s->op);
}

size_t compressor_stream_allocations(const compressor_stream*s){
	if(!s||!s->codec_ctx||!s->codec||!s->codec->ops->allocations)return 0;
	return s->codec->ops->allocations(s->codec_ctx);
}

int compressor_stream_process(compressor_stream*s,compressor_io*io,compressor_step*step){
	int r;
	if(!s||!step||(r=io_validate(io))){errno=EINVAL;return EINVAL;}
	if(s->error){errno=s->error;return s->error;}
	if(s->state==COMPRESSOR_STREAM_DONE){errno=EINVAL;return EINVAL;}
	for(;;){
		size_t in=io->input_used,out=io->output_used;
		enum compressor_stream_state before=s->state;
		*step=COMPRESSOR_STEP_MORE;
		switch(s->state){
			case COMPRESSOR_STREAM_HEADER:
				if(s->op==COMPRESSOR_OP_DECOMPRESS)
					r=s->desc->ops->decode_header(s,io,step);
				else r=copy_stage(s,io,step,COMPRESSOR_STREAM_DATA);
				break;
			case COMPRESSOR_STREAM_DATA:
				r=run_codec(s,io,step,false);
				if(!r&&s->codec_end){
					if(s->op==COMPRESSOR_OP_DECOMPRESS&&
						s->desc->trailer_size){
						s->trailer_len=s->desc->trailer_size;
						s->trailer_used=0;
						s->state=COMPRESSOR_STREAM_TRAILER;
					}else if(s->op==COMPRESSOR_OP_DECOMPRESS&&
						(s->opts.flags&COMPRESSOR_F_SINGLE_MEMBER)){
						s->state=COMPRESSOR_STREAM_DONE;
						*step=COMPRESSOR_STEP_DONE;
					}
					else s->state=COMPRESSOR_STREAM_BOUNDARY;
					if(*step!=COMPRESSOR_STEP_DONE)*step=COMPRESSOR_STEP_MORE;
				}
				break;
			case COMPRESSOR_STREAM_TRAILER:
				if(s->op==COMPRESSOR_OP_DECOMPRESS)
					r=s->desc->ops->decode_trailer(s,io,step);
				else r=copy_stage(s,io,step,COMPRESSOR_STREAM_DONE);
				if(!r&&s->op==COMPRESSOR_OP_DECOMPRESS&&
					s->state==COMPRESSOR_STREAM_BOUNDARY&&
					(s->opts.flags&COMPRESSOR_F_SINGLE_MEMBER)){
					s->state=COMPRESSOR_STREAM_DONE;
					*step=COMPRESSOR_STEP_DONE;
				}
				break;
			case COMPRESSOR_STREAM_BOUNDARY:
				r=s->desc->ops->boundary(s,io,step);
				break;
			case COMPRESSOR_STREAM_ERROR:return s->error;
			case COMPRESSOR_STREAM_DONE:
			case COMPRESSOR_STREAM_FLUSH:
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
	bool end=false;
	if(!s||!step){errno=EINVAL;return EINVAL;}
	if(s->error){errno=s->error;return s->error;}
	if(s->state==COMPRESSOR_STREAM_DONE){errno=EINVAL;return EINVAL;}
	if(s->op==COMPRESSOR_OP_DECOMPRESS){
		if(io&&(r=io_validate(io))){errno=r;return r;}
		if(s->state==COMPRESSOR_STREAM_DATA&&s->desc->implicit_end&&io&&
			io->input_used==io->input_size){
			if((r=s->codec->ops->finish(s->codec_ctx,io,step,&end)))
				return stream_fail(s,r);
			if(!end)return stream_fail(s,EBADMSG);
			if((r=s->desc->ops->finish_boundary(s,io)))
				return stream_fail(s,r);
			s->codec_end=true;
			s->state=COMPRESSOR_STREAM_DONE;
			*step=COMPRESSOR_STEP_DONE;
			return 0;
		}
		if(s->state!=COMPRESSOR_STREAM_BOUNDARY)return stream_fail(s,EBADMSG);
		if((r=s->desc->ops->finish_boundary(s,io)))return stream_fail(s,r);
		s->state=COMPRESSOR_STREAM_DONE;
		*step=COMPRESSOR_STEP_DONE;
		return 0;
	}
	if((r=io_validate(io))||io->input_used!=io->input_size){
		errno=EINVAL;
		return EINVAL;
	}
	if(s->state==COMPRESSOR_STREAM_HEADER||s->state==COMPRESSOR_STREAM_TRAILER){
		r=copy_stage(s,io,step,s->state==COMPRESSOR_STREAM_HEADER?
			COMPRESSOR_STREAM_DATA:COMPRESSOR_STREAM_DONE);
		if(r)return stream_fail(s,r);
		if(*step!=COMPRESSOR_STEP_MORE)return 0;
	}
	if(s->state==COMPRESSOR_STREAM_DATA)s->state=COMPRESSOR_STREAM_FLUSH;
	if(s->state!=COMPRESSOR_STREAM_FLUSH){errno=EINVAL;return EINVAL;}
	for(;;){
		size_t out=io->output_used;
		r=run_codec(s,io,step,true);
		if(r)return stream_fail(s,r);
		if(s->codec_end){
			if((r=s->desc->ops->encode_trailer(s)))
				return stream_fail(s,r);
			s->state=COMPRESSOR_STREAM_TRAILER;
			r=copy_stage(s,io,step,COMPRESSOR_STREAM_DONE);
			if(r)return stream_fail(s,r);
			return 0;
		}
		if(*step!=COMPRESSOR_STEP_MORE)return 0;
		if(out==io->output_used)return stream_fail(s,EIO);
	}
}

int compressor_stream_reset(compressor_stream*s){
	int r;
	if(!s){errno=EINVAL;return EINVAL;}
	s->total_in=s->total_out=s->member_out=0;
	s->member_count=0;
	s->error=0;
	if((r=compressor_member_reset(s))){errno=r;return r;}
	if(s->op==COMPRESSOR_OP_COMPRESS&&
		(r=s->desc->ops->encode_header(s))){errno=r;return r;}
	return 0;
}

void compressor_stream_close(compressor_stream*s){
	if(!s)return;
	close_codec(s);
	if(s->desc&&s->desc->ops->close)s->desc->ops->close(s);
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
