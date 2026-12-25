/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Framed window surfaces and client-area presentation.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#define TAG "window-surface"
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/cache.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>
#include<kernel/interaction/display/display.h>
#include<kernel/video/window.h>
#include"window-private.h"

typedef struct window_surface_layout{
	size_t width;
	size_t height;
	size_t stride;
	size_t size;
	size_t allocation_size;
	size_t content_offset;
	size_t bytes;
}window_surface_layout;

#define WINDOW_SURFACE_CORNER_RADIUS 7U
#define WINDOW_SURFACE_RETRY_LIMIT 250U

static bool window_surface_format_has_alpha(color_format format){
	switch(format){
	case FORMAT_RGBA5551:case FORMAT_BGRA5551:
	case FORMAT_ARGB1555:case FORMAT_ABGR1555:
	case FORMAT_RGBA5658:case FORMAT_BGRA5658:
	case FORMAT_ARGB8565:case FORMAT_ABGR8565:
	case FORMAT_ARGB8888:case FORMAT_ABGR8888:
	case FORMAT_BGRA8888:case FORMAT_RGBA8888:
	case FORMAT_ARGB2101010:case FORMAT_ABGR2101010:
	case FORMAT_RGBA1010102:case FORMAT_BGRA1010102:return true;
	default:return false;
	}
}

/*
 * A rounded client surface has alpha punched into its bottom corners so the
 * frame matches the titlebar's rounded top. The layer stays opaque and carries
 * the radius instead: the compositor keeps its copy and culling fast paths
 * above the corner strip and blends only those last rows, which is what made
 * the earlier all-or-nothing rounding cost fifty milliseconds a frame.
 */
bool window_surface_has_transparent_corners(size_t border,color_format format){
	/*
	 * Only bordered windows round: that is exactly the set the window manager
	 * decorates, and it leaves the shell's own full-screen surfaces and the
	 * transparent chrome overlays square.
	 */
	return border!=0&&window_surface_format_has_alpha(format);
}

size_t window_surface_corner_radius(
	size_t width,size_t height,size_t border,color_format format
){
	size_t radius;
	if(!window_surface_has_transparent_corners(border,format))return 0;
	radius=MIN((size_t)WINDOW_SURFACE_CORNER_RADIUS,MIN(width/2U,height/2U));
	return radius;
}

static int window_surface_calculate(
	size_t width,size_t height,size_t border,color_format format,
	window_surface_layout*layout
){
	size_t frame_width,frame_height,bytes,stride,size;
	size_t border_rows,border_columns,offset;
	if(unlikely(!width||!height||!layout))RET(EINVAL);
	bytes=color_format_bytes(format);
	if(unlikely(!bytes))RET(EINVAL);
#if WORD_SIZE==8
	if(unlikely(width>INT64_MAX||height>INT64_MAX))RET(EINVAL);
#endif
	if(unlikely(border>(SIZE_MAX-width)/2||border>(SIZE_MAX-height)/2))RET(EOVERFLOW);
	frame_width=width+border*2;
	frame_height=height+border*2;
	if(unlikely(frame_width>SIZE_MAX/bytes))RET(EOVERFLOW);
#if WORD_SIZE==8
	if(unlikely(frame_width>INT64_MAX||frame_height>INT64_MAX))RET(EOVERFLOW);
#endif
	stride=frame_width*bytes;
	CHKRET(screen_required_size(frame_width,frame_height,stride,format,&size));
	if(unlikely(size>SIZE_MAX-(PAGE_SIZE-1)))RET(EOVERFLOW);
	if(unlikely(border>SIZE_MAX/stride||border>SIZE_MAX/bytes))RET(EOVERFLOW);
	border_rows=border*stride;
	border_columns=border*bytes;
	if(unlikely(border_rows>SIZE_MAX-border_columns))RET(EOVERFLOW);
	offset=border_rows+border_columns;
	*layout=(window_surface_layout){
		.width=frame_width,
		.height=frame_height,
		.stride=stride,
		.size=size,
		.allocation_size=round_up(size,PAGE_SIZE),
		.content_offset=offset,
		.bytes=bytes,
	};
	RET(0);
}

static void window_surface_fill_span(uint8_t*row,size_t start,size_t end,size_t bytes,const uint8_t*pixel){
	for(size_t x=start;x<end;x++)memcpy(row+x*bytes,pixel,bytes);
}

static int window_surface_storage(window_surface_layout*layout,color_format format,gfx_bo**bo,void**buffer){
	int r=ENOTSUP;
	*bo=NULL;
	if(layout->width<=UINT32_MAX&&layout->height<=UINT32_MAX)
		r=gfx_bo_create_private(layout->width,layout->height,layout->stride,format,bo);
	if(!r){
		*buffer=(*bo)->cpu;
		layout->allocation_size=(*bo)->size;
		return 0;
	}
	if(r!=ENOTSUP&&r!=EOVERFLOW)return r;
	*buffer=memalign(PAGE_SIZE,layout->allocation_size);
	return *buffer?0:ENOMEM;
}

static void window_surface_free(void*buffer,gfx_bo*bo){
	if(bo)gfx_bo_put(bo);
	else free(buffer);
}

