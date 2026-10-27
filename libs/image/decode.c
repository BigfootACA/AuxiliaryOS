/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<image-decode.h>
#include<image-plugin.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include"../lvgl/src/libs/lodepng/lodepng.h"
#include"../lvgl/src/libs/tjpgd/tjpgd.h"

#define IMAGE_JPEG_WORKSPACE (32U*1024U)

typedef struct jpeg_source{
	const uint8_t*bytes;
	size_t size;
	size_t at;
	decoded_image image;
}jpeg_source;

typedef enum png_error{
	PNG_ALLOCATION_FAILURE=83,
}png_error;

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

static unsigned be16(const uint8_t*bytes){
	return (unsigned)bytes[0]<<8|bytes[1];
}

/* Validate fixed marker fields before the small upstream decoder accesses them. */
static int jpeg_validate(const uint8_t*bytes,size_t size){
	if(size<4||bytes[0]!=0xff||bytes[1]!=JPEG_MARKER_START)return EINVAL;
	unsigned components=0;
	size_t at=2;
	while(size-at>=4){
		if(bytes[at]!=0xff)return EINVAL;
		unsigned marker=bytes[at+1],length=be16(bytes+at+2);
		at+=4;
		if(length<2||(size_t)length-2>size-at)return EINVAL;
		length-=2;
		const uint8_t*segment=bytes+at;
		if(marker==JPEG_MARKER_EXTENDED||marker==JPEG_MARKER_PROGRESSIVE)return ENOTSUP;
		if(marker==JPEG_MARKER_BASELINE){
			if(length<6||segment[0]!=8)return EINVAL;
			components=segment[5];
			if((components!=1&&components!=3)||length!=6+components*3)return EINVAL;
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
			for(unsigned offset=0;offset<length;offset+=65)if(segment[offset]>3)return ENOTSUP;
		}else if(marker==JPEG_MARKER_SCAN){
			if(!components||length!=4+2*components||segment[0]!=components)return EINVAL;
			if(segment[length-3]||segment[length-2]!=63||segment[length-1])return ENOTSUP;
			return 0;
		}
		at+=length;
	}
	return EINVAL;
}

static bool dimensions(unsigned width,unsigned height,uint64_t limit){
	return width&&height&&width<=UINT16_MAX&&height<=UINT16_MAX&&
		(uint64_t)width*height<=limit;
}

static int png_decode(const void*bytes,size_t size,uint64_t limit,decoded_image*image){
	LodePNGState state;
	lodepng_state_init(&state);
	unsigned width=0,height=0,error=lodepng_inspect(&width,&height,&state,bytes,size);
	if(!error&&!dimensions(width,height,limit)){
		lodepng_state_cleanup(&state);
		return EINVAL;
	}
	uint8_t*pixels=NULL;
	if(!error){
		/* Raw PNG scanlines can contain 16-bit RGBA plus Adam7 row/filter overhead. */
		state.decoder.zlibsettings.max_output_size=(size_t)width*height*8+(size_t)height*8+1024;
		error=lodepng_decode(&pixels,&width,&height,&state,bytes,size);
	}
	lodepng_state_cleanup(&state);
	if(error){
		free(pixels);
		return error==PNG_ALLOCATION_FAILURE?ENOMEM:EINVAL;
	}
	if(!dimensions(width,height,limit)){
		free(pixels);
		return EINVAL;
	}
	*image=(decoded_image){pixels,width,height};
	return 0;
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
	if(rectangle->right>=source->image.width||rectangle->bottom>=source->image.height)return 0;
	const uint8_t*bgr=bitmap;
	for(unsigned y=rectangle->top;y<=rectangle->bottom;y++)for(unsigned x=rectangle->left;x<=rectangle->right;x++){
		uint8_t*pixel=source->image.pixels+((size_t)y*source->image.width+x)*4;
		/* This LVGL decoder emits BGR888 despite JD_FORMAT's RGB label. */
		pixel[0]=bgr[2];
		pixel[1]=bgr[1];
		pixel[2]=bgr[0];
		bgr+=3;
		pixel[3]=UINT8_MAX;
	}
	return 1;
}

