/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Generic damage-bounded software display compositor.
 *
 * One hardware scanout is not enough planes for a desktop. This path decides
 * what to draw into that scanout: skip layers that miss the dirty rect, paint
 * opaque coverage front-to-back so each pixel is copied once, and leave the
 * overlay cursor to the stamp path. Layer count is not a product limit.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/spinlock.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/pixel-ops.h>
#include<kernel/video/screen.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/display/gfx2d.h>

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

/* Normalizes layer geometry while permitting scaled destinations for GPU composition. */
static int compositor_geometry_normalized(const display_layer_view *layer,
					  display_layer_geometry *geometry)
{
	if (!layer || !geometry)
		return EINVAL;
	*geometry = layer->info.geometry;
	if (display_layer_geometry_normalize(geometry, layer->info.width,
			layer->info.height))
		return EINVAL;
	return 0;
}

static bool compositor_geometry_scaled(const display_layer_geometry *geometry)
{
	return geometry &&
		(geometry->source_width != geometry->destination_width ||
		 geometry->source_height != geometry->destination_height);
}

/* Crops are supported on CPU fallback; scaling uses the GPU path. */
static int compositor_geometry(const display_layer_view *layer,
			       display_layer_geometry *geometry)
{
	int r = compositor_geometry_normalized(layer, geometry);
	if (r)
		return r;
	if (compositor_geometry_scaled(geometry))
		return ENOTSUP;
	return 0;
}

static int compositor_geometry_supported(const display_layer_view *layers,
					 size_t count)
{
	for (size_t i = 0; i < count; i++) {
		display_layer_geometry geometry;
		int r = compositor_geometry(&layers[i], &geometry);

		if (r && layers[i].info.state.visible && layers[i].info.state.opacity)
			return r;
	}
	return 0;
}

static bool compositor_area_contains(const area*outer,const area*inner){
	return outer&&inner&&
		inner->s.x>=outer->s.x&&inner->s.y>=outer->s.y&&
		inner->d.x<=outer->d.x&&inner->d.y<=outer->d.y;
}

static bool compositor_buffers_overlap(
	const void*first,size_t first_size,const void*second,size_t second_size
){
	uintptr_t first_start,second_start;
	if(!first||!second||!first_size||!second_size)return false;
	first_start=(uintptr_t)first;
	second_start=(uintptr_t)second;
	if(first_size>UINTPTR_MAX-first_start||second_size>UINTPTR_MAX-second_start)
		return true;
	return first_start<second_start+second_size&&second_start<first_start+first_size;
}

static bool compositor_layer_opaque(const display_layer_view*layer){
	return layer&&layer->info.state.visible&&layer->info.state.opaque&&
		layer->info.state.opacity==255&&!layer->info.state.overlay;
}

static bool compositor_layer_dest(
	const screen*output,const display_layer_view*layer,const area*clip,area*dest
){
	uint64_t source_x,source_y,dest_x,dest_y,width,height;
	display_layer_geometry geometry;
	if(!layer||!layer->info.state.visible||!layer->info.state.opacity||!layer->buffer)
		return false;
	if(compositor_geometry_normalized(layer,&geometry))
		return false;
	if(!compositor_axis_clip(
		layer->info.state.x,geometry.destination_width,output->width,
		clip->s.x,clip->d.x,&source_x,&dest_x,&width
	))return false;
	if(!compositor_axis_clip(
		layer->info.state.y,geometry.destination_height,output->height,
		clip->s.y,clip->d.y,&source_y,&dest_y,&height
	))return false;
	if(dest)*dest=(area){{dest_x,dest_y},{dest_x+width,dest_y+height}};
	return true;
}

static bool compositor_bswap32_pair(color_format from,color_format to){
	return (from==FORMAT_ARGB8888&&to==FORMAT_BGRA8888)||
		(from==FORMAT_BGRA8888&&to==FORMAT_ARGB8888)||
		(from==FORMAT_RGBA8888&&to==FORMAT_ABGR8888)||
		(from==FORMAT_ABGR8888&&to==FORMAT_RGBA8888);
}

static int compositor_clear(screen*output,const area*dirty){
	size_t bytes=color_format_bytes(output->format);
	uint8_t pixel[4];
	uint64_t width;
	size_t row_bytes;
	color black=color_gen_argb(255,0,0,0);
	if(unlikely(!bytes||bytes>sizeof(pixel)))RET(ENOTSUP);
	width=dirty->d.x-dirty->s.x;
	if(unlikely(width>SIZE_MAX/bytes))RET(EOVERFLOW);
	row_bytes=(size_t)width*bytes;
	CHKRET(color_gen_pixel(output->format,black,pixel));
	for(uint64_t y=dirty->s.y;y<dirty->d.y;y++){
		uint8_t*dest=(uint8_t*)output->buffer+y*output->stride+dirty->s.x*bytes;
		size_t filled=bytes;
		memcpy(dest,pixel,bytes);
		while(filled<row_bytes){
			size_t copy=MIN(filled,row_bytes-filled);
			memcpy(dest+filled,dest,copy);
			filled+=copy;
		}
	}
	RET(0);
}

static uint8_t compositor_blend_channel(uint8_t source,uint8_t dest,uint16_t alpha){
	return (uint8_t)(((uint32_t)source*alpha+(uint32_t)dest*(255-alpha)+127)/255);
}

/*
 * Byte index of the alpha channel when the format is four bytes with one
 * whole 8-bit channel per byte, otherwise -1. Probing keeps this free of any
 * channel-order table: each primary must light exactly one byte of its own.
 */