static int window_surface_draw_border(
	void*buffer,const window_surface_layout*layout,size_t border,
	color_format format,color border_color
){
	uint8_t pixel[4];
	if(!border)RET(0);
	if(unlikely(!buffer||!layout||layout->bytes>sizeof(pixel)))RET(EINVAL);
	CHKRET(color_gen_pixel(format,border_color,pixel));
	for(size_t y=0;y<layout->height;y++){
		uint8_t*row=(uint8_t*)buffer+y*layout->stride;
		if(y<border||y>=layout->height-border)
			window_surface_fill_span(row,0,layout->width,layout->bytes,pixel);
		else{
			window_surface_fill_span(row,0,border,layout->bytes,pixel);
			window_surface_fill_span(row,layout->width-border,layout->width,layout->bytes,pixel);
		}
	}
	RET(0);
}

static int window_surface_round_bottom_corners(
	void*buffer,const window_surface_layout*layout,size_t border,
	color_format format,gfx_bo*bo
){
	uint8_t transparent[4];
	cache_range ranges[WINDOW_SURFACE_CORNER_RADIUS*2U];
	size_t count=0;
	size_t radius;
	int64_t diameter,radius_squared;
	if(!window_surface_has_transparent_corners(border,format))RET(0);
	if(unlikely(!buffer||!layout||layout->bytes>sizeof(transparent)))RET(EINVAL);
	radius=window_surface_corner_radius(
		layout->width,layout->height,border,format
	);
	if(!radius)RET(0);
	if(bo&&bo->cpu_error)return bo->cpu_error;
	CHKRET(color_gen_pixel(format,color_gen_argb(0,0,0,0),transparent));
	if(bo&&bo->gpu_dirty)for(size_t distance=0;distance<radius;distance++){
		uint8_t*row=(uint8_t*)buffer+(layout->height-1U-distance)*layout->stride;
		ranges[count++]=(cache_range){row,radius*layout->bytes};
		ranges[count++]=(cache_range){row+(layout->width-radius)*layout->bytes,radius*layout->bytes};
	}
	if(count)cache_inv_ranges(ranges,count);
	diameter=(int64_t)radius*2;
	radius_squared=diameter*diameter;
	for(size_t distance=0;distance<radius;distance++){
		size_t y=layout->height-1U-distance;
		int64_t dy=(int64_t)distance*2+1-diameter;
		uint8_t*row=(uint8_t*)buffer+y*layout->stride;
		for(size_t x=0;x<radius;x++){
			int64_t dx=(int64_t)x*2+1-diameter;
			if(dx*dx+dy*dy<=radius_squared)continue;
			memcpy(row+x*layout->bytes,transparent,layout->bytes);
			memcpy(
				row+(layout->width-1U-x)*layout->bytes,
				transparent,layout->bytes
			);
		}
	}
	if(count)cache_wb_inv_ranges(ranges,count);
	RET(0);
}

static int window_content_prepare_cpu(screen*scr){
	return gfx_bo_cpu_acquire(((window*)scr)->bo);
}

static int window_content_map_area(window*win,const area*source,area*frame){
	area clipped;
	if(unlikely(!win||!source||!frame))RET(EINVAL);
	clipped=*source;
	area_fix(&clipped);
	clipped.d.x=MIN(clipped.d.x,win->content.width);
	clipped.d.y=MIN(clipped.d.y,win->content.height);
	if(unlikely(clipped.s.x>=clipped.d.x||clipped.s.y>=clipped.d.y))RET(ERANGE);
	*frame=(area){
		{clipped.s.x+win->border_width,clipped.s.y+win->border_width},
		{clipped.d.x+win->border_width,clipped.d.y+win->border_width},
	};
	RET(0);
}

static int window_content_flush(screen*scr,const area*dirty){
	int r;
	area frame;
	window_surface_layout layout;
	display_layer*layer;
	screen*layer_screen;
	window*win=(window*)scr;
	window_compositor*compositor=win?win->compositor:NULL;
	if(unlikely(!win||&win->content!=scr||!dirty))RET(EINVAL);
	if((r=window_begin_commit(compositor,win,&layer))!=0)return r;
	r=window_surface_calculate(
		win->content.width,win->content.height,win->border_width,
		win->content.format,&layout
	);
	if(!r)r=window_surface_round_bottom_corners(
		win->buffer,&layout,win->border_width,win->content.format,win->bo
	);
	if(!r&&(r=window_content_map_area(win,dirty,&frame))==0){
		layer_screen=display_layer_get_screen(layer);
		if(!layer_screen)r=ENODEV;
		else{
			r=screen_mark_dirty(layer_screen,&frame);
			if(!r)r=display_layer_refresh(layer);
			display_put_screen(layer_screen);
		}
	}
	window_end_commit(compositor);
	return r;
}