static int jpeg_decode(const void*bytes,size_t size,uint64_t limit,decoded_image*image){
	int validation=jpeg_validate(bytes,size);
	if(validation)return validation;
	jpeg_source source={.bytes=bytes,.size=size};
	void*workspace=malloc(IMAGE_JPEG_WORKSPACE);
	if(!workspace)return ENOMEM;
	JDEC decoder;
	memzero(&decoder,sizeof(decoder));
	JRESULT result=jd_prepare(&decoder,jpeg_read,workspace,IMAGE_JPEG_WORKSPACE,&source);
	int error=EINVAL;
	if(result!=JDR_OK){
		if(result==JDR_MEM1||result==JDR_MEM2)error=ENOMEM;
		if(result==JDR_FMT2||result==JDR_FMT3)error=ENOTSUP;
		goto done;
	}
	if(!dimensions(decoder.width,decoder.height,limit))goto done;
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

static int png_probe(const image_input*input,const char*mime,const char*extension){
	static const uint8_t signature[]={0x89,'P','N','G','\r','\n',0x1a,'\n'};
	(void)mime,(void)extension;
	return input->size>=sizeof(signature)&&!memcmp(input->bytes,signature,sizeof(signature))?100:0;
}

static int jpeg_probe(const image_input*input,const char*mime,const char*extension){
	(void)mime,(void)extension;
	return input->size>=2&&input->bytes[0]==0xff&&input->bytes[1]==JPEG_MARKER_START?80:0;
}

static int png_info(
	const image_input*input,const image_limits*limits,inspected_image*out
){
	LodePNGState state;
	inspected_image image={0};
	lodepng_state_init(&state);
	unsigned error=lodepng_inspect(
		&image.width,&image.height,&state,input->bytes,input->size
	);
	if(!error){
		image.channels=lodepng_get_channels(&state.info_png.color);
		image.depth=lodepng_get_bpp(&state.info_png.color);
		image.interlaced=state.info_png.interlace_method!=0;
		image.alpha=lodepng_can_have_alpha(&state.info_png.color)!=0;
		image.frame_count=1;
	}
	lodepng_state_cleanup(&state);
	if(error)return error==PNG_ALLOCATION_FAILURE?ENOMEM:EINVAL;
	if(!dimensions(image.width,image.height,limits->max_pixels))return EINVAL;
	*out=image;
	return 0;
}

static int jpeg_info(
	const image_input*input,const image_limits*limits,inspected_image*out
){
	const uint8_t*data=input->bytes;
	inspected_image image={0};
	if(input->size<4||data[0]!=0xff||data[1]!=JPEG_MARKER_START)return EINVAL;
	size_t at=2;
	bool frame=false;
	while(input->size-at>=4){
		if(data[at]!=0xff)return EINVAL;
		unsigned marker=data[at+1],length=be16(data+at+2);
		at+=4;
		if(length<2||(size_t)length-2>input->size-at)return EINVAL;
		length-=2;
		if(marker==JPEG_MARKER_BASELINE||marker==JPEG_MARKER_EXTENDED||marker==JPEG_MARKER_PROGRESSIVE){
			if(length<6)return EINVAL;
			image.height=be16(data+at+1);
			image.width=be16(data+at+3);
			image.channels=data[at+5];
			if(!image.channels||image.channels>4||length!=6+3*image.channels)return EINVAL;
			image.depth=data[at]*image.channels;
			image.progressive=marker==JPEG_MARKER_PROGRESSIVE;
			image.frame_count=1;
			frame=true;
			break;
		}
		at+=length;
	}
	if(!frame||!dimensions(image.width,image.height,limits->max_pixels))return EINVAL;
	*out=image;
	return 0;
}

static int png_decode_backend(
	const image_input*input,const image_limits*limits,bool animate,image_output*output
){
	inspected_image info={0};
	decoded_image image={0};
	uint8_t*canvas=NULL;
	(void)animate;
	int error=png_info(input,limits,&info);
	if(error)return -error;
	error=png_decode(input->bytes,input->size,limits->max_pixels,&image);
	if(error)return -error;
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

static int jpeg_decode_backend(
	const image_input*input,const image_limits*limits,bool animate,image_output*output
){
	inspected_image info={0};
	decoded_image image={0};
	uint8_t*canvas=NULL;
	(void)animate;
	int error=jpeg_info(input,limits,&info);
	if(error)return -error;
	error=jpeg_decode(input->bytes,input->size,limits->max_pixels,&image);
	if(error)return -error;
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

const image_backend image_backend_legacy_png={
	.struct_size=sizeof(image_backend),
	.abi_major=IMAGE_PLUGIN_ABI_MAJOR,
	.abi_minor=IMAGE_PLUGIN_ABI_MINOR,
	.name="png",
	.mime="image/png",
	.extensions="png",
	.probe=png_probe,
	.info=png_info,
	.decode=png_decode_backend,
};

const image_backend image_backend_legacy_jpeg={
	.struct_size=sizeof(image_backend),
	.abi_major=IMAGE_PLUGIN_ABI_MAJOR,
	.abi_minor=IMAGE_PLUGIN_ABI_MINOR,
	.name="jpeg",
	.mime="image/jpeg",
	.extensions="jpg jpeg",
	.probe=jpeg_probe,
	.info=jpeg_info,
	.decode=jpeg_decode_backend,
};

__attribute__((constructor)) static void image_legacy_register(void){
	(void)image_backend_register(&image_backend_legacy_png);
	(void)image_backend_register(&image_backend_legacy_jpeg);
}
