/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<image-decode.h>
#include<image-plugin.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>

#ifdef IMAGE_KERNEL
#include<limits.h>
#include<tjpgd.h>

#define IMAGE_JPEG_WORKSPACE (32U*1024U)

typedef struct jpeg_source{
	const uint8_t*bytes;
	size_t size;
	size_t at;
	decoded_image image;
}jpeg_source;

typedef enum jpeg_marker{
	JPEG_MARKER_START=0xd8,
	JPEG_MARKER_BASELINE=0xc0,
	JPEG_MARKER_EXTENDED=0xc1,
	JPEG_MARKER_PROGRESSIVE=0xc2,
	JPEG_MARKER_HUFFMAN=0xc4,
	JPEG_MARKER_QUANTIZATION=0xdb,
	JPEG_MARKER_RESTART_INTERVAL=0xdd,
	JPEG_MARKER_SCAN=0xda,
}jpeg_marker;

static unsigned jpeg_be16(const uint8_t*bytes){
	return (unsigned)bytes[0]<<8|bytes[1];
}

/* Validate fixed marker fields before the small decoder accesses them. */
static int jpeg_validate(const uint8_t*bytes,size_t size){
	if(size<4||bytes[0]!=0xff||bytes[1]!=JPEG_MARKER_START)return EINVAL;
	unsigned components=0;
	size_t at=2;
	bool frame=false;
	while(size-at>=4){
		if(bytes[at]!=0xff)return EINVAL;
		unsigned marker=bytes[at+1],length=jpeg_be16(bytes+at+2);
		at+=4;
		if(length<2||(size_t)length-2>size-at)return EINVAL;
		length-=2;
		const uint8_t*segment=bytes+at;
		if(marker==JPEG_MARKER_EXTENDED||marker==JPEG_MARKER_PROGRESSIVE)return ENOTSUP;
		if(marker==JPEG_MARKER_BASELINE){
			if(length<6||segment[0]!=8)return EINVAL;
			components=segment[5];
			if((components!=1&&components!=3)||length!=6+components*3)return EINVAL;
			if(frame)return EINVAL;
			frame=true;
		}else if(marker==JPEG_MARKER_RESTART_INTERVAL){
			if(length!=2)return EINVAL;
		}else if(marker==JPEG_MARKER_HUFFMAN){
			size_t offset=0;
			while(offset<length){
				if(length-offset<17)return EINVAL;
				unsigned total=0;
				int slots=1;
				for(unsigned i=1;i<=16;i++){
					unsigned count=segment[offset+i];
					total+=count;
					slots=slots*2-count;
					if(slots<0)return EINVAL;
				}
				if(!total||total>256||total>length-offset-17)return EINVAL;
				offset+=17+total;
			}
		}else if(marker==JPEG_MARKER_QUANTIZATION){
			if(!length||length%65)return EINVAL;
			for(unsigned offset=0;offset<length;offset+=65)
				if(segment[offset]>3)return ENOTSUP;
		}else if(marker==JPEG_MARKER_SCAN){
			if(!frame||!components||length!=4+2*components||
				segment[0]!=components)return EINVAL;
			if(segment[length-3]||segment[length-2]!=63||segment[length-1])return ENOTSUP;
			return 0;
		}
		at+=length;
	}
	return EINVAL;
}

static bool jpeg_dimensions(unsigned width,unsigned height,uint64_t limit){
	return width&&height&&width<=UINT16_MAX&&height<=UINT16_MAX&&
		(uint64_t)width*height<=limit;
}

static size_t jpeg_read(JDEC*decoder,uint8_t*buffer,size_t size){
	jpeg_source*source=decoder->device;
	if(size>source->size-source->at)size=source->size-source->at;
	if(buffer)memcpy(buffer,source->bytes+source->at,size);
	source->at+=size;
	return size;
}

static int jpeg_write(JDEC*decoder,void*bitmap,JRECT*rectangle){
	jpeg_source*source=decoder->device;
	if(rectangle->right>=source->image.width||rectangle->bottom>=source->image.height)
		return 0;
	const uint8_t*bgr=bitmap;
	for(unsigned y=rectangle->top;y<=rectangle->bottom;y++)
		for(unsigned x=rectangle->left;x<=rectangle->right;x++){
			uint8_t*pixel=source->image.pixels+
				((size_t)y*source->image.width+x)*4;
			/* This decoder emits BGR888 despite JD_FORMAT's RGB label. */
			pixel[0]=bgr[2];
			pixel[1]=bgr[1];
			pixel[2]=bgr[0];
			bgr+=3;
			pixel[3]=UINT8_MAX;
		}
	return 1;
}