static int window_surface_prepare_storage(
	size_t width, size_t height, size_t border,
	color_format format, color border_color,
	window_surface_prepared *prepared
)
{
	window_surface_layout layout;
	gfx_bo *bo = NULL;
	void *buffer = NULL;
	int r;

	if (unlikely(!prepared))
		RET(EINVAL);
	memzero(prepared, sizeof(*prepared));
	CHKRET(window_surface_calculate(width, height, border, format, &layout));
	CHKRET(window_surface_storage(&layout, format, &bo, &buffer));
	/* Fresh shmem pages from gfx_bo_create_private() are already zeroed. */
	if (!bo)
		memzero(buffer, layout.allocation_size);
	r = window_surface_draw_border(buffer, &layout, border, format, border_color);
	if (r)
		goto fail;
	r = window_surface_round_bottom_corners(buffer, &layout, border, format, bo);
	if (r)
		goto fail;
	*prepared = (window_surface_prepared){
		.buffer = buffer,
		.bo = bo,
		.width = layout.width,
		.height = layout.height,
		.stride = layout.stride,
		.size = layout.size,
		.allocation_size = layout.allocation_size,
		.content_offset = layout.content_offset,
		.bytes = layout.bytes,
		.border_width = border,
		.format = format,
		.border_color = border_color,
	};
	RET(0);
fail:
	window_surface_free(buffer, bo);
	return r;
}

int window_surface_alloc_prepared(
	const window_config *config, window_surface_prepared *prepared
)
{
	if (unlikely(!config || !prepared))
		RET(EINVAL);
	return window_surface_prepare_storage(
		config->width, config->height, config->border_width,
		config->format, config->border_color, prepared
	);
}

void window_surface_release_prepared(window_surface_prepared *prepared)
{
	if (!prepared)
		return;
	window_surface_free(prepared->buffer, prepared->bo);
	memzero(prepared, sizeof(*prepared));
}

int window_surface_attach(
	window *win, const window_config *config,
	const display_layer_state *state, window_surface_prepared *prepared
)
{
	int r;

	if (unlikely(!win || !config || !state || !win->compositor || !prepared ||
		     !prepared->buffer))
		RET(EINVAL);
	r = screen_init(
		&win->content, (uint8_t *)prepared->buffer + prepared->content_offset,
		prepared->allocation_size - prepared->content_offset,
		config->width, config->height,
		prepared->stride, config->format
	);
	if (r)
		return r;
	win->content.flush = window_content_flush;
	win->content.prepare_cpu = window_content_prepare_cpu;
	if (prepared->bo)
		r = display_layer_create_bo(
			win->compositor->display, &win->layer,
			DISPLAY_LAYER_ID_AUTO, prepared->bo, state
		);
	else
		r = display_layer_create_with_state(
			win->compositor->display, &win->layer,
			DISPLAY_LAYER_ID_AUTO, prepared->buffer,
			prepared->allocation_size, prepared->width,
			prepared->height, prepared->stride, config->format, state
		);
	if (r) {
		memzero(&win->content, sizeof(win->content));
		return r;
	}
	win->buffer = prepared->buffer;
	win->bo = prepared->bo;
	win->buffer_size = prepared->allocation_size;
	win->border_width = config->border_width;
	win->border_color = config->border_color;
	memzero(prepared, sizeof(*prepared));
	RET(0);
}

int window_surface_create(window *win, const window_config *config,
			  const display_layer_state *state)
{
	window_surface_prepared prepared = { 0 };
	int r;

	if (unlikely(!win || !config || !state || !win->compositor))
		RET(EINVAL);
	CHKRET(window_surface_alloc_prepared(config, &prepared));
	r = window_surface_attach(win, config, state, &prepared);
	if (r)
		window_surface_release_prepared(&prepared);
	return r;
}

void window_surface_free_detached(void *buffer, gfx_bo *bo)
{
	window_surface_free(buffer, bo);
}

int window_surface_destroy_detach(window *win, void **old_buffer, gfx_bo **old_bo)
{
	int r;
	uintn_t flags;

	if (old_buffer)
		*old_buffer = NULL;
	if (old_bo)
		*old_bo = NULL;
	if (unlikely(!win || !win->layer || !win->buffer))
		RET(EINVAL);
	flags = spinlock_lock_irqsave(&win->content.lock);
	if (unlikely(win->content.changing || win->content.flushing))
		r = EBUSY;
	else {
		screen_set_changing_locked(&win->content, true);
		r = 0;
	}
	spinlock_unlock_irqrestore(&win->content.lock, flags);
	if (r)
		return r;
	r = display_layer_destroy(win->layer);
	if (r) {
		flags = spinlock_lock_irqsave(&win->content.lock);
		screen_set_changing_locked(&win->content, false);
		spinlock_unlock_irqrestore(&win->content.lock, flags);
		return r;
	}
	if (old_buffer)
		*old_buffer = win->buffer;
	if (old_bo)
		*old_bo = win->bo;
	win->bo = NULL;
	win->layer = NULL;
	win->buffer = NULL;
	win->buffer_size = 0;
	return 0;
}

int window_surface_destroy(window *win)
{
	void *old_buffer = NULL;
	gfx_bo *old_bo = NULL;
	int r;

	r = window_surface_destroy_detach(win, &old_buffer, &old_bo);
	if (!r)
		window_surface_free_detached(old_buffer, old_bo);
	return r;
}