static int compositor_alpha_byte(color_format format){
	static const color probes[4]={
		{.alpha=255},{.red=255},{.green=255},{.blue=255},
	};
	unsigned used=0;
	int alpha=-1;
	if(color_format_bytes(format)!=4)return -1;
	for(unsigned probe=0;probe<4;probe++){
		uint8_t pixel[4];
		int found=-1;
		if(color_gen_pixel(format,probes[probe],pixel))return -1;
		for(unsigned byte=0;byte<4;byte++){
			if(!pixel[byte])continue;
			if(pixel[byte]!=0xFFU||found>=0)return -1;
			found=(int)byte;
		}
		if(found<0||(used&(1U<<found)))return -1;
		used|=1U<<found;
		if(!probe)alpha=found;
	}
	return alpha;
}

/* Pixels blended at a time, read from the scanout and written back in one go each. */
#define COMPOSITOR_BLEND_CHUNK 64U

/*
 * Blend translucent pixels of one row. The scanout is uncached, so it is read
 * and written in chunks rather than a byte at a time; the blending itself
 * runs on the copy in the cache.
 */
static size_t compositor_blend_run(
	uint8_t*dest,const uint8_t*source,size_t count,
	unsigned alpha_byte,bool has_alpha,uint8_t opacity
){
	uint32_t pixels[COMPOSITOR_BLEND_CHUNK];
	size_t run=0;
	while(run<count&&run<COMPOSITOR_BLEND_CHUNK){
		uint16_t alpha=has_alpha?source[run*4U+alpha_byte]:255U;
		if(opacity!=255U)alpha=(uint16_t)((alpha*opacity+127U)/255U);
		if(alpha==255U)break;
		run++;
	}
	if(!run)return 0;
	memcpy(pixels,dest,run*4U);
	pixel_blend32(pixels,source,run,alpha_byte,has_alpha,opacity);
	memcpy(dest,pixels,run*4U);
	return run;
}

/*
 * Blend one row of a layer that already shares the scanout format. Fully
 * opaque runs, which is nearly every pixel of a window that only rounds its
 * corners, are copied straight across instead of round tripping each chunk
 * through ARGB8888.
 */
static void compositor_blend_row_direct(
	uint8_t*dest,const uint8_t*source,size_t count,
	unsigned alpha_byte,bool has_alpha,uint8_t opacity
){
	bool passthrough=has_alpha&&opacity==255U;
	size_t index=0;
	while(index<count){
		const uint8_t*from=source+index*4U;
		uint8_t*to=dest+index*4U;
		uint16_t alpha=has_alpha?from[alpha_byte]:255U;
		if(opacity!=255U)alpha=(uint16_t)((alpha*opacity+127U)/255U);
		if(alpha==255U){
			size_t run=1;
			/*
			 * A copied run already carries alpha 255 from the source, so
			 * scanout memory is written once per run and never per pixel.
			 */
			if(passthrough){
				while(index+run<count&&
					source[(index+run)*4U+alpha_byte]==0xFFU)run++;
				pixel_copy(to,from,run*4U);
			}else{
				memcpy(to,from,4U);
				to[alpha_byte]=255U;
			}
			index+=run;
			continue;
		}
		index+=compositor_blend_run(to,from,count-index,alpha_byte,has_alpha,opacity);
	}
}

#define COMPOSITOR_ROUND_STRIPS 4U

static uint64_t compositor_isqrt(uint64_t n){
	uint64_t x=n,y=(x+1U)>>1;
	while(y<x){
		x=y;
		y=(x+n/x)>>1;
	}
	return x;
}

static uint64_t compositor_corner_inset(uint64_t radius,uint64_t edge_dist){
	uint64_t rad2,dy,dy2,dx2;
	if(!radius||edge_dist>=radius)return 0;
	rad2=4U*radius*radius;
	dy=2U*radius-2U*edge_dist-1U;
	dy2=dy*dy;
	dx2=rad2>dy2?compositor_isqrt(rad2-dy2):0;
	return 2U*radius>dx2?(2U*radius-dx2)/2U:0;
}

static bool compositor_clip_i64_area(
	const area*sub,int64_t x0,int64_t y0,int64_t x1,int64_t y1,area*out
){
	if(x1<=x0||y1<=y0||x1<=0||y1<=0)return false;
	out->s.x=x0>0?MAX(sub->s.x,(uint64_t)x0):sub->s.x;
	out->s.y=y0>0?MAX(sub->s.y,(uint64_t)y0):sub->s.y;
	out->d.x=MIN(sub->d.x,(uint64_t)x1);
	out->d.y=MIN(sub->d.y,(uint64_t)y1);
	return out->s.x<out->d.x&&out->s.y<out->d.y;
}

/*
 * The area a layer can be relied on to cover. Rounded corners make the
 * corner rows partly transparent, so they are not claimed as covering.
 */
static bool compositor_layer_cover(
	const screen*output,const display_layer_view*layer,const area*clip,area*cover
){
	uint64_t bottom,strip;
	display_layer_geometry geometry;
	if(!compositor_layer_dest(output,layer,clip,cover))return false;
	if(compositor_geometry_normalized(layer,&geometry))
		return false;
	if(compositor_geometry_scaled(&geometry)){
		uint64_t radius=MIN((uint64_t)layer->info.state.corner_radius,
			MIN(geometry.destination_width,geometry.destination_height)/2U);
		int64_t top_edge=layer->info.state.y+(int64_t)radius;
		int64_t bot_edge=layer->info.state.y+(int64_t)(geometry.destination_height-radius);
		if(bot_edge<=0)return false;
		if(top_edge>0&&(uint64_t)top_edge>cover->s.y)cover->s.y=(uint64_t)top_edge;
		if((uint64_t)bot_edge<cover->d.y)cover->d.y=(uint64_t)bot_edge;
		return cover->s.y<cover->d.y&&cover->s.x<cover->d.x;
	}
	if(!layer->info.state.corner_radius)return true;
	strip=layer->info.state.corner_radius;
	bottom=(uint64_t)layer->info.state.y+geometry.destination_height;
	if(cover->d.y+strip<bottom)return true;
	if(cover->d.y<=cover->s.y+strip)return false;
	cover->d.y-=strip;
	return true;
}

