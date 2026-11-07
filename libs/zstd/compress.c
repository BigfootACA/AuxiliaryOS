/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<compress.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#define ZSTD_STATIC_LINKING_ONLY
#include"../../kernel/lib/compress/internal.h"
#include"upstream/lib/zstd.h"

#define ZSTD_STREAM_MEMORY (1U<<20)

typedef struct zstd_context{
	ZSTD_DStream*stream;
}zstd_context;

static size_t zstd_memory(compressor_operation op){
	(void)op;
	return sizeof(zstd_context)+ZSTD_STREAM_MEMORY;
}

static int zstd_open(void**out,compressor_operation op,int window_bits,int level,
	size_t window_limit,size_t memory_limit,const void*dictionary,
	size_t dictionary_size
){
	zstd_context*context;
	size_t result;
	size_t budget;
	(void)window_bits;
	(void)level;
	(void)dictionary;
	(void)dictionary_size;
	if(!out)return EINVAL;
	if(window_limit<1024U||window_limit>(1U<<27))return EFBIG;
	budget=memory_limit<sizeof(*context)+ZSTD_STREAM_MEMORY?
		0:memory_limit-sizeof(*context)-ZSTD_STREAM_MEMORY;
	if(budget<window_limit)return EFBIG;
	*out=NULL;
	if(op!=COMPRESSOR_OP_DECOMPRESS)return ENOTSUP;
	context=calloc(1,sizeof(*context));
	if(!context)return ENOMEM;
	context->stream=ZSTD_createDStream();
	if(!context->stream){
		free(context);
		return ENOMEM;
	}
	result=ZSTD_initDStream(context->stream);
	if(ZSTD_isError(result)){
		ZSTD_freeDStream(context->stream);
		free(context);
		return EINVAL;
	}
	if(ZSTD_DCtx_setMaxWindowSize(context->stream,window_limit)!=
		ZSTD_error_no_error){
		ZSTD_freeDStream(context->stream);
		free(context);
		return EFBIG;
	}
	*out=context;
	return 0;
}

static int zstd_process(void*data,compressor_io*io,compressor_step*step,bool*end){
	zstd_context*context=data;
	ZSTD_inBuffer input;
	ZSTD_outBuffer output;
	size_t result;
	if(!context||!io||!step||!end)return EINVAL;
	input.src=io->input;
	input.size=io->input_size;
	input.pos=io->input_used;
	output.dst=io->output;
	output.size=io->output_size;
	output.pos=io->output_used;
	result=ZSTD_decompressStream(context->stream,&output,&input);
	io->input_used=input.pos;
	io->output_used=output.pos;
	if(ZSTD_isError(result))
		return ZSTD_getErrorCode(result)==ZSTD_error_frameParameter_windowTooLarge?
			EFBIG:EBADMSG;
	if(result==0){
		*end=true;
		*step=COMPRESSOR_STEP_INPUT;
		return 0;
	}
	if(io->output_used>=io->output_size)*step=COMPRESSOR_STEP_OUTPUT;
	else if(io->input_used>=io->input_size)*step=COMPRESSOR_STEP_INPUT;
	else *step=COMPRESSOR_STEP_MORE;
	return 0;
}

static int zstd_finish(void*data,compressor_io*io,compressor_step*step,bool*end){
	(void)data;
	(void)io;
	(void)step;
	(void)end;
	return EBADMSG;
}

static void zstd_close(void*data){
	zstd_context*context=data;
	if(!context)return;
	if(context->stream)ZSTD_freeDStream(context->stream);
	free(context);
}

static const compressor_codec_ops zstd_ops={
	.open=zstd_open,
	.process=zstd_process,
	.finish=zstd_finish,
	.close=zstd_close,
};

const compressor_codec compressor_zstd_codec={
	.abi=COMPRESSOR_CODEC_ABI,
	.name="zstd",
	.priority=10,
	.capabilities=COMPRESSOR_CAP_DECOMPRESS,
	.memory=zstd_memory,
	.ops=&zstd_ops,
};
