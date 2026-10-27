/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<image-decode.h>
#include<image-plugin.h>
#include<errno.h>
#include<limits.h>
#include<setjmp.h>
#include<stdio.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<jpeglib.h>
#include<jerror.h>

typedef struct jpeg_error{
	struct jpeg_error_mgr manager;
	jmp_buf jump;
	int code;
}jpeg_error;

typedef struct jpeg_context{
	struct jpeg_decompress_struct decoder;
	jpeg_error error;
	bool created;
	bool begun;
}jpeg_context;

static void jpeg_error_exit(j_common_ptr common){
	jpeg_error*error=(jpeg_error*)common->err;
	error->code=common->err->msg_code;
	longjmp(error->jump,1);
}

static void jpeg_error_message(j_common_ptr common,int level){
	if(level<0){
		if(common->err->msg_code==JWRN_JPEG_EOF)jpeg_error_exit(common);
		common->err->num_warnings++;
	}
}

static void jpeg_error_setup(j_decompress_ptr decoder,jpeg_error*error){
	decoder->err=jpeg_std_error(&error->manager);
	error->manager.error_exit=jpeg_error_exit;
	error->manager.emit_message=jpeg_error_message;
}

static int jpeg_failure(const jpeg_context*context){
	if(context->error.code==JERR_NO_BACKING_STORE)return -EFBIG;
	if(context->error.code==JERR_OUT_OF_MEMORY)return -ENOMEM;
	return -EINVAL;
}

static int jpeg_probe(const image_input*input,const char*mime,const char*extension){
	(void)mime,(void)extension;
	return input->size>=2&&input->bytes[0]==0xff&&input->bytes[1]==0xd8?80:0;
}

static int jpeg_info(
	const image_input*input,const image_limits*limits,inspected_image*out
){
	inspected_image image={0};
	int result=0;
	if(input->size>ULONG_MAX)return EFBIG;
	jpeg_context*context=calloc(1,sizeof(*context));
	if(!context)return ENOMEM;
	jpeg_error_setup(&context->decoder,&context->error);
	if(setjmp(context->error.jump)){
		result=jpeg_failure(context);
		goto out;
	}
	jpeg_CreateDecompress(&context->decoder,JPEG_LIB_VERSION,
		sizeof(context->decoder));
	context->created=true;
	jpeg_mem_src(&context->decoder,input->bytes,(unsigned long)input->size);
	if(jpeg_read_header(&context->decoder,TRUE)!=JPEG_HEADER_OK)goto invalid;
	if(context->decoder.data_precision!=8){
		result=-ENOTSUP;
		goto out;
	}
	image.width=context->decoder.image_width;
	image.height=context->decoder.image_height;
	image.channels=context->decoder.num_components;
	image.depth=context->decoder.data_precision*context->decoder.num_components;
	image.progressive=context->decoder.progressive_mode!=0;
	image.frame_count=1;
	if(!image.width||!image.height||image.width>limits->max_width||
		image.height>limits->max_height||
		(uint64_t)image.width*image.height>limits->max_pixels){
		result=-EFBIG;
		goto out;
	}
	*out=image;
	goto out;
invalid:
	result=-EINVAL;
out:
	if(context->created)jpeg_destroy_decompress(&context->decoder);
	free(context);
	return result;
}

static int jpeg_decode(
	const image_input*input,const image_limits*limits,bool animate,image_output*output
){
	inspected_image info={0};
	uint8_t*canvas=NULL;
	int result;
	(void)animate;
	result=jpeg_info(input,limits,&info);
	if(result)return result;
	jpeg_context*context=calloc(1,sizeof(*context));
	if(!context)return -ENOMEM;
	jpeg_error_setup(&context->decoder,&context->error);
	if(setjmp(context->error.jump)){
		result=jpeg_failure(context);
		goto out;
	}
	jpeg_CreateDecompress(&context->decoder,JPEG_LIB_VERSION,
		sizeof(context->decoder));
	context->created=true;
	context->decoder.mem->max_memory_to_use=
		(long)(limits->max_bytes>LONG_MAX?LONG_MAX:limits->max_bytes);
	jpeg_mem_src(&context->decoder,input->bytes,(unsigned long)input->size);
	if(jpeg_read_header(&context->decoder,TRUE)!=JPEG_HEADER_OK)goto invalid;
	context->decoder.out_color_space=JCS_EXT_RGBA;
	if(!jpeg_start_decompress(&context->decoder))goto invalid;
	if(context->decoder.output_width!=info.width||
		context->decoder.output_height!=info.height||
		context->decoder.output_components!=4)goto invalid;
	result=output->begin(output->opaque,&info,&canvas);
	if(result<0||!canvas){
		result=result<0?result:-EPROTO;
		goto out;
	}
	context->begun=true;
	while(context->decoder.output_scanline<context->decoder.output_height){
		JSAMPROW row=canvas+(size_t)context->decoder.output_scanline*
			context->decoder.output_width*4U;
		if(jpeg_read_scanlines(&context->decoder,&row,1)!=1)goto invalid;
	}
	jpeg_finish_decompress(&context->decoder);
	jpeg_destroy_decompress(&context->decoder);
	context->created=false;
	result=output->frame(output->opaque,canvas,0);
	if(result<0)goto out;
	result=output->commit(output->opaque);
	if(result<0)goto out;
	result=0;
	goto out;
invalid:
	result=-EINVAL;
out:
	if(context->created)jpeg_destroy_decompress(&context->decoder);
	if(context->begun&&result<0)output->abort(output->opaque);
	free(context);
	return result;
}

const image_backend image_backend_jpeg={
	.struct_size=sizeof(image_backend),
	.abi_major=IMAGE_PLUGIN_ABI_MAJOR,
	.abi_minor=IMAGE_PLUGIN_ABI_MINOR,
	.name="jpeg",
	.mime="image/jpeg",
	.extensions="jpg jpeg",
	.probe=jpeg_probe,
	.info=jpeg_info,
	.decode=jpeg_decode,
};

__attribute__((constructor)) static void image_jpeg_register(void){
	(void)image_backend_register(&image_backend_jpeg);
}
