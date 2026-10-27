/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Raster formats claimed by libs/image use its bounded decoders. stb_image
 * v2.30 (MIT or public domain, vendored as libs/stb/stb_image.h at
 * nothings/stb 013ac3be) remains the fallback for BMP, GIF, TGA, PSD and PNM.
 * The decoded bitmap is fitted to the requested size.
 */

#include<gui/image.h>
#include<image-decode.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<pthread.h>
#include"image-pixels.h"
#include"image-raster.h"

#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_NO_PIC
#define STBI_NO_THREAD_LOCALS
#define STBI_MAX_DIMENSIONS GUI_IMAGE_RASTER_MAX_DIMENSION
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#include"stb_image.h"

/* The loader does not provide compiler TLS; serialize stb's global state. */
static pthread_mutex_t stbi_lock=PTHREAD_MUTEX_INITIALIZER;

static int raster_info(const void*data,int length,int*width,int*height,int*channels){
	pthread_mutex_lock(&stbi_lock);
	int result=stbi_info_from_memory(data,length,width,height,channels);
	pthread_mutex_unlock(&stbi_lock);
	return result;
}

static stbi_uc*raster_load(const void*data,int length,int*width,int*height,int*channels){
	pthread_mutex_lock(&stbi_lock);
	stbi_uc*result=stbi_load_from_memory(data,length,width,height,channels,4);
	pthread_mutex_unlock(&stbi_lock);
	return result;
}

/* Straight-alpha RGBA source, accumulated premultiplied so edges keep their colour. */
typedef struct gui_raster_sum{
	uint64_t red,green,blue,alpha,count;
}gui_raster_sum;

static void gui_raster_add(gui_raster_sum*sum,const uint8_t*pixel,uint64_t weight){
	uint64_t alpha=pixel[3]*weight;
	sum->red+=pixel[0]*alpha;
	sum->green+=pixel[1]*alpha;
	sum->blue+=pixel[2]*alpha;
	sum->alpha+=alpha;
	sum->count+=weight;
}

/* Store as the toolkit's ARGB8888 word (B,G,R,A in memory), straight alpha. */
static uint32_t gui_raster_store(const gui_raster_sum*sum){
	uint32_t red=0,green=0,blue=0,alpha=0;
	if(sum->count)alpha=(uint32_t)((sum->alpha+sum->count/2U)/sum->count);
	if(sum->alpha){
		red=(uint32_t)((sum->red+sum->alpha/2U)/sum->alpha);
		green=(uint32_t)((sum->green+sum->alpha/2U)/sum->alpha);
		blue=(uint32_t)((sum->blue+sum->alpha/2U)/sum->alpha);
	}
	return alpha<<24|red<<16|green<<8|blue;
}

/* Box filter: every source pixel overlapping the destination pixel counts once. */
static void gui_raster_shrink(
	const uint8_t*source,uint32_t source_width,uint32_t source_height,
	uint32_t*target,uint32_t width,uint32_t height
){
	for(uint32_t y=0;y<height;y++){
		uint32_t top=(uint32_t)((uint64_t)y*source_height/height);
		uint32_t bottom=(uint32_t)(((uint64_t)y+1U)*source_height/height);
		if(bottom<=top)bottom=top+1U;
		for(uint32_t x=0;x<width;x++){
			uint32_t left=(uint32_t)((uint64_t)x*source_width/width);
			uint32_t right=(uint32_t)(((uint64_t)x+1U)*source_width/width);
			gui_raster_sum sum={0};
			if(right<=left)right=left+1U;
			for(uint32_t sy=top;sy<bottom;sy++)for(uint32_t sx=left;sx<right;sx++)
				gui_raster_add(&sum,source+((size_t)sy*source_width+sx)*4U,1U);
			target[(size_t)y*width+x]=gui_raster_store(&sum);
		}
	}
}

/* Bilinear in 8-bit fixed point for enlargement. */
static void gui_raster_grow(
	const uint8_t*source,uint32_t source_width,uint32_t source_height,
	uint32_t*target,uint32_t width,uint32_t height
){
	for(uint32_t y=0;y<height;y++){
		uint64_t fy=((uint64_t)y*2U+1U)*source_height*128U/height;
		uint32_t y0=fy>=128U?(uint32_t)((fy-128U)>>8):0U;
		uint32_t wy=fy>=128U?(uint32_t)((fy-128U)&0xffU):0U;
		uint32_t y1=y0+1U<source_height?y0+1U:y0;
		for(uint32_t x=0;x<width;x++){
			uint64_t fx=((uint64_t)x*2U+1U)*source_width*128U/width;
			uint32_t x0=fx>=128U?(uint32_t)((fx-128U)>>8):0U;
			uint32_t wx=fx>=128U?(uint32_t)((fx-128U)&0xffU):0U;
			uint32_t x1=x0+1U<source_width?x0+1U:x0;
			gui_raster_sum sum={0};
			gui_raster_add(&sum,source+((size_t)y0*source_width+x0)*4U,(256U-wx)*(256U-wy));
			gui_raster_add(&sum,source+((size_t)y0*source_width+x1)*4U,wx*(256U-wy));
			gui_raster_add(&sum,source+((size_t)y1*source_width+x0)*4U,(256U-wx)*wy);
			gui_raster_add(&sum,source+((size_t)y1*source_width+x1)*4U,wx*wy);
			target[(size_t)y*width+x]=gui_raster_store(&sum);
		}
	}
}

