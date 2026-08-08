/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Generic damage-bounded software display compositor.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/driver.h>
#include<kernel/spinlock.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>
#include<kernel/driver/display.h>

#define COMPOSITOR_CHUNK_PIXELS 64

static bool compositor_format_has_alpha(color_format format){
	switch(format){
		case FORMAT_RGBA5551:
		case FORMAT_BGRA5551:
		case FORMAT_ARGB1555:
		case FORMAT_ABGR1555:
		case FORMAT_RGBA5658:
		case FORMAT_BGRA5658:
		case FORMAT_ARGB8565:
		case FORMAT_ABGR8565:
		case FORMAT_ARGB8888:
		case FORMAT_ABGR8888:
		case FORMAT_BGRA8888:
		case FORMAT_RGBA8888:
		case FORMAT_ARGB2101010:
		case FORMAT_ABGR2101010:
		case FORMAT_RGBA1010102:
		case FORMAT_BGRA1010102:
			return true;
		default:return false;
	}
}

static bool compositor_axis_clip(
	int64_t position,uint64_t source_limit,
	uint64_t output_limit,uint64_t dirty_start,uint64_t dirty_end,
	uint64_t*source_start,uint64_t*dest_start,uint64_t*length
){
	uint64_t source=0,dest=0,span,first,last,offset;
	if(unlikely(!source_limit||!output_limit||dirty_start>=dirty_end))return false;
	if(position>=0){
		dest=(uint64_t)position;
		if(dest>=output_limit)return false;
	}else{
		source=(uint64_t)(-(position+1))+1;
		if(source>=source_limit)return false;
	}
	span=MIN(source_limit-source,output_limit-dest);
	first=MAX(dest,dirty_start);
	last=MIN(dest+span,dirty_end);
	if(first>=last)return false;
	offset=first-dest;
	if(source_start)*source_start=source+offset;
	if(dest_start)*dest_start=first;
	if(length)*length=last-first;
	return true;
}

static int compositor_clear(screen*output,const area*dirty){
	size_t bytes=color_format_bytes(output->format);
	uint8_t pixel[4];
	color black=color_gen_argb(255,0,0,0);
	if(unlikely(!bytes||bytes>sizeof(pixel)))RET(ENOTSUP);
	CHKRET(color_gen_pixel(output->format,black,pixel));
	for(uint64_t y=dirty->s.y;y<dirty->d.y;y++){
		uint8_t*dest=(uint8_t*)output->buffer+y*output->stride+dirty->s.x*bytes;
		for(uint64_t x=dirty->s.x;x<dirty->d.x;x++,dest+=bytes)
			memcpy(dest,pixel,bytes);
	}
	RET(0);
}

static uint8_t compositor_blend_channel(uint8_t source,uint8_t dest,uint16_t alpha){
	return (uint8_t)(((uint32_t)source*alpha+
	                 (uint32_t)dest*(255-alpha)+127)/255);
}

static int compositor_blend_layer(
	screen*output,const display_layer_view*layer,const area*dirty
){
	color source[COMPOSITOR_CHUNK_PIXELS],dest[COMPOSITOR_CHUNK_PIXELS];
	uint64_t source_x,source_y,dest_x,dest_y,width,height;
	size_t source_bytes,output_bytes,required;
	bool has_alpha;
	if(!layer->info.state.visible||!layer->info.state.opacity)RET(0);
	if(unlikely(!layer->buffer||
	   screen_required_size(
		layer->info.width,layer->info.height,layer->info.stride,
		layer->info.format,&required
	   )!=0||required>layer->info.buffer_size))RET(EINVAL);
	if(!compositor_axis_clip(
	   layer->info.state.x,layer->info.width,output->width,
	   dirty->s.x,dirty->d.x,&source_x,&dest_x,&width
	)||!compositor_axis_clip(
	   layer->info.state.y,layer->info.height,output->height,
	   dirty->s.y,dirty->d.y,&source_y,&dest_y,&height
	))RET(0);
	source_bytes=color_format_bytes(layer->info.format);
	output_bytes=color_format_bytes(output->format);
	if(unlikely(!source_bytes||!output_bytes))RET(ENOTSUP);
	has_alpha=!layer->info.state.opaque&&
		compositor_format_has_alpha(layer->info.format);
	for(uint64_t row=0;row<height;row++){
		const uint8_t*source_row=(const uint8_t*)layer->buffer+
			(source_y+row)*layer->info.stride+source_x*source_bytes;
		uint8_t*dest_row=(uint8_t*)output->buffer+
			(dest_y+row)*output->stride+dest_x*output_bytes;
		for(uint64_t column=0;column<width;column+=COMPOSITOR_CHUNK_PIXELS){
			size_t count=(size_t)MIN(
				width-column,(uint64_t)COMPOSITOR_CHUNK_PIXELS
			);
			CHKRET(color_convert(
				count,1,layer->info.format,
				source_row+column*source_bytes,
				FORMAT_ARGB8888,source,NULL
			));
			CHKRET(color_convert(
				count,1,output->format,dest_row+column*output_bytes,
				FORMAT_ARGB8888,dest,NULL
			));
			for(size_t i=0;i<count;i++){
				uint16_t alpha=has_alpha?source[i].alpha:255;
				alpha=(uint16_t)((alpha*layer->info.state.opacity+127)/255);
				dest[i].red=compositor_blend_channel(
					source[i].red,dest[i].red,alpha
				);
				dest[i].green=compositor_blend_channel(
					source[i].green,dest[i].green,alpha
				);
				dest[i].blue=compositor_blend_channel(
					source[i].blue,dest[i].blue,alpha
				);
				dest[i].alpha=255;
			}
			CHKRET(color_convert(
				count,1,FORMAT_ARGB8888,dest,
				output->format,dest_row+column*output_bytes,NULL
			));
		}
	}
	RET(0);
}

int display_software_compose(
	screen*output,const display_layer_view*layers,
	size_t layer_count,const area*dirty
){
	area clipped;
	if(unlikely(!output||!dirty||layer_count>DISPLAY_MAX_LAYERS||
	   (layer_count&&!layers)||!screen_check(output)))RET(EINVAL);
	clipped=*dirty,area_fix(&clipped);
	if(unlikely(clipped.s.x>=output->width||clipped.s.y>=output->height))RET(ERANGE);
	clipped.d.x=MIN(clipped.d.x,output->width);
	clipped.d.y=MIN(clipped.d.y,output->height);
	if(unlikely(clipped.s.x>=clipped.d.x||clipped.s.y>=clipped.d.y))RET(EINVAL);
	CHKRET(compositor_clear(output,&clipped));
	for(size_t i=0;i<layer_count;i++)
		CHKRET(compositor_blend_layer(output,&layers[i],&clipped));
	RET(0);
}
