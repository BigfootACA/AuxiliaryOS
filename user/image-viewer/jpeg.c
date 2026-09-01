/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-viewer-private.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<tjpgd.h>

#define JPEG_WORK_BUFFER_SIZE 4096U

typedef struct jpeg_reader jpeg_reader;

struct jpeg_reader{
	const uint8_t*data;
	size_t length;
	size_t offset;
	gui_image_viewer_image*image;
};

static size_t jpeg_input(JDEC*decoder,uint8_t*buffer,size_t length){
	jpeg_reader*reader=decoder->device;
	size_t available;
	if(!reader||reader->offset>reader->length)return 0;
	available=reader->length-reader->offset;
	if(length>available)length=available;
	if(buffer&&length)memcpy(buffer,reader->data+reader->offset,length);
	reader->offset+=length;
	return length;
}

static int jpeg_output(JDEC*decoder,void*bitmap,JRECT*rect){
	jpeg_reader*reader=decoder->device;
	const uint8_t*source=bitmap;
	uint32_t width,height;
	if(!reader||!reader->image||!source||rect->right<rect->left||
		rect->bottom<rect->top||rect->right>=reader->image->width||
		rect->bottom>=reader->image->height)return 0;
	width=(uint32_t)rect->right-rect->left+1U;
	height=(uint32_t)rect->bottom-rect->top+1U;
	for(uint32_t y=0;y<height;y++)for(uint32_t x=0;x<width;x++){
		size_t input=((size_t)y*width+x)*3U;
		size_t output=(size_t)(rect->top+y)*reader->image->width+rect->left+x;
		reader->image->pixels[output]=GUI_COLOR(
			source[input+2],source[input+1],source[input],255
		);
	}
	return 1;
}

static int jpeg_error(JRESULT result){
	switch(result){
	case JDR_MEM1:errno=ENOMEM;break;
	case JDR_MEM2:case JDR_FMT2:case JDR_FMT3:errno=ENOTSUP;break;
	case JDR_PAR:errno=EINVAL;break;
	default:errno=EILSEQ;break;
	}
	return -1;
}

int image_viewer_decode_jpeg(
	const uint8_t*data,size_t length,gui_image_viewer_image*image
){
	uint8_t*work;
	jpeg_reader reader={.data=data,.length=length,.image=image};
	JDEC decoder;
	JRESULT result;
	if(!data||!image){errno=EINVAL;return -1;}
	if(length<2||data[0]!=0xff||data[1]!=0xd8){errno=EILSEQ;return -1;}
	if(!(work=malloc(JPEG_WORK_BUFFER_SIZE)))return -1;
	result=jd_prepare(&decoder,jpeg_input,work,JPEG_WORK_BUFFER_SIZE,&reader);
	if(result!=JDR_OK){free(work);return jpeg_error(result);}
	if(!decoder.width||!decoder.height){free(work);errno=EILSEQ;return -1;}
	if(decoder.width>GUI_IMAGE_VIEWER_DIMENSION_MAX||
		decoder.height>GUI_IMAGE_VIEWER_DIMENSION_MAX||
		(uint64_t)decoder.width*decoder.height>GUI_IMAGE_VIEWER_PIXEL_MAX){
		free(work);
		errno=EFBIG;
		return -1;
	}
	if(gui_image_viewer_image_allocate(
		image,decoder.width,decoder.height,GUI_IMAGE_VIEWER_FORMAT_JPEG
	)<0){free(work);return -1;}
	result=jd_decomp(&decoder,jpeg_output,0);
	free(work);
	if(result!=JDR_OK){gui_image_viewer_image_destroy(image);return jpeg_error(result);}
	return 0;
}
