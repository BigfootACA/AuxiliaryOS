
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<kernel/video/color.h>

int color_gen_pixel(color_format fmt,color color,void*buffer){
	return color_convert(1,1,FORMAT_ARGB8888,&color,fmt,buffer,NULL);
}

size_t color_format_bits(color_format format){
	switch(format){
		case FORMAT_1BIT:return 1;
		case FORMAT_RGB565:return 16;
		case FORMAT_BGR565:return 16;
		case FORMAT_RGBA5551:return 16;
		case FORMAT_BGRA5551:return 16;
		case FORMAT_ARGB1555:return 16;
		case FORMAT_ABGR1555:return 16;
		case FORMAT_RGBA5658:return 24;
		case FORMAT_BGRA5658:return 24;
		case FORMAT_ARGB8565:return 24;
		case FORMAT_ABGR8565:return 24;
		case FORMAT_RGB888:return 24;
		case FORMAT_BGR888:return 24;
		case FORMAT_ARGB8888:return 32;
		case FORMAT_ABGR8888:return 32;
		case FORMAT_BGRA8888:return 32;
		case FORMAT_RGBA8888:return 32;
		case FORMAT_ARGB2101010:return 32;
		case FORMAT_ABGR2101010:return 32;
		case FORMAT_RGBA1010102:return 32;
		case FORMAT_BGRA1010102:return 32;
		default:return 0;
	}
}

bool color_image_size(color_format format,size_t width,size_t height,size_t*size){
	size_t bits,pixels,total;
	if(unlikely(!size||!width||!height))return false;
	if(unlikely(!(bits=color_format_bits(format))))return false;
	if(unlikely(width>SIZE_MAX/height))return false;
	pixels=width*height;
	if(unlikely(pixels>SIZE_MAX/bits))return false;
	total=pixels*bits;
	*size=total/8+!!(total%8);
	return *size>0;
}