static bool compositor_gfx_op(screen*output,const display_layer_view*layer,const area*clip,
	gfx_bo*source,gfx_bo*destination,bool copy,gfx2d_op*op){
	uint64_t sx,sy,dx,dy,w,h;
	display_layer_geometry geometry;
	if(compositor_geometry_normalized(layer,&geometry))return false;
	if(!compositor_axis_clip(layer->info.state.x,geometry.destination_width,output->width,
		clip->s.x,clip->d.x,&sx,&dx,&w)||
		!compositor_axis_clip(layer->info.state.y,geometry.destination_height,output->height,
		clip->s.y,clip->d.y,&sy,&dy,&h))return false;
	if(compositor_geometry_scaled(&geometry)){
		int64_t mx,my,tx,ty;
		uint32_t flags=GFX2D_SRC_STRAIGHT;
		if(source->format!=FORMAT_BGRA8888||destination->format!=FORMAT_BGRA8888)
			return false;
		if(!geometry.destination_width||!geometry.destination_height)return false;
		if(copy&&layer->info.state.opacity==255U&&
			source->format==destination->format&&
			w==geometry.destination_width&&h>=16U){
			uint64_t sub_sy0=geometry.source_y+
				(sy*geometry.source_height)/geometry.destination_height;
			uint64_t sub_sy1=geometry.source_y+
				((sy+h)*geometry.source_height)/geometry.destination_height;
			if(sub_sy1>geometry.source_y+geometry.source_height)
				sub_sy1=geometry.source_y+geometry.source_height;
			if(sub_sy1>sub_sy0){
				*op=(gfx2d_op){
					.src=source,
					.dst=destination,
					.cmd={
						.op=GFX2D_SCALE,
						.from={geometry.source_x,(uint32_t)sub_sy0,
							geometry.source_width,(uint32_t)(sub_sy1-sub_sy0)},
						.to={(uint32_t)dx,(uint32_t)dy,(uint32_t)w,(uint32_t)h},
						.alpha=255U,
					},
				};
				return true;
			}
		}
		mx=((int64_t)geometry.source_width<<16)/(int64_t)geometry.destination_width;
		my=((int64_t)geometry.source_height<<16)/(int64_t)geometry.destination_height;
		tx=((int64_t)geometry.source_x<<16)-layer->info.state.x*mx;
		ty=((int64_t)geometry.source_y<<16)-layer->info.state.y*my;
		if(mx<INT32_MIN||mx>INT32_MAX||my<INT32_MIN||my>INT32_MAX||
			tx<INT32_MIN||tx>INT32_MAX||ty<INT32_MIN||ty>INT32_MAX)
			return false;
		if(layer->info.state.opaque||
			!compositor_format_has_alpha(source->format))flags=0U;
		*op=(gfx2d_op){
			.src=source,
			.dst=destination,
			.cmd={
				.op=GFX2D_AFFINE,
				.from={geometry.source_x,geometry.source_y,
					geometry.source_width,geometry.source_height},
				.to={(uint32_t)dx,(uint32_t)dy,(uint32_t)w,(uint32_t)h},
				.alpha=layer->info.state.opacity,
				.flags=flags,
			},
		};
		op->cmd.paint.matrix[0]=(int32_t)mx;
		op->cmd.paint.matrix[2]=(int32_t)tx;
		op->cmd.paint.matrix[4]=(int32_t)my;
		op->cmd.paint.matrix[5]=(int32_t)ty;
		return true;
	}
	sx+=geometry.source_x;
	sy+=geometry.source_y;
	*op=(gfx2d_op){.src=source,.dst=destination,.cmd={
		.op=copy?(source->format==destination->format?GFX2D_COPY:GFX2D_CONVERT):GFX2D_BLEND,
		.from={sx,sy,w,h},.to={dx,dy,w,h},.alpha=layer->info.state.opacity}};
	if(!copy){
		op->cmd.flags=GFX2D_DST_OPAQUE;
		if(source->format==destination->format)op->cmd.flags|=GFX2D_ZERO_PASSTHROUGH;
		if((layer->info.state.opaque&&!layer->info.state.corner_radius)||
			!compositor_format_has_alpha(source->format))op->cmd.flags|=GFX2D_SRC_OPAQUE;
	}
	return true;
}

