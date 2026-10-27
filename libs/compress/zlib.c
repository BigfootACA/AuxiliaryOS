/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<compress.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<stdint.h>
#include<string.h>
#include"internal.h"
#ifdef KERNEL
#include<linux/zlib.h>
#else
#define Z_PREFIX 1
#define Z_SOLO 1
#include"../zlib/upstream/zlib.h"
#endif

#ifndef KERNEL
#define ZLIB_USER_INFLATE_MEMORY (96U*1024U)
#define ZLIB_USER_DEFLATE_MEMORY (512U*1024U)
#endif

typedef struct zlib_context{
	z_stream stream;
	compressor_operation op;
	bool ended;
#ifdef KERNEL
	void*workspace;
#endif
}zlib_context;

#ifndef KERNEL
static voidpf zlib_alloc(voidpf opaque,uInt items,uInt size){
	(void)opaque;
	return malloc((size_t)items*size);
}

static void zlib_free(voidpf opaque,voidpf address){
	(void)opaque;
	free(address);
}
#endif

static size_t zlib_memory(compressor_operation op){
#ifdef KERNEL
	(void)op;
	return sizeof(zlib_context)+(size_t)zlib_inflate_workspacesize();
#else
	return op==COMPRESSOR_OP_COMPRESS?ZLIB_USER_DEFLATE_MEMORY:ZLIB_USER_INFLATE_MEMORY;
#endif
}

#ifndef KERNEL
static int zlib_open_status(int result){
	if(result==Z_MEM_ERROR)return ENOMEM;
	if(result==Z_DATA_ERROR)return EBADMSG;
	if(result==Z_STREAM_ERROR)return EINVAL;
	if(result==Z_VERSION_ERROR)return ENOTSUP;
	return EIO;
}
#endif

static int zlib_open(void**out,compressor_operation op,int window,int level,
	size_t window_limit,size_t memory_limit,
	const void*dictionary,size_t dictionary_size
){
	zlib_context*context;
	int r;
	(void)window_limit;
	(void)memory_limit;
	if(!out)return EINVAL;
	if((dictionary&&!dictionary_size)||(!dictionary&&dictionary_size))return EINVAL;
	*out=NULL;
	context=calloc(1,sizeof(*context));
	if(!context)return ENOMEM;
	context->op=op;
#ifdef KERNEL
	(void)level;
	if(op!=COMPRESSOR_OP_DECOMPRESS||dictionary||dictionary_size){
		free(context);
		return ENOTSUP;
	}
	context->workspace=malloc(zlib_inflate_workspacesize());
	if(!context->workspace){
		free(context);
		return ENOMEM;
	}
	context->stream.workspace=context->workspace;
	r=zlib_inflateInit2(&context->stream,-window);
	if(r==Z_MEM_ERROR){free(context->workspace);free(context);return ENOMEM;}
	if(r!=Z_OK){free(context->workspace);free(context);return EINVAL;}
	*out=context;
	return 0;
#else
	context->stream.zalloc=zlib_alloc;
	context->stream.zfree=zlib_free;
	if(op==COMPRESSOR_OP_COMPRESS){
		r=deflateInit2(&context->stream,level==COMPRESSOR_LEVEL_DEFAULT?Z_DEFAULT_COMPRESSION:level,
			Z_DEFLATED,-window,8,Z_DEFAULT_STRATEGY);
		if(r!=Z_OK){free(context);return zlib_open_status(r);}
		if(dictionary&&dictionary_size){
			r=deflateSetDictionary(&context->stream,dictionary,(uInt)dictionary_size);
			if(r!=Z_OK){
				deflateEnd(&context->stream);
				free(context);
				return zlib_open_status(r);
			}
		}
	}else{
		r=inflateInit2(&context->stream,-window);
		if(r!=Z_OK){free(context);return zlib_open_status(r);}
		if(dictionary&&dictionary_size){
			r=inflateSetDictionary(&context->stream,dictionary,(uInt)dictionary_size);
			if(r!=Z_OK){
				inflateEnd(&context->stream);
				free(context);
				return zlib_open_status(r);
			}
		}
	}
	*out=context;
	return 0;
#endif
}