bool gui_image_raster_supported(const void*data,size_t length){
	int width,height,channels;
	if(!data||!length||length>IMAGE_INPUT_LIMIT||length>INT_MAX)return false;
	return raster_info(data,(int)length,&width,&height,&channels)!=0;
}

static void gui_raster_dimensions(
	uint32_t source_width,uint32_t source_height,uint32_t size,
	uint32_t*width,uint32_t*height
){
	uint32_t fit_width,fit_height;
	/* A requested size bounds the longer side; 0 keeps the native size. */
	fit_width=source_width,fit_height=source_height;
	if(size){
		if(size>GUI_IMAGE_MAX_SIZE)size=GUI_IMAGE_MAX_SIZE;
		if(fit_width>=fit_height){
			fit_height=(uint32_t)(((uint64_t)fit_height*size+fit_width/2U)/fit_width);
			fit_width=size;
		}else{
			fit_width=(uint32_t)(((uint64_t)fit_width*size+fit_height/2U)/fit_height);
			fit_height=size;
		}
		if(!fit_width)fit_width=1;
		if(!fit_height)fit_height=1;
	}
	*width=fit_width;
	*height=fit_height;
}

static void gui_raster_convert(
	const uint8_t*rgba,uint32_t source_width,uint32_t source_height,
	uint32_t*target,uint32_t width,uint32_t height
){
	if(width==source_width&&height==source_height)
		gui_image_rgba_to_bgra(target,rgba,(size_t)width*height);
	else if(width<=source_width&&height<=source_height)
		gui_raster_shrink(rgba,source_width,source_height,target,width,height);
	else gui_raster_grow(rgba,source_width,source_height,target,width,height);
}

static int gui_raster_image(
	const uint8_t*rgba,uint32_t source_width,uint32_t source_height,
	uint32_t size,gui_image*image
){
	uint32_t width,height;
	gui_raster_dimensions(source_width,source_height,size,&width,&height);
	memset(image,0,sizeof(*image));
	image->width=width;
	image->height=height;
	image->stride=(size_t)width*4U;
	image->size=image->stride*height;
	if(!(image->pixels=malloc(image->size))){
		memset(image,0,sizeof(*image));
		return -ENOMEM;
	}
	gui_raster_convert(rgba,source_width,source_height,image->pixels,width,height);
	return 0;
}

static int gui_raster_animation(
	const decoded_animation*decoded,uint32_t size,gui_image_animation*image
){
	uint32_t width,height;
	size_t source_frame;
	if(!decoded->width||!decoded->height||!decoded->stride||!decoded->frame_count||
		!decoded->frames||!decoded->pixels||decoded->frame_count>IMAGE_FRAME_LIMIT)return -EPROTO;
	if((uint64_t)decoded->stride*decoded->height>SIZE_MAX)return -EFBIG;
	source_frame=(size_t)decoded->stride*decoded->height;
	if((uint64_t)source_frame*decoded->frame_count!=decoded->bytes)return -EPROTO;
	gui_raster_dimensions(decoded->width,decoded->height,size,&width,&height);
	size_t frame=(size_t)width*4U*height,total;
	if(!frame||(uint64_t)frame*decoded->frame_count>IMAGE_OUTPUT_LIMIT||
		(uint64_t)frame*decoded->frame_count>SIZE_MAX)return -EFBIG;
	total=frame*decoded->frame_count;
	uint8_t*pixels=malloc(total);
	image_frame*frames=calloc(decoded->frame_count,sizeof(*frames));
	if(!pixels||!frames){
		free(pixels);
		free(frames);
		return -ENOMEM;
	}
	for(uint32_t index=0;index<decoded->frame_count;index++){
		if(decoded->frames[index].offset!=(uint64_t)source_frame*index){
			free(frames);
			free(pixels);
			return -EPROTO;
		}
		gui_raster_convert(
			decoded->pixels+decoded->frames[index].offset,
			decoded->width,decoded->height,(uint32_t*)(pixels+frame*index),width,height
		);
		frames[index]=(image_frame){(uint32_t)(frame*index),decoded->frames[index].delay_ms};
	}
	*image=(gui_image_animation){
		.width=width,
		.height=height,
		.stride=(size_t)width*4U,
		.pixels=(uint32_t*)pixels,
		.size=total,
		.frame_count=decoded->frame_count,
		.loop_count=decoded->loop_count,
		.duration_ms=decoded->duration_ms,
		.frames=frames,
	};
	return 0;
}

