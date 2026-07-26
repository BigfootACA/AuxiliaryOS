
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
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
