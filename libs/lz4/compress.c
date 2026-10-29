/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<compress.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdlib.h>
#include"../../kernel/lib/compress/internal.h"
#include"upstream/lib/lz4.h"
#include"upstream/lib/lz4frame.h"

#define LZ4_FRAME_MEMORY (8U<<20)

typedef struct lz4_frame_context{
	LZ4F_dctx*decoder;
}lz4_frame_context;

static size_t lz4_frame_memory(compressor_operation op){
	(void)op;
	return sizeof(lz4_frame_context)+LZ4_FRAME_MEMORY;
}

static int lz4_frame_open(void**out,compressor_operation op,int window_bits,
	int level,size_t window_limit,size_t memory_limit,
	const void*dictionary,size_t dictionary_size
){
	lz4_frame_context*context;
	size_t result;
	(void)window_bits;
	(void)level;
	(void)window_limit;
	(void)dictionary;
	(void)dictionary_size;
	(void)memory_limit;
	if(!out)return EINVAL;
	*out=NULL;
	if(op!=COMPRESSOR_OP_DECOMPRESS)return ENOTSUP;
	context=calloc(1,sizeof(*context));
	if(!context)return ENOMEM;
	result=LZ4F_createDecompressionContext(&context->decoder,LZ4F_VERSION);
	if(LZ4F_isError(result)){
		free(context);
		return ENOMEM;
	}
	*out=context;
	return 0;
}

static int lz4_frame_process(void*data,compressor_io*io,compressor_step*step,
	bool*end
){
	lz4_frame_context*context=data;
	size_t in_size,out_size,result;
	if(!context||!io||!step||!end)return EINVAL;
	in_size=io->input_size-io->input_used;
	out_size=io->output_size-io->output_used;
	result=LZ4F_decompress(context->decoder,
		out_size?(uint8_t*)io->output+io->output_used:NULL,&out_size,
		in_size?(const uint8_t*)io->input+io->input_used:NULL,&in_size,NULL);
	io->input_used+=in_size;
	io->output_used+=out_size;
	if(LZ4F_isError(result))return EBADMSG;
	if(result==0){
		*end=true;
		*step=COMPRESSOR_STEP_INPUT;
		return 0;
	}
	if(!in_size&&!out_size)return EIO;
	if(io->output_used>=io->output_size)*step=COMPRESSOR_STEP_OUTPUT;
	else if(io->input_used>=io->input_size)*step=COMPRESSOR_STEP_INPUT;
	else *step=COMPRESSOR_STEP_MORE;
	return 0;
}

static int lz4_frame_finish(void*data,compressor_io*io,compressor_step*step,
	bool*end
){
	(void)data;
	(void)io;
	(void)step;
	(void)end;
	return EBADMSG;
}

static void lz4_frame_close(void*data){
	lz4_frame_context*context=data;
	if(!context)return;
	if(context->decoder)LZ4F_freeDecompressionContext(context->decoder);
	free(context);
}

static const compressor_codec_ops lz4_frame_ops={
	.open=lz4_frame_open,
	.process=lz4_frame_process,
	.finish=lz4_frame_finish,
	.close=lz4_frame_close,
};

const compressor_codec compressor_lz4_frame_codec={
	.abi=COMPRESSOR_CODEC_ABI,
	.name="lz4",
	.priority=10,
	.capabilities=COMPRESSOR_CAP_DECOMPRESS,
	.memory=lz4_frame_memory,
	.ops=&lz4_frame_ops,
};

int compressor_lz4_block_decompress(const void*src,size_t src_size,void*dst,
	size_t dst_size,size_t*produced
){
	int result;
	if(src_size>INT_MAX||dst_size>INT_MAX)return EFBIG;
	result=LZ4_decompress_safe(src,dst,(int)src_size,(int)dst_size);
	if(result<0)return EBADMSG;
	if(produced)*produced=(size_t)result;
	return 0;
}

size_t compressor_lz4_compress_bound(size_t size){
	if(size>INT_MAX)return SIZE_MAX;
	return (size_t)LZ4_compressBound((int)size);
}