int window_surface_upload(
	struct window *win, const void *buffer, size_t buffer_size,
	size_t stride, const area *dirty, gfx_bo *bo, bool swap,
	void **old_buffer_out, gfx_bo **old_bo_out
){
	area clipped,frame;
	window_surface_layout layout;
	size_t bytes,row_bytes,source_offset,destination_offset;
	uintn_t flags,layer_flags;
	screen*layer_screen;
	int r=0;
	if (old_buffer_out)
		*old_buffer_out = NULL;
	if (old_bo_out)
		*old_bo_out = NULL;
	if(unlikely(!win||!buffer||!dirty))RET(EINVAL);
	bytes=color_format_bytes(win->content.format);
	if(unlikely(!bytes||win->content.width>SIZE_MAX/bytes||stride<win->content.width*bytes))RET(EINVAL);
	if(unlikely(win->content.height>SIZE_MAX/stride||buffer_size<win->content.height*stride))RET(EFAULT);
	clipped=*dirty;
	area_fix(&clipped);
	clipped.d.x=MIN(clipped.d.x,win->content.width);
	clipped.d.y=MIN(clipped.d.y,win->content.height);
	if(unlikely(clipped.s.x>=clipped.d.x||clipped.s.y>=clipped.d.y))RET(ERANGE);
	CHKRET(window_content_map_area(win,&clipped,&frame));
	if(unlikely(clipped.s.x>SIZE_MAX/bytes||clipped.d.x>SIZE_MAX/bytes))RET(EOVERFLOW);
	row_bytes=(clipped.d.x-clipped.s.x)*bytes;
	if(unlikely(clipped.d.y>SIZE_MAX/stride))RET(EOVERFLOW);
	if(swap&&!win->border_width&&!win->cpu_exposed&&bo&&bo->uncached&&
		bo->width==win->content.width&&bo->height==win->content.height&&
		bo->stride==win->content.stride&&bo->format==win->content.format&&
		bo->size>=win->content.height*win->content.stride){
		flags=spinlock_lock_irqsave(&win->content.lock);
		if(unlikely(win->content.changing||win->content.flushing))r=EBUSY;
		else screen_set_changing_locked(&win->content,true);
		spinlock_unlock_irqrestore(&win->content.lock,flags);
		if(r)return r;
		r=display_layer_swap_bo(win->layer,bo,&frame);
		if(r){
			flags=spinlock_lock_irqsave(&win->content.lock);
			screen_set_changing_locked(&win->content,false);
			spinlock_unlock_irqrestore(&win->content.lock,flags);
			return r;
		}
		gfx_bo*old_bo=NULL;
		void*old_buffer=NULL;
		if(win->bo!=bo)gfx_bo_get(bo);
		flags=spinlock_lock_irqsave(&win->content.lock);
		if(win->bo!=bo){
			old_bo=win->bo;
			old_buffer=win->buffer;
			win->bo=bo;
			win->buffer=bo->cpu;
			win->buffer_size=bo->size;
			win->content.buffer=bo->cpu;
			win->content.buffer_size=bo->size;
			win->content.generation++;
		}
		r=screen_mark_dirty_locked(&win->content,&clipped);
		screen_set_changing_locked(&win->content,false);
		spinlock_unlock_irqrestore(&win->content.lock,flags);
		if (old_bo || old_buffer) {
			if (old_buffer_out && old_bo_out) {
				*old_buffer_out = old_buffer;
				*old_bo_out = old_bo;
			} else {
				window_surface_free(old_buffer, old_bo);
			}
		}
		return r;
	}
	if(unlikely(!(layer_screen=display_layer_get_screen(win->layer))))RET(ENODEV);
	layer_flags=spinlock_lock_irqsave(&layer_screen->lock);
	if(unlikely(layer_screen->changing||layer_screen->flushing))r=EBUSY;
	else screen_set_changing_locked(layer_screen,true);
	spinlock_unlock_irqrestore(&layer_screen->lock,layer_flags);
	if(r){
		display_put_screen(layer_screen);
		return r;
	}
	flags=spinlock_lock_irqsave(&win->content.lock);
	if(unlikely(win->content.changing||win->content.flushing))r=EBUSY;
	else screen_set_changing_locked(&win->content,true);
	spinlock_unlock_irqrestore(&win->content.lock,flags);
	if(r)goto out_layer;
	display_layer_end_solid(win->layer);
	if(bo&&win->bo){
		gfx2d_op op={.src=bo,.dst=win->bo,.cmd={.op=GFX2D_COPY,
			.from={clipped.s.x,clipped.s.y,clipped.d.x-clipped.s.x,clipped.d.y-clipped.s.y},
			.to={frame.s.x,frame.s.y,frame.d.x-frame.s.x,frame.d.y-frame.s.y}}};
		r=gfx2d_accelerate_batch(&op,1);
		if((r==ENOTSUP||r==EBUSY)&&!bo->uncached)r=gfx2d_cpu_exec(&op);
	}else if(bo&&bo->uncached)r=ENOTSUP;
	else if(!(r=gfx_bo_cpu_acquire(win->bo)))for(size_t y=clipped.s.y;y<clipped.d.y;y++){
		source_offset=y*stride+clipped.s.x*bytes;
		destination_offset=y*win->content.stride+clipped.s.x*bytes;
		memcpy((uint8_t*)win->content.buffer+destination_offset,(const uint8_t*)buffer+source_offset,row_bytes);
	}
	if(!r&&(r=window_surface_calculate(
		win->content.width,win->content.height,win->border_width,
		win->content.format,&layout
	))==0)r=window_surface_round_bottom_corners(
		win->buffer,&layout,win->border_width,win->content.format,win->bo
	);
	flags=spinlock_lock_irqsave(&win->content.lock);
	if(!r)r=screen_mark_dirty_locked(&win->content,&clipped);
	screen_set_changing_locked(&win->content,false);
	spinlock_unlock_irqrestore(&win->content.lock,flags);
	out_layer:
	layer_flags=spinlock_lock_irqsave(&layer_screen->lock);
	if(!r)r=screen_mark_dirty_locked(layer_screen,&frame);
	screen_set_changing_locked(layer_screen,false);
	spinlock_unlock_irqrestore(&layer_screen->lock,layer_flags);
	display_put_screen(layer_screen);
	return r;
}

