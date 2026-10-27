/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<compress.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<stdint.h>
#include"../compress/internal.h"
#define BZ_NO_STDIO 1
#include"upstream/bzlib.h"

#ifdef KERNEL
extern int bz2_decode_init(bz_stream*stream,int verbosity,int small);
extern int bz2_decode(bz_stream*stream);
extern int bz2_decode_end(bz_stream*stream);
#define BZ2_bzDecompressInit bz2_decode_init
#define BZ2_bzDecompress bz2_decode
#define BZ2_bzDecompressEnd bz2_decode_end
#endif

void bz_internal_error(int errcode){
	(void)errcode;
	__builtin_trap();
}

typedef union bzip2_block{
	uint64_t align[2];
	size_t size;
}bzip2_block;

typedef struct bzip2_context{
	bz_stream stream;
	compressor_operation op;
	size_t used,limit,window;
	uint8_t hdr[4];
	size_t hdr_len,hdr_pos;
	bool limit_hit;
	bool started;
	bool ended;
}bzip2_context;

static void*bzip2_alloc(void*opaque,int items,int size){
	bzip2_context*context=opaque;
	bzip2_block*block;
	size_t bytes;
	if(items<0||size<0)return NULL;
	if(compressor_mul_overflow((size_t)items,(size_t)size,&bytes)){
		context->limit_hit=true;
		return NULL;
	}
	if(!bytes)return NULL;
	if(!compressor_memory_fits(context->used,context->limit,bytes)){
		context->limit_hit=true;
		return NULL;
	}
	block=malloc(sizeof(*block)+bytes);
	if(!block)return NULL;
	block->size=bytes;
	context->used+=bytes;
	return block+1;
}

static void bzip2_free(void*opaque,void*address){
	bzip2_context*context=opaque;
	bzip2_block*block;
	if(!address)return;
	block=(bzip2_block*)address-1;
	if(block->size>context->used){context->limit_hit=true;return;}
	context->used-=block->size;
	free(block);
}

static size_t bzip2_memory(compressor_operation op){
	(void)op;
	return sizeof(bzip2_context);
}

static int bzip2_error(bzip2_context*context,int result){
	if(context&&context->limit_hit)return EFBIG;
	switch(result){
		case BZ_OK:
		case BZ_RUN_OK:
		case BZ_FINISH_OK:
		case BZ_STREAM_END:return 0;
		case BZ_MEM_ERROR:return ENOMEM;
		case BZ_DATA_ERROR:
		case BZ_DATA_ERROR_MAGIC:
		case BZ_UNEXPECTED_EOF:return EBADMSG;
		case BZ_PARAM_ERROR:return EINVAL;
		case BZ_SEQUENCE_ERROR:
		case BZ_IO_ERROR:return EIO;
		default:return ENOTSUP;
	}
}

static int bzip2_start_decode(bzip2_context*context){
	size_t block_size;
	int r;
	if(context->hdr_len<sizeof(context->hdr))return EBADMSG;
	if(context->hdr[0]!='B'||context->hdr[1]!='Z'||context->hdr[2]!='h'||
		context->hdr[3]<'1'||context->hdr[3]>'9')return EBADMSG;
	block_size=(size_t)(context->hdr[3]-'0')*100000;
	if(block_size>context->window)return EFBIG;
	context->stream.next_in=(char*)context->hdr;
	context->stream.avail_in=(unsigned)context->hdr_len;
	r=BZ2_bzDecompressInit(&context->stream,0,0);
	if(r)return bzip2_error(context,r);
	context->started=true;
	context->hdr_pos=0;
	return 0;
}

