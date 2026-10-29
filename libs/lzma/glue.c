/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<compress.h>
#include<errno.h>
#include<stdlib.h>
#include<stdint.h>
#include"../../kernel/lib/compress/internal.h"
#include"upstream/C/7zCrc.h"
#include"upstream/C/Xz.h"
#include"upstream/C/XzCrc64.h"

typedef union xz_block{
	uint64_t align[2];
	size_t size;
}xz_block;

typedef struct xz_alloc{
	ISzAlloc vt;
	size_t used,limit,window;
	bool limit_hit;
}xz_alloc;

typedef struct xz_context{
	CXzUnpacker unpacker;
	xz_alloc alloc;
	bool header_ready;
	bool ended;
}xz_context;

static void*xz_alloc_alloc(ISzAllocPtr allocator,size_t size){
	xz_alloc*alloc=(xz_alloc*)(void*)allocator;
	xz_block*block;
	if(!size)return NULL;
	if(size>alloc->window||!compressor_memory_fits(alloc->used,alloc->limit,size)){
		alloc->limit_hit=true;
		return NULL;
	}
	block=malloc(sizeof(*block)+size);
	if(!block)return NULL;
	block->size=size;
	alloc->used+=size;
	return block+1;
}

static void xz_alloc_free(ISzAllocPtr allocator,void*address){
	xz_alloc*alloc=(xz_alloc*)(void*)allocator;
	xz_block*block;
	if(!address)return;
	block=(xz_block*)address-1;
	if(block->size>alloc->used){alloc->limit_hit=true;return;}
	alloc->used-=block->size;
	free(block);
}

static size_t xz_memory(compressor_operation op){
	(void)op;
	return sizeof(xz_context);
}

static int xz_error(SRes result,xz_context*context){
	if(context&&context->alloc.limit_hit)return EFBIG;
	switch(result){
		case SZ_OK:return 0;
		case SZ_ERROR_MEM:return ENOMEM;
		case SZ_ERROR_DATA:
		case SZ_ERROR_CRC:
		case SZ_ERROR_NO_ARCHIVE:
		case SZ_ERROR_ARCHIVE:return EBADMSG;
		case SZ_ERROR_UNSUPPORTED:return ENOTSUP;
		case SZ_ERROR_PARAM:return EINVAL;
		default:return EIO;
	}
}

static int xz_open(void**out,compressor_operation op,int window_bits,int level,
	size_t window_limit,size_t memory_limit,const void*dictionary,
	size_t dictionary_size
){
	xz_context*context;
	(void)window_bits;
	(void)level;
	(void)dictionary;
	(void)dictionary_size;
	if(!out)return EINVAL;
	*out=NULL;
	if(op!=COMPRESSOR_OP_DECOMPRESS)return ENOTSUP;
	context=calloc(1,sizeof(*context));
	if(!context)return ENOMEM;
	context->alloc.vt.Alloc=xz_alloc_alloc;
	context->alloc.vt.Free=xz_alloc_free;
	context->alloc.limit=memory_limit;
	context->alloc.window=window_limit;
	XzUnpacker_Construct(&context->unpacker,&context->alloc.vt);
	XzUnpacker_Init(&context->unpacker);
	*out=context;
	return 0;
}

static int xz_process(void*data,compressor_io*io,compressor_step*step,bool*end){
	xz_context*context=data;
	if(!context||!io||!step||!end)return EINVAL;
	for(;;){
		size_t in_avail=io->input_size-io->input_used;
		size_t out_avail=io->output_size-io->output_used;
		size_t in_size,out_size;
		ECoderStatus status;
		SRes result;
		bool boundary;
		int r;
		if(!context->header_ready&&
			context->unpacker.state==XZ_STATE_STREAM_HEADER&&
			context->unpacker.pos<XZ_STREAM_HEADER_SIZE){
			size_t left=XZ_STREAM_HEADER_SIZE-context->unpacker.pos;
			if(in_avail>left)in_avail=left;
		}
		in_size=in_avail;
		out_size=out_avail;
		result=XzUnpacker_Code(&context->unpacker,
			out_avail?(uint8_t*)io->output+io->output_used:NULL,&out_size,
			in_avail?(const uint8_t*)io->input+io->input_used:NULL,&in_size,
			false,CODER_FINISH_ANY,&status);
		io->input_used+=in_size;
		io->output_used+=out_size;
		boundary=context->header_ready&&
			context->unpacker.numFinishedStreams&&
			context->unpacker.state==XZ_STATE_STREAM_HEADER&&
			context->unpacker.pos==0;
		if(result==SZ_ERROR_NO_ARCHIVE&&boundary){
			context->ended=true;
			*end=true;
			*step=COMPRESSOR_STEP_INPUT;
			return 0;
		}
		if((r=xz_error(result,context)))return r;
		if(!context->header_ready&&
			context->unpacker.state==XZ_STATE_STREAM_HEADER&&
			context->unpacker.pos==XZ_STREAM_HEADER_SIZE){
			context->header_ready=true;
			context->unpacker.decodeToStreamSignature=True;
		}
		if(XzUnpacker_IsStreamWasFinished(&context->unpacker)||boundary){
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

static int xz_finish(void*data,compressor_io*io,compressor_step*step,bool*end){
	xz_context*context=data;
	(void)io;
	if(!context||!step||!end)return EINVAL;
	if(!context->ended)return EBADMSG;
	*end=true;
	*step=COMPRESSOR_STEP_DONE;
	return 0;
}

static void xz_close(void*data){
	xz_context*context=data;
	if(!context)return;
	XzUnpacker_Free(&context->unpacker);
	free(context);
}

static const compressor_codec_ops xz_ops={
	.open=xz_open,
	.process=xz_process,
	.finish=xz_finish,
	.close=xz_close,
};

const compressor_codec compressor_xz_codec={
	.abi=COMPRESSOR_CODEC_ABI,
	.name="xz",
	.priority=10,
	.capabilities=COMPRESSOR_CAP_DECOMPRESS,
	.memory=xz_memory,
	.ops=&xz_ops,
};

static void lzma_crc_init(void);
#ifdef KERNEL
KERNEL_CONSTRUCTOR(lzma_crc_init);
#else
cdecl_attr_constructor static void lzma_crc_init(void);
#endif
static void lzma_crc_init(void){
	CrcGenerateTable();
	Crc64GenerateTable();
}