int window_surface_snapshot(
	window*win,void*buffer,size_t buffer_size,size_t width,size_t height,
	size_t stride,color_format format,uint64_t*frame
){
	color_convertor_arg alpha={.add_alpha=true,.alpha=UINT8_MAX};
	color_convertor_arg*argument=NULL;
	const uint8_t*source_buffer=NULL;
	uint8_t*converted=NULL;
	size_t*x_map=NULL;
	color_format source_format=FORMAT_NONE;
	size_t source_width=0,source_height=0,source_stride=0,source_buffer_size=0,border=0;
	size_t source_required,output_bytes,row_size,required;
	uint64_t captured_frame=0;
	gfx_bo*source_bo=NULL;
	uintn_t flags;
	bool flushing=false,direct_copy=false;
	int r=0;
	if(unlikely(!win||!buffer||!width||!height||!stride))RET(EINVAL);
	output_bytes=color_format_bytes(format);
	if(unlikely(!output_bytes||width>SIZE_MAX/output_bytes))RET(EINVAL);
	row_size=width*output_bytes;
	if(unlikely(stride<row_size||height>SIZE_MAX/stride))RET(EOVERFLOW);
	required=height*stride;
	if(unlikely(buffer_size<required))RET(ENOSPC);
	flags=spinlock_lock_irqsave(&win->content.lock);
	if(unlikely(win->content.changing||win->content.flushing))r=EBUSY;
	else{
		screen_set_flushing_locked(&win->content,true);
		flushing=true;
		source_buffer=win->content.buffer;
		source_width=win->content.width;
		source_height=win->content.height;
		source_stride=win->content.stride;
		source_buffer_size=win->content.buffer_size;
		source_format=win->content.format;
		captured_frame=win->content.frame;
		border=win->border_width;
		source_bo=win->bo;
	}
	spinlock_unlock_irqrestore(&win->content.lock,flags);
	if(r)goto out;
	if(source_bo&&source_bo->format==FORMAT_BGRA8888&&format==FORMAT_BGRA8888&&
		source_width>0&&source_height>0&&
		source_width<=16384U&&source_height<=16384U&&
		width<=16384U&&height<=16384U&&
		border<=16384U-source_width&&border<=16384U-source_height&&
		border+source_width<=source_bo->width&&border+source_height<=source_bo->height){
		gfx_bo*dst_bo=NULL;
		if(gfx_bo_create_cached((uint32_t)width,(uint32_t)height,0,format,&dst_bo)==0){
			gfx2d_op op={
				.src=source_bo,
				.dst=dst_bo,
				.cmd={
					.op=GFX2D_SCALE,
					.from={(uint32_t)border,(uint32_t)border,
						(uint32_t)source_width,(uint32_t)source_height},
					.to={0,0,(uint32_t)width,(uint32_t)height},
					.alpha=255U,
					.flags=GFX2D_BILINEAR,
				},
			};
			if(gfx2d_accelerate_batch(&op,1)==0&&gfx_bo_cpu_acquire(dst_bo)==0){
				for(size_t y=0;y<height;y++)
					memcpy((uint8_t*)buffer+y*stride,
						(const uint8_t*)dst_bo->cpu+y*dst_bo->stride,row_size);
				gfx_bo_put(dst_bo);
				if(frame)*frame=captured_frame;
				goto release;
			}
			gfx_bo_put(dst_bo);
		}
	}
	if((r=gfx_bo_cpu_acquire(win->bo)))goto release;
	if(unlikely(!source_buffer||!source_width||!source_height||
		source_width>SIZE_MAX/output_bytes)){
		r=EINVAL;
		goto release;
	}
	if((r=screen_required_size(
		source_width,source_height,source_stride,source_format,&source_required
	))!=0)goto release;
	if(unlikely(source_required>source_buffer_size)){
		r=EFAULT;
		goto release;
	}
	direct_copy=source_format==format&&window_surface_format_has_alpha(source_format);
	if(!(direct_copy&&width==source_width)){
		if(!(direct_copy&&output_bytes==sizeof(uint32_t))){
			converted=malloc(source_width*output_bytes);
			if(unlikely(!converted)){
				r=ENOMEM;
				goto release;
			}
		}
		x_map=malloc(width*sizeof(*x_map));
		if(unlikely(!x_map)){
			r=ENOMEM;
			goto release;
		}
		for(size_t x=0;x<width;x++)
			x_map[x]=(x/width)*source_width+(x%width)*source_width/width;
	}
	if(!window_surface_format_has_alpha(source_format))argument=&alpha;
	for(size_t y=0;y<height&&!r;y++){
		size_t source_y=(y/height)*source_height+(y%height)*source_height/height;
		const uint8_t*source=source_buffer+source_y*source_stride;
		uint8_t*destination=(uint8_t*)buffer+y*stride;
		if(direct_copy&&width==source_width){
			memcpy(destination,source,row_size);
			continue;
		}
		if(direct_copy&&output_bytes==sizeof(uint32_t)){
			const uint32_t*src32=(const uint32_t*)source;
			uint32_t*dst32=(uint32_t*)destination;
			for(size_t x=0;x<width;x++)dst32[x]=src32[x_map[x]];
			continue;
		}
		if(direct_copy){
			memcpy(converted,source,source_width*output_bytes);
		}else{
			r=color_convert(
				source_width,1,source_format,source,
				format,converted,argument
			);
			if(r)break;
		}
		if(output_bytes==sizeof(uint32_t)){
			const uint32_t*src32=(const uint32_t*)converted;
			uint32_t*dst32=(uint32_t*)destination;
			for(size_t x=0;x<width;x++)dst32[x]=src32[x_map[x]];
		}else{
			for(size_t x=0;x<width;x++)
				memcpy(destination+x*output_bytes,
					converted+x_map[x]*output_bytes,output_bytes);
		}
	}
	if(!r&&frame)*frame=captured_frame;
release:
	if(flushing){
		flags=spinlock_lock_irqsave(&win->content.lock);
		screen_set_flushing_locked(&win->content,false);
		spinlock_unlock_irqrestore(&win->content.lock,flags);
	}
out:
	free(x_map);
	free(converted);
	return r;
}

