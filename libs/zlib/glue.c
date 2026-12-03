/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<compress.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<stdint.h>
#include<string.h>
#include"../../kernel/lib/compress/internal.h"
#define Z_PREFIX 1
#define Z_SOLO 1
#include"../zlib/upstream/zlib.h"

#define ZLIB_USER_INFLATE_MEMORY (96U*1024U)
#define ZLIB_USER_DEFLATE_MEMORY (512U*1024U)

typedef struct zlib_context{
	z_stream stream;
	compressor_operation op;
	size_t allocations;
	bool ended;
}zlib_context;

static voidpf zlib_alloc(voidpf opaque,uInt items,uInt size){
	zlib_context*context=opaque;
	void*address=malloc((size_t)items*size);
	if(address)context->allocations++;
	return address;
}

static void zlib_free(voidpf opaque,voidpf address){
	(void)opaque;
	free(address);
}

static size_t zlib_memory(compressor_operation op){
	return op==COMPRESSOR_OP_COMPRESS?ZLIB_USER_DEFLATE_MEMORY:ZLIB_USER_INFLATE_MEMORY;
}

static int zlib_open_status(int result){
	if(result==Z_OK)return 0;
	if(result==Z_MEM_ERROR)return ENOMEM;
	if(result==Z_DATA_ERROR)return EBADMSG;
	if(result==Z_STREAM_ERROR)return EINVAL;
	if(result==Z_VERSION_ERROR)return ENOTSUP;
	return EIO;
}

static int zlib_open(void**out,compressor_operation op,int window,int level,
	size_t window_limit,size_t memory_limit,
	const void*dictionary,size_t dictionary_size
){
	static const Byte empty_dictionary;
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
	context->stream.zalloc=zlib_alloc;
	context->stream.zfree=zlib_free;
	context->stream.opaque=context;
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
		r=inflateSetDictionary(&context->stream,
			dictionary?dictionary:&empty_dictionary,(uInt)dictionary_size);
		if(r==Z_OK&&!dictionary)
			r=inflateReset(&context->stream);
		if(r!=Z_OK){
			inflateEnd(&context->stream);
			free(context);
			return zlib_open_status(r);
		}
	}
	*out=context;
	return 0;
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
	r=context->op==COMPRESSOR_OP_COMPRESS?deflate(&context->stream,Z_NO_FLUSH):
		inflate(&context->stream,Z_NO_FLUSH);
	io->input_used+=(uInt)in_avail-context->stream.avail_in;
	io->output_used+=(uInt)out_avail-context->stream.avail_out;
	return zlib_status(context,r,step,end);
}

static int zlib_finish(void*data,compressor_io*io,compressor_step*step,bool*end){
	zlib_context*context=data;
	size_t out_avail;
	Byte dummy;
	int r;
	if(!context||!io||!step||!end)return EINVAL;
	if(context->op!=COMPRESSOR_OP_COMPRESS){
		if(!context->ended)return EBADMSG;
		*end=true;
		*step=COMPRESSOR_STEP_DONE;
		return 0;
	}
	out_avail=io->output_size-io->output_used;
	if(out_avail>UINT_MAX)out_avail=UINT_MAX;
	context->stream.next_in=NULL;
	context->stream.avail_in=0;
	context->stream.next_out=out_avail?(Byte*)io->output+io->output_used:&dummy;
	context->stream.avail_out=(uInt)out_avail;
	r=deflate(&context->stream,Z_FINISH);
	io->output_used+=(uInt)out_avail-context->stream.avail_out;
	return zlib_status(context,r,step,end);
}

static int zlib_reset(void*data){
	zlib_context*context=data;
	int r;
	if(!context)return EINVAL;
	r=context->op==COMPRESSOR_OP_COMPRESS?
		deflateReset(&context->stream):inflateReset(&context->stream);
	context->ended=false;
	return zlib_open_status(r);
}

static size_t zlib_allocations(const void*data){
	const zlib_context*context=data;
	return context?context->allocations:0;
}

static void zlib_close(void*data){
	zlib_context*context=data;
	if(!context)return;
	if(context->stream.state){
		if(context->op==COMPRESSOR_OP_COMPRESS)deflateEnd(&context->stream);
		else inflateEnd(&context->stream);
	}
	free(context);
}

static const compressor_codec_ops zlib_ops={
	.open=zlib_open,
	.process=zlib_process,
	.finish=zlib_finish,
	.reset=zlib_reset,
	.allocations=zlib_allocations,
	.close=zlib_close,
};

const compressor_codec compressor_zlib_codec={
	.abi=COMPRESSOR_CODEC_ABI,
	.name="zlib",
	.priority=10,
	.capabilities=COMPRESSOR_CAP_COMPRESS|COMPRESSOR_CAP_DECOMPRESS|COMPRESSOR_CAP_DICTIONARY,
	.memory=zlib_memory,
	.ops=&zlib_ops,
};