static int gui_raster_static_animation(gui_image*decoded,gui_image_animation*image){
	image_frame*frames=calloc(1,sizeof(*frames));
	if(!frames)return -ENOMEM;
	*image=(gui_image_animation){
		.width=decoded->width,
		.height=decoded->height,
		.stride=decoded->stride,
		.pixels=decoded->pixels,
		.size=decoded->size,
		.frame_count=1,
		.frames=frames,
	};
	decoded->pixels=NULL;
	decoded->size=0;
	return 0;
}

int gui_image_decode_raster(const void*data,size_t length,uint32_t size,gui_image*image){
	image_probe_result probe;
	image_limits limits=image_limits_default();
	decoded_animation animation={0};
	int source_width,source_height,channels;
	stbi_uc*rgba;
	if(!data||!length||!image){errno=EINVAL;return -1;}
	if(length>IMAGE_INPUT_LIMIT||length>INT_MAX){errno=EFBIG;return -1;}
	if(image_probe(data,length,NULL,NULL,&probe)==0){
		int error=image_decode_auto(data,length,NULL,NULL,false,&limits,&animation);
		if(!error){
			if(!animation.frame_count||!animation.frames){
				image_decode_animation_release(&animation);
				errno=EPROTO;
				return -1;
			}
			error=gui_raster_image(
				animation.pixels+animation.frames[0].offset,
				animation.width,animation.height,size,image
			);
			image_decode_animation_release(&animation);
			if(error<0){errno=-error;return -1;}
			return 0;
		}
		/* Keep the old fallback for progressive JPEG until its new decoder lands. */
		if(error!=ENOTSUP){
			errno=error;
			return -1;
		}
	}
	if(!raster_info(data,(int)length,&source_width,&source_height,&channels)){
		errno=ENOTSUP;
		return -1;
	}
	if(source_width<=0||source_height<=0||
		(uint64_t)source_width*(uint64_t)source_height>GUI_IMAGE_RASTER_PIXEL_LIMIT){
		errno=EFBIG;
		return -1;
	}
	if(!(rgba=raster_load(data,(int)length,&source_width,&source_height,&channels))){
		errno=EINVAL;
		return -1;
	}
	int error=gui_raster_image(
		rgba,(uint32_t)source_width,(uint32_t)source_height,size,image
	);
	stbi_image_free(rgba);
	if(error<0){errno=-error;return -1;}
	return 0;
}

int gui_image_decode_raster_animation(
	const void*data,size_t length,uint32_t size,bool animate,gui_image_animation*image
){
	image_probe_result probe;
	image_limits limits=image_limits_default();
	decoded_animation animation={0};
	gui_image decoded={0};
	int source_width,source_height,channels,error;
	stbi_uc*rgba;
	if(!data||!length||!image){errno=EINVAL;return -1;}
	if(length>IMAGE_INPUT_LIMIT||length>INT_MAX){errno=EFBIG;return -1;}
	memset(image,0,sizeof(*image));
	if(image_probe(data,length,NULL,NULL,&probe)==0){
		error=image_decode_auto(data,length,NULL,NULL,animate,&limits,&animation);
		if(!error){
			error=gui_raster_animation(&animation,size,image);
			image_decode_animation_release(&animation);
			if(!error)return 0;
			errno=-error;
			return -1;
		}
		if(error!=ENOTSUP){errno=error;return -1;}
	}
	if(!raster_info(data,(int)length,&source_width,&source_height,&channels)){
		errno=ENOTSUP;
		return -1;
	}
	if(source_width<=0||source_height<=0||
		(uint64_t)source_width*(uint64_t)source_height>GUI_IMAGE_RASTER_PIXEL_LIMIT){
		errno=EFBIG;
		return -1;
	}
	if(!(rgba=raster_load(data,(int)length,&source_width,&source_height,&channels))){
		errno=EINVAL;
		return -1;
	}
	error=gui_raster_image(rgba,(uint32_t)source_width,(uint32_t)source_height,size,&decoded);
	stbi_image_free(rgba);
	if(error<0){errno=-error;return -1;}
	error=gui_raster_static_animation(&decoded,image);
	gui_image_destroy(&decoded);
	if(error){free(image->frames);free(image->pixels);memset(image,0,sizeof(*image));errno=-error;return -1;}
	return 0;
}