screen*window_surface_screen(window*win){
	screen*scr=NULL;
	uintn_t flags;
	window_compositor*compositor=win?win->compositor:NULL;
	if(unlikely(!compositor))return NULL;
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(window_valid_locked(win,compositor))scr=&win->content;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return scr;
}

screen*window_get_screen(window*win){
	screen*scr=window_surface_screen(win);
	if(!scr)return NULL;
	uintn_t flags=spinlock_lock_irqsave(&scr->lock);
	int r=scr->changing||scr->flushing?EBUSY:gfx_bo_cpu_acquire(win->bo);
	/* A raw pointer can outlive this call; use conservative transitions. */
	if(!r){
		win->cpu_exposed=true;
		if(win->bo)win->bo->cpu_managed=false;
	}
	spinlock_unlock_irqrestore(&scr->lock,flags);
	if(!r)display_layer_end_solid(win->layer);
	return r?NULL:scr;
}

static int window_surface_replace_locked(
	window *win, size_t width, size_t height, size_t border,
	color border_color, window_surface_prepared *prepared,
	void **detached_buffer, gfx_bo **detached_bo
)
{
	int r;
	void *buffer = NULL;
	gfx_bo *bo = NULL;
	bool borrowed = false;
	area full = {{0, 0}, {width, height}};
	size_t copy_width, copy_height;
	uintn_t flags;
	window_surface_layout layout;
	display_layer_info layer_info;
	display_layer_state layer_state, old_layer_state;
	bool layer_state_changed = false;

	if (detached_buffer)
		*detached_buffer = NULL;
	if (detached_bo)
		*detached_bo = NULL;
	r = window_surface_calculate(width, height, border, win->content.format, &layout);
	if (r)
		return r;
	flags = spinlock_lock_irqsave(&win->content.lock);
	if (unlikely(win->content.changing || win->content.flushing))
		r = EBUSY;
	else
		screen_set_changing_locked(&win->content, true);
	spinlock_unlock_irqrestore(&win->content.lock, flags);
	if (r)
		return r;
	r = gfx_bo_cpu_acquire(win->bo);
	if (r)
		goto restore;
	if (prepared && prepared->buffer &&
	    prepared->width == layout.width && prepared->height == layout.height &&
	    prepared->stride == layout.stride && prepared->border_width == border &&
	    prepared->format == win->content.format &&
	    prepared->border_color.value == border_color.value) {
		buffer = prepared->buffer;
		bo = prepared->bo;
		layout.allocation_size = prepared->allocation_size;
		borrowed = true;
	} else {
		r = window_surface_storage(&layout, win->content.format, &bo, &buffer);
		if (r)
			goto restore;
		if (!bo)
			memzero(buffer, layout.allocation_size);
		r = window_surface_draw_border(buffer, &layout, border,
					       win->content.format, border_color);
		if (r)
			goto restore;
	}
	if (bo && win->cpu_exposed)
		bo->cpu_managed = false;
	copy_width = MIN(width, win->content.width) * layout.bytes;
	copy_height = MIN(height, win->content.height);
	for (size_t y = 0; y < copy_height; y++)
		memcpy(
			(uint8_t *)buffer + layout.content_offset + y * layout.stride,
			(const uint8_t *)win->content.buffer + y * win->content.stride,
			copy_width
		);
	r = window_surface_round_bottom_corners(buffer, &layout, border,
						win->content.format, bo);
	if (r)
		goto restore;
	r = display_layer_get_info(win->layer, &layer_info);
	if (r)
		goto restore;
	old_layer_state = layer_info.state;
	layer_state = old_layer_state;
	layer_state.opaque = layer_state.opacity == 255 && !win->input_ignore;
	/* The rounded strip follows the new size, so republish it here. */
	layer_state.corner_radius = (uint32_t)window_surface_corner_radius(
		layout.width, layout.height, border, win->content.format
	);
	if (layer_state.opaque != old_layer_state.opaque ||
	    layer_state.corner_radius != old_layer_state.corner_radius) {
		r = display_layer_set_state(win->layer, &layer_state);
		if (r)
			goto restore;
		layer_state_changed = true;
	}
	if (bo)
		r = display_layer_set_bo(win->layer, bo);
	else
		r = display_layer_set_surface(
			win->layer, buffer, layout.allocation_size,
			layout.width, layout.height, layout.stride,
			win->content.format, false
		);
	if (r) {
		if (layer_state_changed)
			(void)display_layer_set_state(win->layer, &old_layer_state);
		goto restore;
	}
	flags = spinlock_lock_irqsave(&win->content.lock);
	if (detached_bo)
		*detached_bo = win->bo;
	if (detached_buffer)
		*detached_buffer = win->buffer;
	win->bo = bo;
	win->buffer = buffer;
	win->buffer_size = layout.allocation_size;
	win->border_width = border;
	win->border_color = border_color;
	win->content.buffer = (uint8_t *)buffer + layout.content_offset;
	win->content.buffer_size = layout.allocation_size - layout.content_offset;
	win->content.width = width;
	win->content.height = height;
	win->content.stride = layout.stride;
	win->content.dirty_valid = false;
	win->content.generation++;
	r = screen_mark_dirty_locked(&win->content, &full);
	screen_set_changing_locked(&win->content, false);
	spinlock_unlock_irqrestore(&win->content.lock, flags);
	if (borrowed)
		memzero(prepared, sizeof(*prepared));
	bo = NULL;
	buffer = NULL;
	goto out;
restore:
	flags = spinlock_lock_irqsave(&win->content.lock);
	screen_set_changing_locked(&win->content, false);
	spinlock_unlock_irqrestore(&win->content.lock, flags);
out:
	if (!borrowed)
		window_surface_free(buffer, bo);
	return r;
}