static int zlib_status(zlib_context*context,int result,compressor_step*step,bool*end){
	if(result==Z_STREAM_END){
		context->ended=true;
		*end=true;
		*step=COMPRESSOR_STEP_INPUT;
		return 0;
	}
	if(result==Z_OK){
		if(!context->stream.avail_out)*step=COMPRESSOR_STEP_OUTPUT;
		else if(!context->stream.avail_in)*step=COMPRESSOR_STEP_INPUT;
		else *step=COMPRESSOR_STEP_MORE;
		return 0;
	}
	if(result==Z_BUF_ERROR){
		if(!context->stream.avail_out)*step=COMPRESSOR_STEP_OUTPUT;
		else if(!context->stream.avail_in)*step=COMPRESSOR_STEP_INPUT;
		else return EIO;
		return 0;
	}
	if(result==Z_DATA_ERROR)return EBADMSG;
	if(result==Z_MEM_ERROR)return ENOMEM;
	if(result==Z_NEED_DICT)return ENOTSUP;
	if(result==Z_STREAM_ERROR)return EINVAL;
	return EIO;
}

static int zlib_process(void*data,compressor_io*io,compressor_step*step,bool*end){
	zlib_context*context=data;
	size_t in_avail,out_avail;
	Byte dummy;
	int r;
	if(!context||!io||!step||!end)return EINVAL;
	in_avail=io->input_size-io->input_used;
	out_avail=io->output_size-io->output_used;
	if(in_avail>UINT_MAX)in_avail=UINT_MAX;
	if(out_avail>UINT_MAX)out_avail=UINT_MAX;
	context->stream.next_in=in_avail?(Byte*)io->input+io->input_used:NULL;
	context->stream.avail_in=(uInt)in_avail;
	context->stream.next_out=out_avail?(Byte*)io->output+io->output_used:&dummy;
	context->stream.avail_out=(uInt)out_avail;
#ifdef KERNEL
	r=zlib_inflate(&context->stream,Z_NO_FLUSH);
#else
	r=context->op==COMPRESSOR_OP_COMPRESS?deflate(&context->stream,Z_NO_FLUSH):
		inflate(&context->stream,Z_NO_FLUSH);
#endif
	io->input_used+=(uInt)in_avail-context->stream.avail_in;
	io->output_used+=(uInt)out_avail-context->stream.avail_out;
	return zlib_status(context,r,step,end);
}

static int zlib_finish(void*data,compressor_io*io,compressor_step*step,bool*end){
	zlib_context*context=data;
#ifndef KERNEL
	size_t out_avail;
	Byte dummy;
	int r;
#endif
	if(!context||!io||!step||!end)return EINVAL;
	if(context->op!=COMPRESSOR_OP_COMPRESS){
		if(!context->ended)return EBADMSG;
		*end=true;
		*step=COMPRESSOR_STEP_DONE;
		return 0;
	}
#ifdef KERNEL
	return ENOTSUP;
#else
	out_avail=io->output_size-io->output_used;
	if(out_avail>UINT_MAX)out_avail=UINT_MAX;
	context->stream.next_in=NULL;
	context->stream.avail_in=0;
	context->stream.next_out=out_avail?(Byte*)io->output+io->output_used:&dummy;
	context->stream.avail_out=(uInt)out_avail;
	r=deflate(&context->stream,Z_FINISH);
	io->output_used+=(uInt)out_avail-context->stream.avail_out;
	return zlib_status(context,r,step,end);
#endif
}

static void zlib_close(void*data){
	zlib_context*context=data;
	if(!context)return;
#ifdef KERNEL
	zlib_inflateEnd(&context->stream);
	free(context->workspace);
#else
	if(context->stream.state){
		if(context->op==COMPRESSOR_OP_COMPRESS)deflateEnd(&context->stream);
		else inflateEnd(&context->stream);
	}
#endif
	free(context);
}

static const compressor_codec_ops zlib_ops={
	.open=zlib_open,
	.process=zlib_process,
	.finish=zlib_finish,
	.close=zlib_close,
};

static const compressor_codec zlib_codec={
	.abi=COMPRESSOR_CODEC_ABI,
	.name="zlib",
	.priority=10,
#ifdef KERNEL
	.capabilities=COMPRESSOR_CAP_DECOMPRESS,
#else
	.capabilities=COMPRESSOR_CAP_COMPRESS|COMPRESSOR_CAP_DECOMPRESS|COMPRESSOR_CAP_DICTIONARY,
#endif
	.memory=zlib_memory,
	.ops=&zlib_ops,
};

int compressor_zlib_register(void){
	int r=compressor_codec_register(&zlib_codec);
	return r==EEXIST?0:r;
}