static size_t compositor_subtract_rect(
	area*rects,size_t count,size_t capacity,const area*cover
){
	area next[16];
	size_t out=0;
	if(capacity>ARRAY_SIZE(next))capacity=ARRAY_SIZE(next);
	for(size_t i=0;i<count;i++){
		area r=rects[i];
		if(r.d.x<=cover->s.x||cover->d.x<=r.s.x||
			r.d.y<=cover->s.y||cover->d.y<=r.s.y){
			if(out>=capacity)return count;
			next[out++]=r;
			continue;
		}
		uint64_t mid_y0=MAX(r.s.y,cover->s.y);
		uint64_t mid_y1=MIN(r.d.y,cover->d.y);
		if(cover->s.y>r.s.y){
			if(out>=capacity)return count;
			next[out++]=(area){{r.s.x,r.s.y},{r.d.x,cover->s.y}};
		}
		if(cover->d.y<r.d.y){
			if(out>=capacity)return count;
			next[out++]=(area){{r.s.x,cover->d.y},{r.d.x,r.d.y}};
		}
		if(cover->s.x>r.s.x&&mid_y0<mid_y1){
			if(out>=capacity)return count;
			next[out++]=(area){{r.s.x,mid_y0},{cover->s.x,mid_y1}};
		}
		if(cover->d.x<r.d.x&&mid_y0<mid_y1){
			if(out>=capacity)return count;
			next[out++]=(area){{cover->d.x,mid_y0},{r.d.x,mid_y1}};
		}
	}
	for(size_t i=0;i<out;i++)rects[i]=next[i];
	return out;
}

static int compositor_gfx2d_submit(gfx2d_queue*queue,screen*output,
	const display_layer_view*layers,size_t count,const area*clip,bool clear,
	gfx_bo*destination,uint64_t*release){
	gfx_bo*source=NULL;
	gfx2d_op*ops=NULL;
	gfx_bo local_destination={.cpu=output->buffer,.size=output->buffer_size,
		.width=output->width,.height=output->height,.stride=output->stride,
		.format=output->format,.writable=true};
	size_t used=0,start=SIZE_MAX,ops_cap;
	int r=ENOTSUP;
	if(!destination)destination=&local_destination;
	if(release)*release=0;
	if(count>(GFX2D_MAX_OPS-1U)/2U||output->width>UINT32_MAX||output->height>UINT32_MAX)return ENOTSUP;
	ops_cap=MIN((size_t)GFX2D_MAX_OPS,count*(COMPOSITOR_ROUND_STRIPS*2U+2U)+1U);
	ops=calloc(ops_cap,sizeof(*ops));
	if(!ops)return ENOMEM;
	if(count&&!(source=calloc(count,sizeof(*source)))){r=ENOMEM;goto out;}
	if(clear)for(size_t i=count;i>0;i--){
		area cover;
		if(compositor_layer_opaque(&layers[i-1])&&compositor_layer_cover(output,&layers[i-1],clip,&cover)&&
			compositor_area_contains(&cover,clip)){start=i-1;break;}
	}
	if(clear&&start==SIZE_MAX)ops[used++]=(gfx2d_op){.dst=destination,.cmd={
		.op=GFX2D_FILL,.argb=0xff000000,.to={clip->s.x,clip->s.y,clip->d.x-clip->s.x,clip->d.y-clip->s.y}}};
	if(start==SIZE_MAX)start=0;
	for(size_t i=start;i<count;i++){
		const display_layer_view*layer=&layers[i];
		display_layer_geometry geometry;
		area dest,cover,vis[16];
		size_t vis_count=1;
		bool opaque=compositor_layer_opaque(layer);
		bool scaled=false;
		if(!compositor_layer_dest(output,layer,clip,&dest))continue;
		if(compositor_geometry_normalized(layer,&geometry))goto out;
		scaled=compositor_geometry_scaled(&geometry);
		vis[0]=dest;
		for(size_t j=i+1;clear&&j<count&&vis_count;j++)if(compositor_layer_opaque(&layers[j])&&
			compositor_layer_cover(output,&layers[j],clip,&cover))
			vis_count=compositor_subtract_rect(vis,vis_count,ARRAY_SIZE(vis),&cover);
		if(!vis_count)continue;
		if(layer->info.width>UINT32_MAX||layer->info.height>UINT32_MAX||
			compositor_buffers_overlap(layer->buffer,layer->info.buffer_size,
				destination->cpu,destination->size))goto out;
		source[i]=(gfx_bo){.cpu=(void*)layer->buffer,.size=layer->info.buffer_size,
			.width=layer->info.width,.height=layer->info.height,.stride=layer->info.stride,.format=layer->info.format};
		gfx_bo*bo=layer->bo?:&source[i];
		if(queue){
			if(!layer->bo||layer->bo->cpu!=layer->buffer||
				layer->bo->width!=layer->info.width||layer->bo->height!=layer->info.height||
				layer->bo->stride!=layer->info.stride||layer->bo->format!=layer->info.format||
				gfx_bo_alias(layer->bo,destination))goto out;
			bo=layer->bo;
		}
		if(layer->info.state.solid&&!layer->info.state.corner_radius){
			uint32_t argb=layer->info.state.solid_argb,opacity=layer->info.state.opacity;
			/* The alpha of an opaque layer is ignored when its buffer is read, too. */
			if(layer->info.state.opaque)argb|=0xff000000U;
			if(!(argb>>24)||!opacity)continue;
			if(used+vis_count>ops_cap)vis[0]=dest,vis_count=1;
			if(used+vis_count>ops_cap)goto out;
			for(size_t v=0;v<vis_count;v++){
				bool full=argb>>24==255&&opacity==255;
				ops[used++]=(gfx2d_op){.dst=destination,.cmd={
					.op=full?GFX2D_FILL:GFX2D_BLEND,.argb=argb,.alpha=opacity,
					.flags=full?0:GFX2D_SRC_SOLID|GFX2D_DST_OPAQUE|GFX2D_ZERO_PASSTHROUGH,
					.to={vis[v].s.x,vis[v].s.y,vis[v].d.x-vis[v].s.x,vis[v].d.y-vis[v].s.y}}};
			}
			continue;
		}
		uint64_t scaled_radius=0;
		size_t per_vis=1U;
		if(scaled&&layer->info.state.corner_radius){
			scaled_radius=MIN((uint64_t)layer->info.state.corner_radius,
				MIN(geometry.destination_width,geometry.destination_height)/2U);
			if(scaled_radius)per_vis=COMPOSITOR_ROUND_STRIPS*2U+1U;
		}else if(!scaled&&opaque&&layer->info.state.corner_radius){
			per_vis=2U;
		}
		size_t max_new=vis_count*per_vis;
		if(used+max_new>ops_cap){
			vis[0]=dest;
			vis_count=1;
			max_new=per_vis;
			if(used+max_new>ops_cap)goto out;
		}
		for(size_t v=0;v<vis_count;v++){
			area sub=vis[v];
			if(scaled&&scaled_radius){
				int64_t lx=layer->info.state.x,ly=layer->info.state.y;
				int64_t dw=(int64_t)geometry.destination_width;
				int64_t dh=(int64_t)geometry.destination_height;
				uint64_t strips=MIN(scaled_radius,(uint64_t)COMPOSITOR_ROUND_STRIPS);
				area part;
				for(uint64_t s=0;s<strips;s++){
					int64_t y0=ly+(int64_t)((s*scaled_radius)/strips);
					int64_t y1=ly+(int64_t)(((s+1U)*scaled_radius)/strips);
					uint64_t mid=(uint64_t)(((y0+y1)/2)-ly);
					int64_t inset=(int64_t)compositor_corner_inset(scaled_radius,mid);
					if(!compositor_clip_i64_area(&sub,lx+inset,y0,lx+dw-inset,y1,&part))
						continue;
					if(!compositor_gfx_op(output,layer,&part,bo,destination,false,&ops[used]))
						goto out;
					used++;
				}
				if(compositor_clip_i64_area(&sub,lx,ly+(int64_t)scaled_radius,
					lx+dw,ly+dh-(int64_t)scaled_radius,&part)){
					if(!compositor_gfx_op(output,layer,&part,bo,destination,opaque,&ops[used]))
						goto out;
					used++;
				}
				for(uint64_t s=0;s<strips;s++){
					int64_t y0=ly+dh-(int64_t)scaled_radius+(int64_t)((s*scaled_radius)/strips);
					int64_t y1=ly+dh-(int64_t)scaled_radius+(int64_t)(((s+1U)*scaled_radius)/strips);
					uint64_t mid=(uint64_t)((ly+dh-1)-((y0+y1)/2));
					int64_t inset=(int64_t)compositor_corner_inset(scaled_radius,mid);
					if(!compositor_clip_i64_area(&sub,lx+inset,y0,lx+dw-inset,y1,&part))
						continue;
					if(!compositor_gfx_op(output,layer,&part,bo,destination,false,&ops[used]))
						goto out;
					used++;
				}
			}else if(!scaled&&opaque&&layer->info.state.corner_radius){
				uint64_t edge;
				area body=sub,strip=sub;
				edge=(uint64_t)layer->info.state.y+geometry.destination_height;
				edge=edge>layer->info.state.corner_radius?edge-layer->info.state.corner_radius:0;
				body.d.y=MIN(body.d.y,edge),strip.s.y=MAX(strip.s.y,edge);
				if(body.s.y<body.d.y&&compositor_gfx_op(output,layer,&body,bo,destination,true,&ops[used]))used++;
				if(strip.s.y<strip.d.y&&compositor_gfx_op(output,layer,&strip,bo,destination,false,&ops[used]))used++;
			}else if(compositor_gfx_op(output,layer,&sub,bo,destination,opaque,&ops[used])){
				used++;
			}else if(scaled){
				goto out;
			}
		}
	}
	for(size_t i=0;i<used;i++)if(gfx2d_validate(&ops[i]))goto out;
	if(!used)r=0;
	else if(queue)r=gfx2d_submit(queue,ops,used,NULL,0,release);
	else r=gfx2d_accelerate_batch(ops,used);
out:
	free(source);free(ops);
	return r;
}