static int window_surface_recolor_locked(window*win,color border_color){
	window_surface_layout layout;
	screen*layer_screen;
	area frame;
	uintn_t flags,layer_flags;
	int r=0;
	if(win->border_color.value==border_color.value)RET(0);
	CHKRET(window_surface_calculate(
		win->content.width,win->content.height,win->border_width,
		win->content.format,&layout
	));
	if(unlikely(!(layer_screen=display_layer_get_screen(win->layer))))RET(ENODEV);
	layer_flags=spinlock_lock_irqsave(&layer_screen->lock);
	if(unlikely(layer_screen->changing||layer_screen->flushing))r=EBUSY;
	else if(unlikely(
		layer_screen->buffer!=win->buffer||
		layer_screen->buffer_size!=win->buffer_size||
		layer_screen->width!=layout.width||layer_screen->height!=layout.height||
		layer_screen->stride!=layout.stride||layer_screen->format!=win->content.format
	))r=EFAULT;
	else screen_set_changing_locked(layer_screen,true);
	spinlock_unlock_irqrestore(&layer_screen->lock,layer_flags);
	if(r)goto out;
	flags=spinlock_lock_irqsave(&win->content.lock);
	if(unlikely(win->content.changing||win->content.flushing))r=EBUSY;
	else screen_set_changing_locked(&win->content,true);
	spinlock_unlock_irqrestore(&win->content.lock,flags);
	if(r)goto release_layer;
	r=gfx_bo_cpu_acquire(win->bo);
	if(!r)r=window_surface_draw_border(
		win->buffer,&layout,win->border_width,
		win->content.format,border_color
	);
	if(!r)r=window_surface_round_bottom_corners(
		win->buffer,&layout,win->border_width,win->content.format,win->bo
	);
	flags=spinlock_lock_irqsave(&win->content.lock);
	if(!r)win->border_color=border_color;
	screen_set_changing_locked(&win->content,false);
	spinlock_unlock_irqrestore(&win->content.lock,flags);
release_layer:
	layer_flags=spinlock_lock_irqsave(&layer_screen->lock);
	if(!r){
		frame=(area){{0,0},{layout.width,layout.height}};
		r=screen_mark_dirty_locked(layer_screen,&frame);
	}
	screen_set_changing_locked(layer_screen,false);
	spinlock_unlock_irqrestore(&layer_screen->lock,layer_flags);
out:
	display_put_screen(layer_screen);
	return r;
}

static int window_surface_update_locked(
	window *win, size_t width, size_t height, size_t border,
	color border_color, window_surface_prepared *prepared,
	void **detached_buffer, gfx_bo **detached_bo
)
{
	if (width == win->content.width && height == win->content.height &&
	    border == win->border_width)
		return window_surface_recolor_locked(win, border_color);
	return window_surface_replace_locked(
		win, width, height, border, border_color,
		prepared, detached_buffer, detached_bo
	);
}

