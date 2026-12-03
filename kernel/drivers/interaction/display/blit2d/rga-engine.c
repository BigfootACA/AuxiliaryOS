/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Rockchip RGA blit2d backend with hardware acceleration and CPU fallback.
 */

#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/interaction/display/display.h>
#include"rga-private.h"

static bool rga_axis_clip(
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

static bool rga_layer_fast(const display_layer_view*layer,color_format output_format){
	if(!layer||!layer->info.state.visible||!layer->info.state.opacity||!layer->buffer)
		return false;
	if(!layer->info.state.opaque||layer->info.state.opacity!=255)return false;
	if(layer->info.state.corner_radius)return false;
	if(layer->info.format!=output_format)return false;
	return true;
}

static int rga_cpu_fill_rect(screen*output,const area*dirty,color fill){
	size_t bytes=color_format_bytes(output->format);
	uint8_t pixel[4];
	area local;
	if(unlikely(!bytes||bytes>sizeof(pixel)))RET(ENOTSUP);
	CHKRET(color_gen_pixel(output->format,fill,pixel));
	local=*dirty,area_fix(&local);
	return screen_fill_block(output,&local,fill);
}

static int rga_cpu_copy_rows(
	screen*output,const area*dest,
	const void*src,size_t src_stride,color_format src_format,const area*src_rect
){
	area clipped,local;
	uint64_t width,height;
	size_t bytes;
	if(unlikely(!output||!dest||!src||!src_rect||!screen_check(output)))RET(EINVAL);
	if(src_format!=output->format)RET(ENOTSUP);
	bytes=color_format_bytes(output->format);
	if(unlikely(!bytes))RET(ENOTSUP);
	local=*src_rect,area_fix(&local);
	clipped=*dest,area_fix(&clipped);
	clipped.d.x=MIN(clipped.d.x,output->width);
	clipped.d.y=MIN(clipped.d.y,output->height);
	if(unlikely(clipped.s.x>=clipped.d.x||clipped.s.y>=clipped.d.y))RET(EINVAL);
	width=clipped.d.x-clipped.s.x;
	height=clipped.d.y-clipped.s.y;
	if(local.s.x+width>local.d.x||local.s.y+height>local.d.y)RET(ERANGE);
	for(uint64_t row=0;row<height;row++){
		const uint8_t*source=(const uint8_t*)src+
			(local.s.y+row)*src_stride+local.s.x*bytes;
		uint8_t*target=(uint8_t*)output->buffer+
			(clipped.s.y+row)*output->stride+clipped.s.x*bytes;
		memcpy(target,source,width*bytes);
	}
	RET(0);
}

static bool rga_hw_region_supported(uint64_t width,uint64_t height){
	return width>=RGA_MIN_WIDTH&&height>=RGA_MIN_HEIGHT;
}

static int rga_fill_rect(screen*output,const area*dirty,color fill){
	area clipped;
	int r;
	if(rockchip_rga_hw_ready()&&screen_check(output)){
		clipped=*dirty,area_fix(&clipped);
		clipped.d.x=MIN(clipped.d.x,output->width);
		clipped.d.y=MIN(clipped.d.y,output->height);
		if(clipped.s.x<clipped.d.x&&clipped.s.y<clipped.d.y){
			uint64_t width=clipped.d.x-clipped.s.x;
			uint64_t height=clipped.d.y-clipped.s.y;
			if(rga_hw_region_supported(width,height)){
				r=rockchip_rga_hw_fill(
					output->buffer,output->buffer_size,output->stride,output->format,
					clipped.s.x,clipped.s.y,width,height,fill
				);
				if(r==0)return 0;
				if(r!=ENOTSUP)return r;
			}
		}
	}
	return rga_cpu_fill_rect(output,dirty,fill);
}

static int rga_compose(
	blit2d_engine*engine,screen*output,
	const display_layer_view*layers,size_t layer_count,const area*dirty
){
	area clipped;
	uint64_t source_x,source_y,dest_x,dest_y,width,height;
	size_t bytes,required;
	bool hw_ready;
	int r;
	(void)engine;
	if(unlikely(!output||!dirty||(layer_count&&!layers)||!screen_check(output)))RET(EINVAL);
	clipped=*dirty,area_fix(&clipped);
	if(unlikely(clipped.s.x>=output->width||clipped.s.y>=output->height))RET(ERANGE);
	clipped.d.x=MIN(clipped.d.x,output->width);
	clipped.d.y=MIN(clipped.d.y,output->height);
	if(unlikely(clipped.s.x>=clipped.d.x||clipped.s.y>=clipped.d.y))RET(EINVAL);
	bytes=color_format_bytes(output->format);
	if(unlikely(!bytes))RET(ENOTSUP);
	for(size_t index=0;index<layer_count;index++){
		display_layer_geometry geometry=layers[index].info.geometry;
		if(display_layer_geometry_normalize(&geometry,layers[index].info.width,
			layers[index].info.height)||geometry.source_width!=geometry.destination_width||
			geometry.source_height!=geometry.destination_height)
			RET(ENOTSUP);
		if(!rga_layer_fast(&layers[index],output->format))RET(ENOTSUP);
		if(screen_required_size(
			layers[index].info.width,layers[index].info.height,
			layers[index].info.stride,layers[index].info.format,&required
		)||required>layers[index].info.buffer_size)RET(ENOTSUP);
	}
	hw_ready=rockchip_rga_hw_ready();
	if(hw_ready){
		uint64_t fill_width=clipped.d.x-clipped.s.x;
		uint64_t fill_height=clipped.d.y-clipped.s.y;
		if(rga_hw_region_supported(fill_width,fill_height)){
			r=rockchip_rga_hw_fill(
				output->buffer,output->buffer_size,output->stride,output->format,
				clipped.s.x,clipped.s.y,fill_width,fill_height,
				color_gen_argb(255,0,0,0)
			);
			if(r==ENOTSUP)hw_ready=false;
			else if(r!=0)return r;
		}else hw_ready=false;
	}
	if(!hw_ready&&(r=rga_cpu_fill_rect(output,&clipped,color_gen_argb(255,0,0,0)))!=0)
		return r;
	for(size_t index=0;index<layer_count;index++){
		const display_layer_view*layer=&layers[index];
		display_layer_geometry geometry=layer->info.geometry;
		bool x_visible,y_visible;
		CHKRET(display_layer_geometry_normalize(&geometry,layer->info.width,layer->info.height));
		x_visible=rga_axis_clip(
			layer->info.state.x,geometry.destination_width,output->width,
			clipped.s.x,clipped.d.x,&source_x,&dest_x,&width
		);
		y_visible=rga_axis_clip(
			layer->info.state.y,geometry.destination_height,output->height,
			clipped.s.y,clipped.d.y,&source_y,&dest_y,&height
		);
		if(!x_visible||!y_visible)continue;
		source_x+=geometry.source_x;
		source_y+=geometry.source_y;
		if(hw_ready&&rga_hw_region_supported(width,height)){
			r=rockchip_rga_hw_copy(
				output->buffer,output->buffer_size,output->stride,output->format,
				dest_x,dest_y,
				layer->buffer,layer->info.buffer_size,layer->info.stride,
				source_x,source_y,width,height
			);
			if(r==ENOTSUP)hw_ready=false;
			else if(r!=0)return r;
		}
		if(!hw_ready||!rga_hw_region_supported(width,height)){
			area dest={{dest_x,dest_y},{dest_x+width,dest_y+height}};
			area src={{source_x,source_y},{source_x+width,source_y+height}};
			if((r=rga_cpu_copy_rows(output,&dest,layer->buffer,layer->info.stride,layer->info.format,&src))!=0)
				return r;
		}
	}
	RET(0);
}

static int rga_fill(
	blit2d_engine*engine,screen*output,const area*dirty,color fill
){
	area clipped;
	(void)engine;
	if(unlikely(!output||!dirty||!screen_check(output)))RET(EINVAL);
	clipped=*dirty,area_fix(&clipped);
	clipped.d.x=MIN(clipped.d.x,output->width);
	clipped.d.y=MIN(clipped.d.y,output->height);
	if(unlikely(clipped.s.x>=clipped.d.x||clipped.s.y>=clipped.d.y))RET(EINVAL);
	return rga_fill_rect(output,&clipped,fill);
}

static int rga_copy(
	blit2d_engine*engine,screen*output,const area*dest,
	const void*src,size_t src_stride,color_format src_format,const area*src_rect
){
	area clipped,local;
	uint64_t width,height;
	int r;
	(void)engine;
	if(unlikely(!output||!dest||!src||!src_rect||!screen_check(output)))RET(EINVAL);
	if(src_format!=output->format)RET(ENOTSUP);
	local=*src_rect,area_fix(&local);
	clipped=*dest,area_fix(&clipped);
	clipped.d.x=MIN(clipped.d.x,output->width);
	clipped.d.y=MIN(clipped.d.y,output->height);
	if(unlikely(clipped.s.x>=clipped.d.x||clipped.s.y>=clipped.d.y))RET(EINVAL);
	width=clipped.d.x-clipped.s.x;
	height=clipped.d.y-clipped.s.y;
	if(local.s.x+width>local.d.x||local.s.y+height>local.d.y)RET(ERANGE);
	if(rockchip_rga_hw_ready()&&rga_hw_region_supported(width,height)){
		size_t bytes=color_format_bytes(src_format);
		size_t src_size=(size_t)((local.s.y+height-1)*src_stride+(local.s.x+width)*bytes);
		r=rockchip_rga_hw_copy(
			output->buffer,output->buffer_size,output->stride,output->format,
			clipped.s.x,clipped.s.y,
			src,src_size,src_stride,
			local.s.x,local.s.y,width,height
		);
		if(r==0)return 0;
		if(r!=ENOTSUP)return r;
	}
	return rga_cpu_copy_rows(output,&clipped,src,src_stride,src_format,&local);
}

static int rga_exec(gfx2d_engine*engine,const gfx2d_op*op,void*src,void*dst){
	(void)src,(void)dst;
	if(!rockchip_rga_hw_ready())return ENOTSUP;
	return gfx2d_legacy_exec(engine,op);
}

static const gfx2d_ops rga_blit2d_ops={
	.exec=rga_exec,
	.compose=rga_compose,
	.fill=rga_fill,
	.copy=rga_copy,
};

static gfx2d_engine rga_blit2d_engine={
	.name=BLIT2D_ENGINE_RGA,
	.ops=&rga_blit2d_ops,
	.caps=GFX2D_CAP(GFX2D_FILL)|GFX2D_CAP(GFX2D_COPY),
	.formats=GFX2D_FORMATS,
};

int blit2d_rga_engine_register(void){
	if(rga_blit2d_engine.registered)return 0;
	return blit2d_engine_register(&rga_blit2d_engine);
}
