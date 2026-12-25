/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Qualcomm SDE rotator blit2d backend with hardware acceleration and CPU fallback.
 */

#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/interaction/display/display.h>
#include<kernel/soc/dma.h>
#include"qcom-rot-hw.h"
#include"qcom-rot-private.h"

static bool qcom_rot_axis_clip(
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

static bool qcom_rot_layer_fast(const display_layer_view*layer,color_format output_format){
	if(!layer||!layer->info.state.visible||!layer->info.state.opacity||!layer->buffer)
		return false;
	if(!layer->info.state.opaque||layer->info.state.opacity!=255)return false;
	if(layer->info.state.corner_radius)return false;
	if(layer->info.format!=output_format)return false;
	return true;
}

static int qcom_rot_cpu_fill_rect(screen*output,const area*dirty,color fill){
	area local;
	local=*dirty,area_fix(&local);
	return screen_fill_block(output,&local,fill);
}

static int qcom_rot_cpu_copy_rows(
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

static int qcom_rot_hw_copy_mapped(
	screen*output,const display_layer_view*layer,
	uint64_t dest_x,uint64_t dest_y,uint64_t source_x,uint64_t source_y,
	uint64_t width,uint64_t height,dma_addr_t src_dma,dma_addr_t dst_dma
){
	int r;
	(void)output;
	(void)layer;
	if(src_dma>UINT32_MAX||dst_dma>UINT32_MAX)RET(ENOTSUP);
	r=qcom_rot_hw_copy(
		(uint32_t)src_dma,layer->info.stride,
		(uint32_t)dst_dma,output->stride,output->format,
		(uint32_t)source_x,(uint32_t)source_y,
		(uint32_t)dest_x,(uint32_t)dest_y,
		(uint32_t)width,(uint32_t)height
	);
	return r;
}

/* rot, held by the caller so a removal waits for its mappings, or NULL. */
static int qcom_rot_compose_held(
	qcom_sde_rotator*rot,screen*output,
	const display_layer_view*layers,size_t layer_count,const area*dirty
){
	area clipped;
	dma_addr_t output_dma=UINT64_MAX;
	bool hw_ready;
	size_t bytes,required;
	int r;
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
		if(!qcom_rot_layer_fast(&layers[index],output->format))RET(ENOTSUP);
		if(screen_required_size(
			layers[index].info.width,layers[index].info.height,
			layers[index].info.stride,layers[index].info.format,&required
		)||required>layers[index].info.buffer_size)RET(ENOTSUP);
	}
	hw_ready=rot&&rot->ready;
	if(hw_ready){
		uint64_t fill_width=clipped.d.x-clipped.s.x;
		uint64_t fill_height=clipped.d.y-clipped.s.y;
		output_dma=dma_map_single(
			rot->dev,(void*)output->buffer,output->buffer_size,DMA_TO_DEVICE
		);
		if(output_dma==UINT64_MAX){
			hw_ready=false;
		}else if(output_dma>UINT32_MAX){
			dma_unmap_single(rot->dev,output_dma,output->buffer_size,DMA_TO_DEVICE);
			output_dma=UINT64_MAX;
			hw_ready=false;
		}else{
			r=qcom_rot_hw_fill(
				(uint32_t)output_dma,output->stride,output->format,
				(uint32_t)clipped.s.x,(uint32_t)clipped.s.y,
				(uint32_t)fill_width,(uint32_t)fill_height,
				color_gen_argb(255,0,0,0)
			);
			if(r==ENOTSUP)hw_ready=false;
			else if(r!=0){
				dma_unmap_single(rot->dev,output_dma,output->buffer_size,DMA_TO_DEVICE);
				return r;
			}
		}
	}
	if(!hw_ready){
		if(output_dma!=UINT64_MAX){
			dma_unmap_single(rot->dev,output_dma,output->buffer_size,DMA_TO_DEVICE);
			output_dma=UINT64_MAX;
		}
		if((r=qcom_rot_cpu_fill_rect(output,&clipped,color_gen_argb(255,0,0,0)))!=0)
			return r;
	}
	for(size_t index=0;index<layer_count;index++){
		const display_layer_view*layer=&layers[index];
		display_layer_geometry geometry=layer->info.geometry;
		dma_addr_t src_dma=UINT64_MAX;
		uint64_t source_x,source_y,dest_x,dest_y,width,height;
		bool x_visible,y_visible;
		CHKRET(display_layer_geometry_normalize(&geometry,layer->info.width,layer->info.height));
		x_visible=qcom_rot_axis_clip(
			layer->info.state.x,geometry.destination_width,output->width,
			clipped.s.x,clipped.d.x,&source_x,&dest_x,&width
		);
		y_visible=qcom_rot_axis_clip(
			layer->info.state.y,geometry.destination_height,output->height,
			clipped.s.y,clipped.d.y,&source_y,&dest_y,&height
		);
		if(!x_visible||!y_visible)continue;
		source_x+=geometry.source_x;
		source_y+=geometry.source_y;
		if(hw_ready){
			src_dma=dma_map_single(
				rot->dev,(void*)layer->buffer,layer->info.buffer_size,DMA_TO_DEVICE
			);
			if(src_dma==UINT64_MAX||src_dma>UINT32_MAX){
				if(src_dma!=UINT64_MAX)
					dma_unmap_single(rot->dev,src_dma,layer->info.buffer_size,DMA_TO_DEVICE);
				hw_ready=false;
			}else{
				r=qcom_rot_hw_copy_mapped(
					output,layer,dest_x,dest_y,source_x,source_y,
					width,height,src_dma,output_dma
				);
				dma_unmap_single(rot->dev,src_dma,layer->info.buffer_size,DMA_TO_DEVICE);
				if(r==ENOTSUP)hw_ready=false;
				else if(r!=0){
					dma_unmap_single(rot->dev,output_dma,output->buffer_size,DMA_TO_DEVICE);
					return r;
				}
			}
		}
		if(!hw_ready){
			area dest={{dest_x,dest_y},{dest_x+width,dest_y+height}};
			area src={{source_x,source_y},{source_x+width,source_y+height}};
			r=qcom_rot_cpu_copy_rows(
				output,&dest,layer->buffer,layer->info.stride,layer->info.format,&src
			);
			if(r!=0){
				if(output_dma!=UINT64_MAX)
					dma_unmap_single(rot->dev,output_dma,output->buffer_size,
						DMA_TO_DEVICE);
				return r;
			}
		}
	}
	if(output_dma!=UINT64_MAX)
		dma_unmap_single(rot->dev,output_dma,output->buffer_size,DMA_TO_DEVICE);
	RET(0);
}

static int qcom_rot_compose(
	blit2d_engine*engine,screen*output,
	const display_layer_view*layers,size_t layer_count,const area*dirty
){
	qcom_sde_rotator*rot=qcom_sde_rotator_get();
	int r=qcom_rot_compose_held(rot,output,layers,layer_count,dirty);
	(void)engine;
	qcom_sde_rotator_put(rot);
	return r;
}

static int qcom_rot_fill_held(
	qcom_sde_rotator*rot,screen*output,const area*dirty,color fill
){
	area clipped;
	dma_addr_t dma;
	uint64_t width,height;
	int r;
	if(unlikely(!output||!dirty||!screen_check(output)))RET(EINVAL);
	clipped=*dirty,area_fix(&clipped);
	clipped.d.x=MIN(clipped.d.x,output->width);
	clipped.d.y=MIN(clipped.d.y,output->height);
	if(unlikely(clipped.s.x>=clipped.d.x||clipped.s.y>=clipped.d.y))RET(EINVAL);
	width=clipped.d.x-clipped.s.x;
	height=clipped.d.y-clipped.s.y;
	if(rot&&rot->ready){
		dma=dma_map_single(rot->dev,(void*)output->buffer,output->buffer_size,DMA_TO_DEVICE);
		if(dma!=UINT64_MAX&&dma<=UINT32_MAX){
			r=qcom_rot_hw_fill(
				(uint32_t)dma,output->stride,output->format,
				(uint32_t)clipped.s.x,(uint32_t)clipped.s.y,
				(uint32_t)width,(uint32_t)height,fill
			);
			dma_unmap_single(rot->dev,dma,output->buffer_size,DMA_TO_DEVICE);
			if(r==0)return 0;
			if(r!=ENOTSUP)return r;
		}else if(dma!=UINT64_MAX)
			dma_unmap_single(rot->dev,dma,output->buffer_size,DMA_TO_DEVICE);
	}
	return qcom_rot_cpu_fill_rect(output,&clipped,fill);
}

static int qcom_rot_fill(
	blit2d_engine*engine,screen*output,const area*dirty,color fill
){
	qcom_sde_rotator*rot=qcom_sde_rotator_get();
	int r=qcom_rot_fill_held(rot,output,dirty,fill);
	(void)engine;
	qcom_sde_rotator_put(rot);
	return r;
}

static int qcom_rot_copy_held(
	qcom_sde_rotator*rot,screen*output,const area*dest,
	const void*src,size_t src_stride,color_format src_format,const area*src_rect
){
	area clipped,local;
	dma_addr_t src_dma,dst_dma;
	uint64_t width,height;
	int r;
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
	if(rot&&rot->ready){
		size_t src_size=(size_t)((local.s.y+height-1)*src_stride+
			(local.s.x+width)*color_format_bytes(src_format));
		src_dma=dma_map_single(rot->dev,(void*)src,src_size,DMA_TO_DEVICE);
		dst_dma=dma_map_single(rot->dev,(void*)output->buffer,output->buffer_size,DMA_TO_DEVICE);
		if(src_dma!=UINT64_MAX&&dst_dma!=UINT64_MAX&&src_dma<=UINT32_MAX&&dst_dma<=UINT32_MAX){
			r=qcom_rot_hw_copy(
				(uint32_t)src_dma,src_stride,
				(uint32_t)dst_dma,output->stride,src_format,
				(uint32_t)local.s.x,(uint32_t)local.s.y,
				(uint32_t)clipped.s.x,(uint32_t)clipped.s.y,
				(uint32_t)width,(uint32_t)height
			);
			dma_unmap_single(rot->dev,src_dma,src_size,DMA_TO_DEVICE);
			dma_unmap_single(rot->dev,dst_dma,output->buffer_size,DMA_TO_DEVICE);
			if(r==0)return 0;
			if(r!=ENOTSUP)return r;
		}else{
			if(src_dma!=UINT64_MAX)dma_unmap_single(rot->dev,src_dma,src_size,DMA_TO_DEVICE);
			if(dst_dma!=UINT64_MAX)dma_unmap_single(rot->dev,dst_dma,output->buffer_size,DMA_TO_DEVICE);
		}
	}
	return qcom_rot_cpu_copy_rows(output,&clipped,src,src_stride,src_format,&local);
}

static int qcom_rot_copy(
	blit2d_engine*engine,screen*output,const area*dest,
	const void*src,size_t src_stride,color_format src_format,const area*src_rect
){
	qcom_sde_rotator*rot=qcom_sde_rotator_get();
	int r=qcom_rot_copy_held(rot,output,dest,src,src_stride,src_format,src_rect);
	(void)engine;
	qcom_sde_rotator_put(rot);
	return r;
}

static int qcom_rot_exec(gfx2d_engine*engine,const gfx2d_op*op,void*src,void*dst){
	(void)src,(void)dst;
	if(!qcom_sde_rotator_hw_ready())return ENOTSUP;
	return gfx2d_legacy_exec(engine,op);
}

static const gfx2d_ops qcom_rot_blit2d_ops={
	.exec=qcom_rot_exec,
	.compose=qcom_rot_compose,
	.fill=qcom_rot_fill,
	.copy=qcom_rot_copy,
};

static gfx2d_engine qcom_rot_blit2d_engine={
	.name=BLIT2D_ENGINE_QCOM_ROT,
	.ops=&qcom_rot_blit2d_ops,
	.caps=GFX2D_CAP(GFX2D_FILL)|GFX2D_CAP(GFX2D_COPY),
	.formats=GFX2D_FORMATS,
};

int blit2d_qcom_rot_engine_register(void){
	if(qcom_rot_blit2d_engine.registered)return 0;
	return blit2d_engine_register(&qcom_rot_blit2d_engine);
}