static int compositor_gfx2d(screen*output,const display_layer_view*layers,size_t count,
	const area*clip,bool clear){
	return compositor_gfx2d_submit(NULL,output,layers,count,clip,clear,NULL,NULL);
}

int display_gfx2d_compose_queue(gfx2d_queue*queue,
	const display_layer_view*layers,size_t layer_count,const area*dirty,
	gfx_bo*destination,uint64_t*release){
	screen output;
	area clipped;
	int r;
	if(!queue||!destination||!dirty||
		(layer_count&&!layers)||!destination->cpu)return EINVAL;
	r=screen_init(&output,destination->cpu,destination->size,destination->width,
		destination->height,destination->stride,destination->format);
	if(r)return r;
	clipped=*dirty;
	area_fix(&clipped);
	if(clipped.s.x>=output.width||clipped.s.y>=output.height)return ERANGE;
	clipped.d.x=MIN(clipped.d.x,output.width);
	clipped.d.y=MIN(clipped.d.y,output.height);
	if(clipped.s.x>=clipped.d.x||clipped.s.y>=clipped.d.y)return EINVAL;
	return compositor_gfx2d_submit(queue,&output,layers,layer_count,&clipped,true,
		destination,release);
}

static int compositor_copy_opaque(
	screen*output,const display_layer_view*layer,const area*dirty
){
	uint64_t source_x,source_y,dest_x,dest_y,width,height;
	size_t source_bytes,output_bytes,source_row_bytes=0;
	uint8_t*source_copy=NULL;
	bool x_visible,y_visible,overlap;
	display_layer_geometry geometry;
	int r=0;
	CHKRET(compositor_geometry(layer, &geometry));
	source_bytes=color_format_bytes(layer->info.format);
	output_bytes=color_format_bytes(output->format);
	if(unlikely(!source_bytes||!output_bytes))RET(ENOTSUP);
	overlap=compositor_buffers_overlap(
		layer->buffer,layer->info.buffer_size,output->buffer,output->buffer_size
	);
	x_visible=compositor_axis_clip(
		layer->info.state.x,geometry.destination_width,output->width,
		dirty->s.x,dirty->d.x,&source_x,&dest_x,&width
	);
	y_visible=compositor_axis_clip(
		layer->info.state.y,geometry.destination_height,output->height,
		dirty->s.y,dirty->d.y,&source_y,&dest_y,&height
	);
	if(!x_visible||!y_visible)RET(0);
	source_x+=geometry.source_x;
	source_y+=geometry.source_y;
	if(overlap){
		if(width>SIZE_MAX/source_bytes)RET(EOVERFLOW);
		source_row_bytes=(size_t)width*source_bytes;
		if(height>SIZE_MAX/source_row_bytes)RET(EOVERFLOW);
		if(unlikely(!(source_copy=malloc(source_row_bytes*(size_t)height))))RET(ENOMEM);
		for(uint64_t row=0;row<height;row++)memcpy(
			source_copy+(size_t)row*source_row_bytes,
			(const uint8_t*)layer->buffer+
			(source_y+row)*layer->info.stride+source_x*source_bytes,
			source_row_bytes
		);
	}
	if(layer->info.format==output->format&&source_bytes==output_bytes){
		size_t copy;
		if(unlikely(width>SIZE_MAX/source_bytes))RET(EOVERFLOW);
		copy=(size_t)width*source_bytes;
		for(uint64_t row=0;row<height;row++){
			const uint8_t*source_row=source_copy?source_copy+(size_t)row*source_row_bytes:
				(const uint8_t*)layer->buffer+
				(source_y+row)*layer->info.stride+source_x*source_bytes;
			uint8_t*dest_row=(uint8_t*)output->buffer+
				(dest_y+row)*output->stride+dest_x*output_bytes;
			pixel_copy(dest_row,source_row,copy);
		}
		free(source_copy);
		RET(0);
	}
	if(source_bytes==4&&output_bytes==4&&compositor_bswap32_pair(layer->info.format,output->format)){
		for(uint64_t row=0;row<height;row++){
			const uint8_t*source_row=source_copy?source_copy+(size_t)row*source_row_bytes:
				(const uint8_t*)layer->buffer+
				(source_y+row)*layer->info.stride+source_x*source_bytes;
			uint8_t*dest_row=(uint8_t*)output->buffer+
				(dest_y+row)*output->stride+dest_x*output_bytes;
			if(((uintptr_t)source_row|(uintptr_t)dest_row)&3U){
				for(uint64_t column=0;column<width;column++){
					uint32_t pixel;
					memcpy(&pixel,source_row+column*4U,4);
					pixel=__builtin_bswap32(pixel);
					memcpy(dest_row+column*4U,&pixel,4);
				}
			}else{
				const uint32_t*source=(const uint32_t*)source_row;
				uint32_t*dest=(uint32_t*)dest_row;
				for(uint64_t column=0;column<width;column++)
					dest[column]=__builtin_bswap32(source[column]);
			}
		}
		free(source_copy);
		RET(0);
	}
	for(uint64_t row=0;row<height;row++){
		const uint8_t*source_row=source_copy?source_copy+(size_t)row*source_row_bytes:
			(const uint8_t*)layer->buffer+
			(source_y+row)*layer->info.stride+source_x*source_bytes;
		uint8_t*dest_row=(uint8_t*)output->buffer+
			(dest_y+row)*output->stride+dest_x*output_bytes;
		r=color_convert(
			(size_t)width,1,layer->info.format,source_row,output->format,dest_row,NULL
		);
		if(r)break;
	}
	free(source_copy);
	return r;
}

