/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Raster image formats through stb_image v2.30 (MIT or public domain,
 * vendored as libs/stb/stb_image.h at nothings/stb 013ac3be): PNG, JPEG
 * including progressive, BMP, GIF (first frame), TGA, PSD (composite) and
 * PNM. The decoded bitmap is fitted to the requested size.
 */

#include<gui/image.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include"image-pixels.h"

#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_NO_PIC
#define STBI_MAX_DIMENSIONS GUI_IMAGE_RASTER_MAX_DIMENSION
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#include"stb_image.h"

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
	if(!data||!length||length>INT_MAX)return false;
	return stbi_info_from_memory(data,(int)length,&width,&height,&channels)!=0;
}

int gui_image_decode_raster(const void*data,size_t length,uint32_t size,gui_image*image){
	int source_width,source_height,channels;
	uint32_t width,height;
	stbi_uc*rgba;
	if(!data||!length||!image){errno=EINVAL;return -1;}
	if(length>INT_MAX){errno=EFBIG;return -1;}
	if(!stbi_info_from_memory(data,(int)length,&source_width,&source_height,&channels)){
		errno=ENOTSUP;
		return -1;
	}
	if(source_width<=0||source_height<=0||
		(uint64_t)source_width*(uint64_t)source_height>GUI_IMAGE_RASTER_PIXEL_LIMIT){
		errno=EFBIG;
		return -1;
	}
	if(!(rgba=stbi_load_from_memory(data,(int)length,&source_width,&source_height,&channels,4))){
		errno=EINVAL;
		return -1;
	}
	/* A requested size bounds the longer side; 0 keeps the native size. */
	width=(uint32_t)source_width,height=(uint32_t)source_height;
	if(size){
		if(size>GUI_IMAGE_MAX_SIZE)size=GUI_IMAGE_MAX_SIZE;
		if(width>=height){
			height=(uint32_t)(((uint64_t)height*size+width/2U)/width);
			width=size;
		}else{
			width=(uint32_t)(((uint64_t)width*size+height/2U)/height);
			height=size;
		}
		if(!width)width=1;
		if(!height)height=1;
	}
	memset(image,0,sizeof(*image));
	image->width=width;
	image->height=height;
	image->stride=(size_t)width*4U;
	image->size=image->stride*height;
	if(!(image->pixels=malloc(image->size))){
		stbi_image_free(rgba);
		memset(image,0,sizeof(*image));
		errno=ENOMEM;
		return -1;
	}
	if(width==(uint32_t)source_width&&height==(uint32_t)source_height)
		gui_image_rgba_to_bgra(image->pixels,rgba,(size_t)width*height);
	else if(width<=(uint32_t)source_width&&height<=(uint32_t)source_height)
		gui_raster_shrink(rgba,(uint32_t)source_width,(uint32_t)source_height,image->pixels,width,height);
	else gui_raster_grow(rgba,(uint32_t)source_width,(uint32_t)source_height,image->pixels,width,height);
	stbi_image_free(rgba);
	return 0;
}