static int bzip2_open(void**out,compressor_operation op,int window_bits,int level,
	size_t window_limit,size_t memory_limit,const void*dictionary,
	size_t dictionary_size
){
	bzip2_context*context;
#ifndef KERNEL
	int r;
#endif
	(void)window_bits;
	(void)dictionary;
	(void)dictionary_size;
	if(!out)return EINVAL;
	*out=NULL;
	context=calloc(1,sizeof(*context));
	if(!context)return ENOMEM;
	context->op=op;
	context->limit=memory_limit;
	context->window=window_limit;
	context->stream.bzalloc=bzip2_alloc;
	context->stream.bzfree=bzip2_free;
	context->stream.opaque=context;
#ifndef KERNEL
	if(op==COMPRESSOR_OP_COMPRESS){
		if(level==COMPRESSOR_LEVEL_DEFAULT)level=9;
		if((size_t)level*100000>window_limit){
			free(context);
			return EFBIG;
		}
		r=BZ2_bzCompressInit(&context->stream,level,0,0);
		if(r){
			r=bzip2_error(context,r);
			free(context);
			return r;
		}
		context->started=true;
	}
#else
	(void)level;
	if(op==COMPRESSOR_OP_COMPRESS){
		free(context);
		return ENOTSUP;
	}
#endif
	*out=context;
	return 0;
}

static int bzip2_process_decode(bzip2_context*context,compressor_io*io,
	compressor_step*step,bool*end
){
	int r;
	if(!context->started){
		while(context->hdr_len<sizeof(context->hdr)&&io->input_used<io->input_size)
			context->hdr[context->hdr_len++]=
				((const uint8_t*)io->input)[io->input_used++];
		if(context->hdr_len<sizeof(context->hdr)){
			*step=COMPRESSOR_STEP_INPUT;
			return 0;
		}
		if((r=bzip2_start_decode(context)))return r;
	}
	for(;;){
		bool from_hdr=context->hdr_pos<context->hdr_len;
		size_t in_avail=from_hdr?context->hdr_len-context->hdr_pos:
			io->input_size-io->input_used;
		size_t out_avail=io->output_size-io->output_used;
		size_t in_size,out_size;
		int result;
		if(in_avail>UINT_MAX)in_avail=UINT_MAX;
		if(out_avail>UINT_MAX)out_avail=UINT_MAX;
		context->stream.next_in=in_avail?
			(from_hdr?(char*)context->hdr+context->hdr_pos:
				(char*)io->input+io->input_used):NULL;
		context->stream.avail_in=(unsigned)in_avail;
		context->stream.next_out=out_avail?(char*)io->output+io->output_used:NULL;
		context->stream.avail_out=(unsigned)out_avail;
		result=BZ2_bzDecompress(&context->stream);
		in_size=in_avail-context->stream.avail_in;
		out_size=out_avail-context->stream.avail_out;
		if(from_hdr){
			context->hdr_pos+=in_size;
			if(context->hdr_pos==context->hdr_len)context->hdr_len=context->hdr_pos=0;
		}else io->input_used+=in_size;
		io->output_used+=out_size;
		if((r=bzip2_error(context,result)))return r;
		if(result==BZ_STREAM_END){
			context->ended=true;
			*end=true;
			*step=COMPRESSOR_STEP_INPUT;
			return 0;
		}
		if(in_size||out_size){
			if(io->output_used>=io->output_size){
				*step=COMPRESSOR_STEP_OUTPUT;
				return 0;
			}
			if(!context->hdr_len&&io->input_used>=io->input_size){
				*step=COMPRESSOR_STEP_INPUT;
				return 0;
			}
			continue;
		}
		if(io->output_used>=io->output_size)*step=COMPRESSOR_STEP_OUTPUT;
		else if(!context->hdr_len&&io->input_used>=io->input_size)
			*step=COMPRESSOR_STEP_INPUT;
		else if(context->hdr_len)*step=COMPRESSOR_STEP_MORE;
		else return EIO;
		return 0;
	}
}

