/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-viewer-private.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<lodepng.h>

static const uint8_t png_signature[]={
	0x89,'P','N','G','\r','\n',0x1a,'\n',
};

static uint32_t png_be32(const uint8_t*value){
	return (uint32_t)value[0]<<24|(uint32_t)value[1]<<16|
		(uint32_t)value[2]<<8|value[3];
}

static int png_dimensions(
	const uint8_t*data,size_t length,uint32_t*width,uint32_t*height
){
	if(length<33||memcmp(data,png_signature,sizeof(png_signature))||
		png_be32(data+8)!=13||memcmp(data+12,"IHDR",4)){
		errno=EILSEQ;
		return -1;
	}
	*width=png_be32(data+16),*height=png_be32(data+20);
	if(!*width||!*height){errno=EILSEQ;return -1;}
	if(*width>GUI_IMAGE_VIEWER_DIMENSION_MAX||
		*height>GUI_IMAGE_VIEWER_DIMENSION_MAX||
		(uint64_t)(*width)*(*height)>GUI_IMAGE_VIEWER_PIXEL_MAX){
		errno=EFBIG;
		return -1;
	}
	return 0;
}

int image_viewer_decode_png(
	const uint8_t*data,size_t length,gui_image_viewer_image*image
){
	unsigned char*pixels=NULL;
	unsigned decoded_width=0,decoded_height=0;
	gui_image_viewer_image decoded={0};
	uint32_t width,height;
	size_t count;
	unsigned error;
	if(!data||!image){errno=EINVAL;return -1;}
	if(png_dimensions(data,length,&width,&height)<0)return -1;
	error=lodepng_decode32(&pixels,&decoded_width,&decoded_height,data,length);
	if(error){
		free(pixels);
		errno=error==83?ENOMEM:EILSEQ;
		return -1;
	}
	if(decoded_width!=width||decoded_height!=height){
		free(pixels);
		errno=EILSEQ;
		return -1;
	}
	if(gui_image_viewer_image_allocate(
		&decoded,width,height,GUI_IMAGE_VIEWER_FORMAT_PNG
	)<0){free(pixels);return -1;}
	count=(size_t)width*height;
	for(size_t index=0;index<count;index++)decoded.pixels[index]=GUI_COLOR(
		pixels[index*4U],pixels[index*4U+1U],pixels[index*4U+2U],pixels[index*4U+3U]
	);
	free(pixels);
	*image=decoded;
	return 0;
}