static int compositor_blend_scaled(
	screen*output,const display_layer_view*layer,const area*dirty,
	const display_layer_geometry*geometry
){
	uint64_t rel_x,rel_y,dest_x,dest_y,width,height;
	size_t source_bytes,output_bytes;
	uint8_t*row_buf=NULL;
	color source[COMPOSITOR_CHUNK_PIXELS],dest[COMPOSITOR_CHUNK_PIXELS];
	bool has_alpha;
	int r=0;
	if(!compositor_axis_clip(layer->info.state.x,geometry->destination_width,output->width,
		dirty->s.x,dirty->d.x,&rel_x,&dest_x,&width)||
		!compositor_axis_clip(layer->info.state.y,geometry->destination_height,output->height,
		dirty->s.y,dirty->d.y,&rel_y,&dest_y,&height))RET(0);
	source_bytes=color_format_bytes(layer->info.format);
	output_bytes=color_format_bytes(output->format);
	if(unlikely(!source_bytes||!output_bytes||width>SIZE_MAX/source_bytes))RET(ENOTSUP);
	if(!(row_buf=malloc((size_t)width*source_bytes)))RET(ENOMEM);
	uint64_t radius=MIN((uint64_t)layer->info.state.corner_radius,
		MIN(geometry->destination_width,geometry->destination_height)/2U);
	has_alpha=!layer->info.state.opaque&&
		compositor_format_has_alpha(layer->info.format);
	for(uint64_t row=0;row<height;row++){
		uint64_t ly=rel_y+row;
		uint64_t inset=0,lx0,lx1,col_start,col_end;
		if(radius&&ly<radius)inset=compositor_corner_inset(radius,ly);
		else if(radius&&ly>=geometry->destination_height-radius)
			inset=compositor_corner_inset(radius,geometry->destination_height-1U-ly);
		lx0=inset;
		lx1=geometry->destination_width-inset;
		if(lx0>=lx1||rel_x+width<=lx0||rel_x>=lx1)continue;
		col_start=lx0>rel_x?lx0-rel_x:0;
		col_end=MIN(width,lx1-rel_x);
		uint64_t sy=geometry->source_y+
			(ly*geometry->source_height)/geometry->destination_height;
		const uint8_t*src_row=(const uint8_t*)layer->buffer+sy*layer->info.stride;
		uint8_t*dst_row=(uint8_t*)output->buffer+(dest_y+row)*output->stride+dest_x*output_bytes;
		for(uint64_t col=col_start;col<col_end;col++){
			uint64_t sx=geometry->source_x+
				((rel_x+col)*geometry->source_width)/geometry->destination_width;
			memcpy(row_buf+(size_t)col*source_bytes,src_row+sx*source_bytes,source_bytes);
		}
		for(uint64_t col=col_start;col<col_end;col+=COMPOSITOR_CHUNK_PIXELS){
			size_t count=(size_t)MIN(col_end-col,(uint64_t)COMPOSITOR_CHUNK_PIXELS);
			r=color_convert(count,1,layer->info.format,row_buf+col*source_bytes,
				FORMAT_ARGB8888,source,NULL);
			if(r)goto out;
			r=color_convert(count,1,output->format,dst_row+col*output_bytes,
				FORMAT_ARGB8888,dest,NULL);
			if(r)goto out;
			for(size_t i=0;i<count;i++){
				uint16_t alpha=has_alpha?source[i].alpha:255;
				alpha=(uint16_t)((alpha*layer->info.state.opacity+127)/255);
				dest[i].red=compositor_blend_channel(source[i].red,dest[i].red,alpha);
				dest[i].green=compositor_blend_channel(source[i].green,dest[i].green,alpha);
				dest[i].blue=compositor_blend_channel(source[i].blue,dest[i].blue,alpha);
				dest[i].alpha=255;
			}
			r=color_convert(count,1,FORMAT_ARGB8888,dest,output->format,
				dst_row+col*output_bytes,NULL);
			if(r)goto out;
		}
	}
out:
	free(row_buf);
	return r;
}