static int window_surface_replace_retry(
	window *win, size_t width, size_t height, size_t border, color border_color
)
{
	window_compositor *compositor;
	window_surface_prepared prepared = { 0 };
	void *old_buffer = NULL;
	gfx_bo *old_bo = NULL;
	area old_area;
	unsigned int spins = 0;
	bool have_old = false;
	bool layer_visible = false;
	bool need_alloc = false;
	color_format format = FORMAT_NONE;
	int r;

	if (win && win->compositor) {
		uintn_t flags = spinlock_lock_irqsave(&win->compositor->lock);

		if (window_valid_locked(win, win->compositor)) {
			format = win->content.format;
			need_alloc = width != win->content.width ||
				     height != win->content.height ||
				     border != win->border_width;
		}
		spinlock_unlock_irqrestore(&win->compositor->lock, flags);
	}
	if (need_alloc) {
		r = window_surface_prepare_storage(
			width, height, border, format, border_color, &prepared
		);
		if (r)
			return r;
	}
	for (;;) {
		r = window_begin_update(win, &compositor);
		if (!r) {
			if (width == win->content.width && height == win->content.height &&
			    border == win->border_width &&
			    border_color.value == win->border_color.value) {
				window_end_update(compositor);
				window_surface_release_prepared(&prepared);
				return 0;
			}
			have_old = false;
			layer_visible = false;
			{
				display_layer_info info;

				r = display_layer_get_info(win->layer, &info);
				if (!r)
					layer_visible = info.state.visible;
			}
			if (!r) {
				r = window_layer_mapped_area(win, &old_area);
				if (r == ERANGE)
					r = 0;
				else if (!r)
					have_old = true;
			}
			if (!r)
				r = window_surface_update_locked(
					win, width, height, border, border_color,
					&prepared, &old_buffer, &old_bo
				);
			if (r)
				window_end_update(compositor);
			else
				window_end_scene_update(compositor);
		}
		if (r != EBUSY || !sched_is_enabled() || spins >= WINDOW_SURFACE_RETRY_LIMIT)
			break;
		task_msleep(1);
		spins++;
	}
	window_surface_release_prepared(&prepared);
	window_surface_free_detached(old_buffer, old_bo);
	if (!r && layer_visible) {
		r = window_refresh_transition(win, have_old ? &old_area : NULL);
		if (r) {
			log_warn("window %u geometry refresh failed: %s", win->id, strerror(r));
			r = 0;
		}
	}
	return r;
}

int window_resize(window*win,size_t width,size_t height){
	if(unlikely(!win||!width||!height))RET(EINVAL);
	return window_surface_replace_retry(
		win,width,height,win->border_width,win->border_color
	);
}

int window_set_border(window*win,size_t width,color border_color){
	if(unlikely(!win))RET(EINVAL);
	return window_surface_replace_retry(
		win,win->content.width,win->content.height,width,border_color
	);
}

static int window_surface_prepare(window*win){
	int r=0;
	area dirty,frame;
	uintn_t flags;
	flags=spinlock_lock_irqsave(&win->content.lock);
	if(unlikely(win->content.changing||win->content.flushing))r=EBUSY;
	else if(!win->content.dirty_valid)r=ENOENT;
	else{
		dirty=win->content.dirty;
		screen_set_flushing_locked(&win->content,true);
	}
	spinlock_unlock_irqrestore(&win->content.lock,flags);
	if(r)return r;
	if((r=window_content_map_area(win,&dirty,&frame))==0){
		screen*layer_screen=display_layer_get_screen(win->layer);
		if(!layer_screen)r=ENODEV;
		else{
			r=screen_mark_dirty(layer_screen,&frame);
			display_put_screen(layer_screen);
		}
	}
	if(r){
		flags=spinlock_lock_irqsave(&win->content.lock);
		screen_set_flushing_locked(&win->content,false);
		spinlock_unlock_irqrestore(&win->content.lock,flags);
	}
	return r;
}

int window_surfaces_prepare(window_compositor*compositor,window***result,size_t*count){
	int r=0;
	size_t capacity,current=0;
	uintn_t flags;
	window**windows=NULL;
	if(result)*result=NULL;
	if(count)*count=0;
	if(unlikely(!compositor||!result||!count))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!compositor->registered||!compositor->committing||!compositor->active_desktop))r=ENODEV;
	else capacity=compositor->active_desktop->window_count;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(r)return r;
	if(capacity>SIZE_MAX/sizeof(*windows))RET(EOVERFLOW);
	if(capacity&&unlikely(!(windows=zalloc(capacity*sizeof(*windows)))))RET(ENOMEM);
	flags=spinlock_lock_irqsave(&compositor->lock);
	for(window*win=compositor->windows;!r&&win;win=win->next)
		if(win->registered&&win->desktop==compositor->active_desktop){
			if(unlikely(current>=capacity))r=EFAULT;
			else windows[current++]=win;
		}
	if(!r&&unlikely(current!=capacity))r=EFAULT;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(r)goto fail;
	current=0;
	for(size_t i=0;i<capacity;i++){
		r=window_surface_prepare(windows[i]);
		if(r==ENOENT){
			r=0;
			continue;
		}
		if(r)goto fail_prepared;
		windows[current++]=windows[i];
	}
	*result=windows,*count=current;
	return 0;
fail_prepared:
	window_surfaces_finish(windows,current,false);
fail:
	free(windows);
	return r;
}

void window_surfaces_finish(window**windows,size_t count,bool committed){
	uintn_t flags;
	for(size_t i=0;i<count;i++){
		window*win=windows[i];
		flags=spinlock_lock_irqsave(&win->content.lock);
		if(committed&&win->content.dirty_valid){
			win->content.dirty_valid=false;
			win->content.frame++;
		}
		screen_set_flushing_locked(&win->content,false);
		spinlock_unlock_irqrestore(&win->content.lock,flags);
	}
}
