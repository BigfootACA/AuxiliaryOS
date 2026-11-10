/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<compress.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include"internal.h"

#define LZ4_LEGACY_MAGIC 0x184c2102U
#define LZ4_LEGACY_BLOCK (8U<<20)

typedef struct lz4_legacy_context{
	uint8_t*block;
	size_t block_len,block_used;
	uint8_t*compressed;
	size_t compressed_size,compressed_used;
	size_t block_size,header_start;
	const void*header_input;
	uint8_t header[4];
	size_t header_len;
	unsigned blocks;
	bool block_pending;
}lz4_legacy_context;

static const char*const lz4_legacy_names[]={"lz4-legacy","lz4l",NULL};
static const char*const lz4_legacy_exts[]={"lz4l",NULL};
static const char*const lz4_legacy_mimes[]={"application/x-lz4-legacy",NULL};

static size_t lz4_legacy_memory(compressor_operation op){
	(void)op;
	return sizeof(lz4_legacy_context)+LZ4_LEGACY_BLOCK+
		compressor_lz4_compress_bound(LZ4_LEGACY_BLOCK);
}

static int lz4_legacy_open(void**out,compressor_operation op,int window_bits,
	int level,size_t window_limit,size_t memory_limit,
	const void*dictionary,size_t dictionary_size
){
	lz4_legacy_context*context;
	(void)window_bits;
	(void)level;
	(void)window_limit;
	(void)dictionary;
	(void)dictionary_size;
	if(!out)return EINVAL;
	*out=NULL;
	if(op!=COMPRESSOR_OP_DECOMPRESS)return ENOTSUP;
	(void)memory_limit;
	context=calloc(1,sizeof(*context));
	if(!context)return ENOMEM;
	context->block=malloc(LZ4_LEGACY_BLOCK);
	if(!context->block){
		free(context);
		return ENOMEM;
	}
	*out=context;
	return 0;
}

static int lz4_legacy_process(void*data,compressor_io*io,compressor_step*step,
	bool*end
){
	lz4_legacy_context*context=data;
	bool header_current=false;
	if(!context||!io||!step||!end)return EINVAL;
	for(;;){
		if(context->block_used<context->block_len){
			size_t avail=io->output_size-io->output_used;
			size_t left=context->block_len-context->block_used;
			size_t copy=avail<left?avail:left;
			if(copy){
				memcpy((uint8_t*)io->output+io->output_used,
					context->block+context->block_used,copy);
				io->output_used+=copy;
				context->block_used+=copy;
			}
			if(context->block_used<context->block_len){
				*step=COMPRESSOR_STEP_OUTPUT;
				return 0;
			}
			context->block_len=context->block_used=0;
			continue;
		}
		while(!context->block_pending){
			if(context->header_len<4){
				if(io->input_used>=io->input_size){
					*step=COMPRESSOR_STEP_INPUT;
					return 0;
				}
				if(!context->header_len){
					context->header_start=io->input_used;
					context->header_input=io->input;
					header_current=true;
				}
				context->header[context->header_len++]=
					((const uint8_t*)io->input)[io->input_used++];
				if(context->header_len<4)continue;
			}
			uint32_t size=compressor_get_le32(context->header);
			context->header_len=0;
			if(!size){
				*end=true;
				*step=COMPRESSOR_STEP_INPUT;
				return 0;
			}
			if(size==LZ4_LEGACY_MAGIC)continue;
			if(size>compressor_lz4_compress_bound(LZ4_LEGACY_BLOCK)){
				io->input_used=header_current?context->header_start:0;
				*end=true;
				*step=COMPRESSOR_STEP_INPUT;
				return 0;
			}
			if(!context->compressed){
				size_t bound=compressor_lz4_compress_bound(LZ4_LEGACY_BLOCK);
				context->compressed=malloc(bound);
				if(!context->compressed)return ENOMEM;
				context->compressed_size=bound;
			}
			if(size>context->compressed_size)return EFBIG;
			context->block_size=size;
			context->block_pending=true;
		}
		size_t size=context->block_size;
		while(context->compressed_used<size){
			size_t avail=io->input_size-io->input_used;
			if(!avail){*step=COMPRESSOR_STEP_INPUT;return 0;}
			size_t left=size-context->compressed_used;
			size_t copy=avail<left?avail:left;
			memcpy(context->compressed+context->compressed_used,
				(const uint8_t*)io->input+io->input_used,copy);
			context->compressed_used+=copy;
			io->input_used+=copy;
		}
		{
			size_t produced=0;
			int r=compressor_lz4_block_decompress(context->compressed,size,
				context->block,LZ4_LEGACY_BLOCK,&produced);
			context->compressed_used=0;
			context->block_pending=false;
			if(r){
				if(context->blocks){
					io->input_used=header_current?context->header_start:0;
					*end=true;
					*step=COMPRESSOR_STEP_INPUT;
					return 0;
				}
				return EBADMSG;
			}
			context->block_len=produced;
			context->block_used=0;
			context->blocks++;
		}
	}
}