static int jpeg_decode_image(
	const void*bytes,size_t size,uint64_t limit,decoded_image*image
){
	int validation=jpeg_validate(bytes,size);
	if(validation)return validation;
	jpeg_source source={.bytes=bytes,.size=size};
	void*workspace=malloc(IMAGE_JPEG_WORKSPACE);
	if(!workspace)return ENOMEM;
	JDEC decoder;
	memzero(&decoder,sizeof(decoder));
	JRESULT result=jd_prepare(
		&decoder,jpeg_read,workspace,IMAGE_JPEG_WORKSPACE,&source
	);
	int error=EINVAL;
	if(result!=JDR_OK){
		if(result==JDR_MEM1||result==JDR_MEM2)error=ENOMEM;
		if(result==JDR_FMT2||result==JDR_FMT3)error=ENOTSUP;
		goto done;
	}
	if(!jpeg_dimensions(decoder.width,decoder.height,limit))goto done;
	source.image.width=decoder.width;
	source.image.height=decoder.height;
	source.image.pixels=malloc((size_t)decoder.width*decoder.height*4);
	if(!source.image.pixels){
		error=ENOMEM;
		goto done;
	}
	result=jd_decomp(&decoder,jpeg_write,0);
	if(result==JDR_OK){
		*image=source.image;
		source.image.pixels=NULL;
		error=0;
	}else if(result==JDR_MEM1||result==JDR_MEM2)error=ENOMEM;
	else if(result==JDR_FMT2||result==JDR_FMT3)error=ENOTSUP;
done:
	free(source.image.pixels);
	free(workspace);
	return error;
}

static int jpeg_probe(const image_input*input,const char*mime,const char*extension){
	(void)mime,(void)extension;
	return input->size>=2&&input->bytes[0]==0xff&&
		input->bytes[1]==JPEG_MARKER_START?80:0;
}

static int jpeg_info(
	const image_input*input,const image_limits*limits,inspected_image*out
){
	const uint8_t*data=input->bytes;
	inspected_image image={0};
	if(input->size<4||data[0]!=0xff||data[1]!=JPEG_MARKER_START)return EINVAL;
	size_t at=2;
	unsigned frame=0;
	while(input->size-at>=4){
		if(data[at]!=0xff)return EINVAL;
		unsigned marker=data[at+1],length=jpeg_be16(data+at+2);
		at+=4;
		if(length<2||(size_t)length-2>input->size-at)return EINVAL;
		length-=2;
		if(marker==JPEG_MARKER_BASELINE||marker==JPEG_MARKER_EXTENDED||
			marker==JPEG_MARKER_PROGRESSIVE){
			if(length<6||frame++)return EINVAL;
			image.height=jpeg_be16(data+at+1);
			image.width=jpeg_be16(data+at+3);
			image.channels=data[at+5];
			if(!image.channels||image.channels>4||
				length!=6+3*image.channels)return EINVAL;
			image.depth=data[at]*image.channels;
			image.progressive=marker==JPEG_MARKER_PROGRESSIVE;
			break;
		}
		at+=length;
	}
	if(!frame||!jpeg_dimensions(image.width,image.height,limits->max_pixels))
		return EINVAL;
	image.frame_count=1;
	*out=image;
	return 0;
}

static int jpeg_decode(
	const image_input*input,const image_limits*limits,bool animate,image_output*output
){
	inspected_image info={0};
	decoded_image image={0};
	uint8_t*canvas=NULL;
	(void)animate;
	int error=jpeg_info(input,limits,&info);
	if(error)return -error;
	error=jpeg_decode_image(input->bytes,input->size,limits->max_pixels,&image);
	if(error)return -error;
	if(image.width!=info.width||image.height!=info.height){
		free(image.pixels);
		return -EINVAL;
	}
	error=output->begin(output->opaque,&info,&canvas);
	if(error<0||!canvas)goto abort;
	memcpy(canvas,image.pixels,(size_t)info.width*4U*info.height);
	error=output->frame(output->opaque,canvas,0);
	if(error<0)goto abort;
	error=output->commit(output->opaque);
	if(error<0)goto abort;
	free(image.pixels);
	return 0;
abort:
	output->abort(output->opaque);
	free(image.pixels);
	return error<0?error:-EPROTO;
}

#else
#include<limits.h>
#include<setjmp.h>
#include<stdio.h>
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
	volatile int result=0;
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
#endif

const image_backend image_backend_jpeg={
	.struct_size=sizeof(image_backend),
	.abi_major=IMAGE_PLUGIN_ABI_MAJOR,
	.abi_minor=IMAGE_PLUGIN_ABI_MINOR,
	.encoding=IMAGE_ENCODING_JPEG,
	.name="jpeg",
	.mime="image/jpeg",
	.extensions="jpg jpeg",
	.probe=jpeg_probe,
	.info=jpeg_info,
	.decode=jpeg_decode,
};

REGISTER_IMAGE_BACKEND(image_backend_jpeg);
