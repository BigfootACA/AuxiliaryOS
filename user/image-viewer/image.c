/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-viewer-private.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>

int gui_image_viewer_image_allocate(
	gui_image_viewer_image*image,uint32_t width,uint32_t height,
	gui_image_viewer_format format
){
	size_t pixels,bytes;
	gui_color*buffer;
	if(!image||!width||!height||width>GUI_IMAGE_VIEWER_DIMENSION_MAX||
		height>GUI_IMAGE_VIEWER_DIMENSION_MAX){errno=EINVAL;return -1;}
	if(width>SIZE_MAX/height){errno=EOVERFLOW;return -1;}
	pixels=(size_t)width*height;
	if(pixels>GUI_IMAGE_VIEWER_PIXEL_MAX){errno=EFBIG;return -1;}
	if(pixels>SIZE_MAX/sizeof(*buffer)){errno=EOVERFLOW;return -1;}
	bytes=pixels*sizeof(*buffer);
	if(!(buffer=malloc(bytes)))return -1;
	*image=(gui_image_viewer_image){
		.pixels=buffer,
		.width=width,
		.height=height,
		.format=format,
	};
	return 0;
}

void gui_image_viewer_image_destroy(gui_image_viewer_image*image){
	if(!image)return;
	free(image->pixels);
	*image=(gui_image_viewer_image){0};
}

int gui_image_viewer_decode(
	const uint8_t*data,size_t length,gui_image_viewer_image*image
){
	gui_image_viewer_image decoded={0};
	int result;
	if(!image||(!data&&length)){errno=EINVAL;return -1;}
	if(length>GUI_IMAGE_VIEWER_FILE_MAX){errno=EFBIG;return -1;}
	if(length>=2&&data[0]=='B'&&data[1]=='M')
		result=image_viewer_decode_bmp(data,length,&decoded);
	else if(length>=2&&data[0]=='P'&&data[1]>='1'&&data[1]<='6')
		result=image_viewer_decode_pnm(data,length,&decoded);
	else{errno=ENOTSUP;return -1;}
	if(result<0){gui_image_viewer_image_destroy(&decoded);return -1;}
	gui_image_viewer_image_destroy(image);
	*image=decoded;
	return 0;
}

const char*gui_image_viewer_format_name(gui_image_viewer_format format){
	switch(format){
	case GUI_IMAGE_VIEWER_FORMAT_BMP:return "BMP";
	case GUI_IMAGE_VIEWER_FORMAT_PBM:return "PBM";
	case GUI_IMAGE_VIEWER_FORMAT_PGM:return "PGM";
	case GUI_IMAGE_VIEWER_FORMAT_PPM:return "PPM";
	case GUI_IMAGE_VIEWER_FORMAT_UNKNOWN:return "Unknown";
	}
	return "Unknown";
}