static int compositor_blend_layer(
	screen*output,const display_layer_view*layer,const area*dirty
){
	color source[COMPOSITOR_CHUNK_PIXELS],dest[COMPOSITOR_CHUNK_PIXELS];
	uint64_t source_x,source_y,dest_x,dest_y,width,height;
	size_t source_bytes,output_bytes,required,source_row_bytes=0;
	uint8_t*source_copy=NULL;
	bool has_alpha,x_visible,y_visible,overlap;
	display_layer_geometry geometry;
	int alpha_byte,r;
	CHKRET(compositor_geometry_normalized(layer,&geometry));
	if(!layer->info.state.visible||!layer->info.state.opacity)RET(0);
	if(unlikely(!layer->buffer))RET(EINVAL);
	r=screen_required_size(layer->info.width,layer->info.height,layer->info.stride,layer->info.format,&required);
	if(unlikely(r||required>layer->info.buffer_size))RET(EINVAL);
	CHKRET(gfx_bo_cpu_acquire(layer->bo));
	CHKRET(screen_prepare_cpu_locked(output));
	if(compositor_geometry_scaled(&geometry))
		return compositor_blend_scaled(output,layer,dirty,&geometry);
	if(compositor_layer_opaque(layer)){
		area body,strip;
		uint64_t edge;
		if(!layer->info.state.corner_radius)
			return compositor_copy_opaque(output,layer,dirty);
		/*
		 * Split the rounded layer: everything above the corner strip is
		 * copied, and only the strip goes through the blend below, where
		 * the punched-out corners let the desktop show through.
		 */
		edge=(uint64_t)layer->info.state.y+geometry.destination_height;
		edge=edge>layer->info.state.corner_radius?
			edge-layer->info.state.corner_radius:0;
		body=*dirty,strip=*dirty;
		if(body.d.y>edge)body.d.y=edge;
		if(strip.s.y<edge)strip.s.y=edge;
		if(body.s.y<body.d.y)CHKRET(compositor_copy_opaque(output,layer,&body));
		if(strip.s.y>=strip.d.y)RET(0);
		dirty=&strip;
	}
	x_visible=compositor_axis_clip(layer->info.state.x,geometry.destination_width,output->width,dirty->s.x,dirty->d.x,&source_x,&dest_x,&width);
	y_visible=compositor_axis_clip(layer->info.state.y,geometry.destination_height,output->height,dirty->s.y,dirty->d.y,&source_y,&dest_y,&height);
	if(!x_visible||!y_visible)RET(0);
	source_x+=geometry.source_x;
	source_y+=geometry.source_y;
	source_bytes=color_format_bytes(layer->info.format);
	output_bytes=color_format_bytes(output->format);
	if(unlikely(!source_bytes||!output_bytes))RET(ENOTSUP);
	overlap=compositor_buffers_overlap(
		layer->buffer,layer->info.buffer_size,output->buffer,output->buffer_size
	);
	if(overlap){
		if(width>SIZE_MAX/source_bytes)RET(EOVERFLOW);
		source_row_bytes=(size_t)width*source_bytes;
		if(height>SIZE_MAX/source_row_bytes)RET(EOVERFLOW);
		if(unlikely(!(source_copy=malloc(source_row_bytes*(size_t)height))))RET(ENOMEM);
		for(uint64_t row=0;row<height;row++)memcpy(
			source_copy+(size_t)row*source_row_bytes,
			(const uint8_t*)layer->buffer+
			(source_y+row)*layer->info.stride+source_x*source_bytes,
			source_row_bytes
		);
	}
	has_alpha=(!layer->info.state.opaque||layer->info.state.corner_radius)&&
		compositor_format_has_alpha(layer->info.format);
	alpha_byte=layer->info.format==output->format?
		compositor_alpha_byte(output->format):-1;
	for(uint64_t row=0;row<height;row++){
		const uint8_t*source_row=source_copy?source_copy+(size_t)row*source_row_bytes:
			(const uint8_t*)layer->buffer+
			(source_y+row)*layer->info.stride+source_x*source_bytes;
		uint8_t*dest_row=(uint8_t*)output->buffer+
			(dest_y+row)*output->stride+dest_x*output_bytes;
		if(alpha_byte>=0){
			compositor_blend_row_direct(
				dest_row,source_row,(size_t)width,(unsigned)alpha_byte,
				has_alpha,layer->info.state.opacity
			);
			continue;
		}
		for(uint64_t column=0;column<width;column+=COMPOSITOR_CHUNK_PIXELS){
			size_t count=(size_t)MIN(width-column,(uint64_t)COMPOSITOR_CHUNK_PIXELS);
			r=color_convert(
				count,1,layer->info.format,
				source_row+column*source_bytes,FORMAT_ARGB8888,source,NULL
			);
			if(r)goto out;
			r=color_convert(
				count,1,output->format,
				dest_row+column*output_bytes,FORMAT_ARGB8888,dest,NULL
			);
			if(r)goto out;
			for(size_t i=0;i<count;i++){
				uint16_t alpha=has_alpha?source[i].alpha:255;
				alpha=(uint16_t)((alpha*layer->info.state.opacity+127)/255);
				dest[i].red=compositor_blend_channel(source[i].red,dest[i].red,alpha);
				dest[i].green=compositor_blend_channel(source[i].green,dest[i].green,alpha);
				dest[i].blue=compositor_blend_channel(source[i].blue,dest[i].blue,alpha);
				dest[i].alpha=255;
			}
			r=color_convert(
				count,1,FORMAT_ARGB8888,dest,
				output->format,dest_row+column*output_bytes,NULL
			);
			if(r)goto out;
		}
	}
out:
	free(source_copy);
	return r;
}