#ifndef KERNEL
static int bzip2_process_compress(bzip2_context*context,compressor_io*io,
	compressor_step*step,bool*end
){
	int r;
	(void)end;
	for(;;){
		size_t in_avail=io->input_size-io->input_used;
		size_t out_avail=io->output_size-io->output_used;
		size_t in_size,out_size;
		int result;
		if(!out_avail){
			*step=COMPRESSOR_STEP_OUTPUT;
			return 0;
		}
		if(in_avail>UINT_MAX)in_avail=UINT_MAX;
		if(out_avail>UINT_MAX)out_avail=UINT_MAX;
		context->stream.next_in=in_avail?(char*)io->input+io->input_used:NULL;
		context->stream.avail_in=(unsigned)in_avail;
		context->stream.next_out=out_avail?(char*)io->output+io->output_used:NULL;
		context->stream.avail_out=(unsigned)out_avail;
		result=BZ2_bzCompress(&context->stream,BZ_RUN);
		in_size=in_avail-context->stream.avail_in;
		out_size=out_avail-context->stream.avail_out;
		io->input_used+=in_size;
		io->output_used+=out_size;
		if(result==BZ_PARAM_ERROR&&!in_avail&&!in_size&&!out_size){
			*step=COMPRESSOR_STEP_INPUT;
			return 0;
		}
		if((r=bzip2_error(context,result)))return r;
		if(in_size||out_size){
			if(io->output_used>=io->output_size){
				*step=COMPRESSOR_STEP_OUTPUT;
				return 0;
			}
			if(io->input_used>=io->input_size){
				*step=COMPRESSOR_STEP_INPUT;
				return 0;
			}
			continue;
		}
		if(io->output_used>=io->output_size)*step=COMPRESSOR_STEP_OUTPUT;
		else if(io->input_used>=io->input_size)*step=COMPRESSOR_STEP_INPUT;
		else return EIO;
		return 0;
	}
}
#endif

static int bzip2_process(void*data,compressor_io*io,compressor_step*step,bool*end){
	bzip2_context*context=data;
	if(!context||!io||!step||!end)return EINVAL;
#ifndef KERNEL
	return context->op==COMPRESSOR_OP_COMPRESS?
		bzip2_process_compress(context,io,step,end):
		bzip2_process_decode(context,io,step,end);
#else
	return bzip2_process_decode(context,io,step,end);
#endif
}

static int bzip2_finish(void*data,compressor_io*io,compressor_step*step,bool*end){
	bzip2_context*context=data;
#ifndef KERNEL
	size_t out_avail,out_size;
	int r;
#endif
	if(!context||!io||!step||!end)return EINVAL;
	if(context->op!=COMPRESSOR_OP_COMPRESS){
		if(!context->ended)return EBADMSG;
		*end=true;
		*step=COMPRESSOR_STEP_DONE;
		return 0;
	}
#ifndef KERNEL
	out_avail=io->output_size-io->output_used;
	if(!out_avail){
		*step=COMPRESSOR_STEP_OUTPUT;
		return 0;
	}
	if(out_avail>UINT_MAX)out_avail=UINT_MAX;
	context->stream.next_in=NULL;
	context->stream.avail_in=0;
	context->stream.next_out=out_avail?(char*)io->output+io->output_used:NULL;
	context->stream.avail_out=(unsigned)out_avail;
	r=BZ2_bzCompress(&context->stream,BZ_FINISH);
	out_size=out_avail-context->stream.avail_out;
	io->output_used+=out_size;
	if(r==BZ_STREAM_END){
		*end=true;
		*step=COMPRESSOR_STEP_OUTPUT;
		return 0;
	}
	if((r=bzip2_error(context,r)))return r;
	if(!out_avail||!out_size)*step=COMPRESSOR_STEP_OUTPUT;
	else *step=COMPRESSOR_STEP_MORE;
	return 0;
#else
	return ENOTSUP;
#endif
}

static void bzip2_close(void*data){
	bzip2_context*context=data;
	if(!context)return;
	if(context->started){
#ifndef KERNEL
		if(context->op==COMPRESSOR_OP_COMPRESS)BZ2_bzCompressEnd(&context->stream);
		else
#endif
			BZ2_bzDecompressEnd(&context->stream);
	}
	free(context);
}

static const compressor_codec_ops bzip2_ops={
	.open=bzip2_open,
	.process=bzip2_process,
	.finish=bzip2_finish,
	.close=bzip2_close,
};

static const compressor_codec bzip2_codec={
	.abi=COMPRESSOR_CODEC_ABI,
	.name="bzip2",
	.priority=10,
#ifdef KERNEL
	.capabilities=COMPRESSOR_CAP_DECOMPRESS,
#else
	.capabilities=COMPRESSOR_CAP_COMPRESS|COMPRESSOR_CAP_DECOMPRESS,
#endif
	.memory=bzip2_memory,
	.ops=&bzip2_ops,
};

int compressor_bzip2_register(void){
	int r=compressor_codec_register(&bzip2_codec);
	return r==EEXIST?0:r;
}