static int lz4_legacy_finish(void*data,compressor_io*io,compressor_step*step,
	bool*end
){
	lz4_legacy_context*context=data;
	if(!context||!step||!end)return EINVAL;
	if(context->block_pending&&context->blocks&&io&&
		context->header_input==io->input&&context->header_start<=io->input_used){
		io->input_used=context->header_start;
		context->block_pending=false;
		context->compressed_used=0;
		*end=true;
		*step=COMPRESSOR_STEP_INPUT;
		return 0;
	}
	if(context->header_len||context->block_pending||context->compressed_used||
		context->block_used<context->block_len)return EBADMSG;
	*end=true;
	*step=COMPRESSOR_STEP_INPUT;
	return 0;
}

static void lz4_legacy_close(void*data){
	lz4_legacy_context*context=data;
	if(!context)return;
	free(context->block);
	free(context->compressed);
	free(context);
}

static const compressor_codec_ops lz4_legacy_codec_ops={
	.open=lz4_legacy_open,
	.process=lz4_legacy_process,
	.finish=lz4_legacy_finish,
	.close=lz4_legacy_close,
};

const compressor_codec compressor_lz4_legacy_codec={
	.abi=COMPRESSOR_CODEC_ABI,
	.name="lz4-legacy",
	.priority=10,
	.capabilities=COMPRESSOR_CAP_DECOMPRESS,
	.memory=lz4_legacy_memory,
	.ops=&lz4_legacy_codec_ops,
};

static int lz4_legacy_probe(const void*data,size_t len){
	const uint8_t*b=data;
	if(len<4||compressor_get_le32(b)!=LZ4_LEGACY_MAGIC)return ENOENT;
	return 0;
}

static int lz4_legacy_format_open(compressor_stream*s){
	(void)s;
	return 0;
}

static void lz4_legacy_format_close(compressor_stream*s){
	(void)s;
}

static void lz4_legacy_format_reset(compressor_stream*s){
	(void)s;
}

static int lz4_legacy_encode_header(compressor_stream*s){
	(void)s;
	return ENOTSUP;
}

static int lz4_legacy_decode_header(compressor_stream*s,compressor_io*io,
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

static int lz4_legacy_encode_trailer(compressor_stream*s){
	(void)s;
	return ENOTSUP;
}

static int lz4_legacy_decode_trailer(compressor_stream*s,compressor_io*io,
	compressor_step*step
){
	(void)s;
	(void)io;
	(void)step;
	return EBADMSG;
}

static int lz4_legacy_boundary(compressor_stream*s,compressor_io*io,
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

static int lz4_legacy_finish_boundary(compressor_stream*s,compressor_io*io){
	if(io&&io->input_used<io->input_size&&
		!(s->opts.flags&COMPRESSOR_F_ALLOW_TRAILING))return EBADMSG;
	return 0;
}

static int lz4_legacy_validate(const compressor*desc,
	const compressor_options*opts
){
	(void)desc;
	(void)opts;
	return 0;
}

static const compressor_format_ops lz4_legacy_ops={
	.probe=lz4_legacy_probe,
	.open=lz4_legacy_format_open,
	.close=lz4_legacy_format_close,
	.reset=lz4_legacy_format_reset,
	.encode_header=lz4_legacy_encode_header,
	.decode_header=lz4_legacy_decode_header,
	.encode_trailer=lz4_legacy_encode_trailer,
	.decode_trailer=lz4_legacy_decode_trailer,
	.boundary=lz4_legacy_boundary,
	.finish_boundary=lz4_legacy_finish_boundary,
	.validate_options=lz4_legacy_validate,
};

static compressor lz4_legacy_desc={
	.name="lz4-legacy",
	.names=lz4_legacy_names,
	.exts=lz4_legacy_exts,
	.mimes=lz4_legacy_mimes,
	.codec=&compressor_lz4_legacy_codec,
	.ops=&lz4_legacy_ops,
	.capabilities=COMPRESSOR_CAP_DECOMPRESS,
	.check=COMPRESSOR_CHECK_NONE,
	.trailer_size=0,
	.min_window=0,
	.checks_input=false,
	.implicit_end=true,
	.level_min=0,
	.level_max=12,
};

REGISTER_COMPRESSOR(lz4_legacy_desc);