int display_software_blend(screen*output,const display_layer_view*layer,const area*dirty){
	area clipped;
	int r;
	if(unlikely(!output||!layer||!dirty||!screen_check(output)))RET(EINVAL);
	CHKRET(compositor_geometry_supported(layer,1));
	clipped=*dirty,area_fix(&clipped);
	if(unlikely(clipped.s.x>=output->width||clipped.s.y>=output->height))RET(ERANGE);
	clipped.d.x=MIN(clipped.d.x,output->width);
	clipped.d.y=MIN(clipped.d.y,output->height);
	if(unlikely(clipped.s.x>=clipped.d.x||clipped.s.y>=clipped.d.y))RET(EINVAL);
	r=compositor_gfx2d(output,layer,1,&clipped,false);
	if(r!=ENOTSUP&&r!=EBUSY)return r;
	return compositor_blend_layer(output,layer,&clipped);
}

int display_software_compose(screen*output,const display_layer_view*layers,size_t layer_count,const area*dirty){
	area clipped;
	size_t start;
	int r;
	if(unlikely(!output||!dirty||(layer_count&&!layers)||!screen_check(output)))RET(EINVAL);
	clipped=*dirty,area_fix(&clipped);
	if(unlikely(clipped.s.x>=output->width||clipped.s.y>=output->height))RET(ERANGE);
	clipped.d.x=MIN(clipped.d.x,output->width);
	clipped.d.y=MIN(clipped.d.y,output->height);
	if(unlikely(clipped.s.x>=clipped.d.x||clipped.s.y>=clipped.d.y))RET(EINVAL);
	r=compositor_gfx2d(output,layers,layer_count,&clipped,true);
	if(r!=ENOTSUP&&r!=EBUSY)return r;
	if(!layer_count)return compositor_clear(output,&clipped);
	start=SIZE_MAX;
	for(size_t i=layer_count;i>0;i--){
		area mapped;
		if(!compositor_layer_opaque(&layers[i-1]))continue;
		if(!compositor_layer_cover(output,&layers[i-1],&clipped,&mapped))continue;
		if(compositor_area_contains(&mapped,&clipped)){
			start=i-1;
			break;
		}
	}
	if(start==SIZE_MAX){
		CHKRET(compositor_clear(output,&clipped));
		start=0;
	}
	for(size_t i=start;i<layer_count;i++){
		area dest,cover;
		bool hidden=false;
		if(!compositor_layer_dest(output,&layers[i],&clipped,&dest))continue;
		for(size_t above=i+1;above<layer_count;above++){
			if(!compositor_layer_opaque(&layers[above]))continue;
			if(!compositor_layer_cover(output,&layers[above],&clipped,&cover))continue;
			if(compositor_area_contains(&cover,&dest)){
				hidden=true;
				break;
			}
		}
		if(hidden)continue;
		CHKRET(compositor_blend_layer(output,&layers[i],&clipped));
	}
	RET(0);
}
