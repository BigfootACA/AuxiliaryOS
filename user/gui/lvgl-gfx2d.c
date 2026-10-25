/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"lvgl-gfx2d.h"
#include<draw/lv_draw_private.h>
#include<display/lv_display_private.h>
#include<misc/lv_area_private.h>
#include<core/lv_refr_private.h>
#include<gui/gfx2d-client.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define AUX_GFX_UNIT 2
#define AUX_GFX_FILL_PIXELS SIZE_MAX
#define AUX_GFX_IMAGE_PIXELS 65536U
#define AUX_GFX_LAYER_PIXELS SIZE_MAX

typedef struct aux_gfx_target{
	struct aux_gfx_target*next;
	lv_display_t*display;
	gui_window_client*client;
	gui_gfx_bo dest;
	gui_gfx_bo source;
	void*pixels;
	uint64_t generation;
	bool failed;
}aux_gfx_target;

typedef struct aux_gfx_unit{
	lv_draw_unit_t base;
	aux_gfx_target*targets;
}aux_gfx_unit;

static aux_gfx_unit*unit;

static bool format_ok(lv_color_format_t format){
	return format==LV_COLOR_FORMAT_ARGB8888||format==LV_COLOR_FORMAT_XRGB8888;
}

static size_t task_pixels(const lv_draw_task_t*task){
	int32_t width=lv_area_get_width(&task->_real_area);
	int32_t height=lv_area_get_height(&task->_real_area);
	return width>0&&height>0&&(size_t)width<=SIZE_MAX/(size_t)height?(size_t)width*height:0;
}

static size_t task_minimum(const lv_draw_task_t*task){
	if(task->type==LV_DRAW_TASK_TYPE_FILL)return AUX_GFX_FILL_PIXELS;
	if(task->type==LV_DRAW_TASK_TYPE_LAYER)return AUX_GFX_LAYER_PIXELS;
	return AUX_GFX_IMAGE_PIXELS;
}

static const lv_image_dsc_t*image_source(lv_draw_task_t*task){
	lv_draw_image_dsc_t*d=task->draw_dsc;
	if(task->type==LV_DRAW_TASK_TYPE_LAYER){
		lv_layer_t*layer=(lv_layer_t*)d->src;
		return layer?(const lv_image_dsc_t*)layer->draw_buf:NULL;
	}
	return lv_image_src_get_type(d->src)==LV_IMAGE_SRC_VARIABLE?d->src:NULL;
}

static aux_gfx_target*target_find(aux_gfx_unit*u,lv_layer_t*layer){
	for(aux_gfx_target*target=u->targets;target;target=target->next)
		if(target->display->layer_head==layer)return target;
	return NULL;
}

static bool supported(aux_gfx_unit*u,lv_layer_t*layer,lv_draw_task_t*task){
	lv_draw_dsc_base_t*base=task->draw_dsc;
	aux_gfx_target*target=target_find(u,layer);
	if(!base||!base->layer||!format_ok(base->layer->color_format)||
		!target||target->failed||!layer->draw_buf||
		task_pixels(task)<task_minimum(task))return false;
	if(target->client->info.format!=WINDOW_FORMAT_BGRA8888||
		layer->draw_buf->data!=gui_window_client_pixels(target->client))return false;
	if(task->type==LV_DRAW_TASK_TYPE_FILL){
		lv_draw_fill_dsc_t*d=task->draw_dsc;
		return !d->radius&&d->opa==255&&d->grad.dir==LV_GRAD_DIR_NONE;
	}
	if(task->type!=LV_DRAW_TASK_TYPE_IMAGE&&task->type!=LV_DRAW_TASK_TYPE_LAYER)return false;
	lv_draw_image_dsc_t*d=task->draw_dsc;
	if(d->recolor_opa||d->skew_x||d->skew_y||d->tile||d->clip_radius||
		d->bitmap_mask_src||d->blend_mode!=LV_BLEND_MODE_NORMAL||d->opa!=255)return false;
	if(d->rotation){
		if(d->rotation!=900&&d->rotation!=1800&&d->rotation!=2700)return false;
		if(d->antialias||d->scale_x!=256||d->scale_y!=256)return false;
	}else if(d->scale_x!=256||d->scale_y!=256){
		if(d->antialias||d->pivot.x||d->pivot.y||
			(d->scale_x!=128&&d->scale_x!=64)||
			(d->scale_y!=128&&d->scale_y!=64))return false;
	}
	if(task->type==LV_DRAW_TASK_TYPE_LAYER)return !d->rotation&&d->scale_x==256&&d->scale_y==256;
	const lv_image_dsc_t*source=image_source(task);
	return source&&format_ok(source->header.cf)&&source->header.w&&source->header.h&&
		!(source->header.flags&(LV_IMAGE_FLAGS_COMPRESSED|LV_IMAGE_FLAGS_PREMULTIPLIED));
}

static void target_release(aux_gfx_target*target){
	if(target&&target->dest.id)(void)gui_gfx2d_bo_release(target->client,&target->dest);
	if(target&&target->source.id)(void)gui_gfx2d_bo_release(target->client,&target->source);
}

static aux_gfx_target*target_get(aux_gfx_unit*u,lv_layer_t*layer){
	aux_gfx_target*target=target_find(u,layer);
	gui_window_client*client=target?target->client:NULL;
	if(!target||!client)return NULL;
	if(target->dest.id&&target->client==client&&target->pixels==client->mapping&&
		target->generation==client->mapped_info.generation)return target;
	target_release(target);
	target->dest=(gui_gfx_bo){.shm.fd=-1};
	target->client=client,target->pixels=client->mapping,target->generation=client->mapped_info.generation;
	if(gui_gfx2d_bo_import(client,&client->mapped,client->mapped_info.width,
		client->mapped_info.height,client->mapped_info.stride,FORMAT_BGRA8888,&target->dest)<0){
		return NULL;
	}
	return target;
}

static int32_t evaluate(lv_draw_unit_t*base,lv_draw_task_t*task){
	aux_gfx_unit*u=(aux_gfx_unit*)base;
	lv_layer_t*layer=task->draw_dsc?((lv_draw_dsc_base_t*)task->draw_dsc)->layer:NULL;
	bool ok=u&&layer&&supported(u,layer,task);
	if(ok&&task->preference_score>90)
		task->preferred_draw_unit_id=AUX_GFX_UNIT,task->preference_score=80;
	return 0;
}

static int create_bo(aux_gfx_target*target,gui_gfx_bo*bo,unsigned width,unsigned height){
	return gui_gfx2d_bo_create(target->client,width,height,0,FORMAT_BGRA8888,bo);
}

static int render(aux_gfx_unit*u,lv_layer_t*layer,lv_draw_task_t*task){
	aux_gfx_target*target=target_get(u,layer);
	gui_gfx_bo source={.shm.fd=-1},transformed={.shm.fd=-1};
	gui_gfx2d_list list={0};
	lv_area_t clip,origin=task->area;
	const lv_image_dsc_t*image=NULL;
	lv_draw_image_dsc_t*d=NULL;
	unsigned width,height;
	uint64_t sequence;
	int r=-1;
	if(!target||!lv_area_intersect(&clip,&task->clip_area,&task->_real_area)||
		!lv_area_intersect(&clip,&clip,&layer->buf_area))return -1;
	if(task->type!=LV_DRAW_TASK_TYPE_FILL){
		d=task->draw_dsc,image=image_source(task);
		if(!image||!image->data||!format_ok(image->header.cf)||
			(image->header.flags&(LV_IMAGE_FLAGS_COMPRESSED|LV_IMAGE_FLAGS_PREMULTIPLIED))||
			image->header.stride<image->header.w*4U||
			image->data_size<(size_t)image->header.stride*image->header.h)return -1;
		width=image->header.w,height=image->header.h;
		if(width!=(unsigned)lv_area_get_width(&task->area)||height!=(unsigned)lv_area_get_height(&task->area))return -1;
		if(task->type==LV_DRAW_TASK_TYPE_IMAGE&&image->header.cf==LV_COLOR_FORMAT_ARGB8888)
			for(unsigned y=0;y<height;y++)for(unsigned x=0;x<width;x++)
				if(image->data[y*image->header.stride+x*4+3]!=255)return -1;
		if(d->rotation){
			if(d->rotation==900)origin.x1+=d->pivot.x+d->pivot.y-(int)height+1,origin.y1+=d->pivot.y-d->pivot.x;
			if(d->rotation==1800)origin.x1+=2*d->pivot.x-(int)width+1,origin.y1+=2*d->pivot.y-(int)height+1;
			if(d->rotation==2700)origin.x1+=d->pivot.x-d->pivot.y,origin.y1+=d->pivot.x+d->pivot.y-(int)width+1;
			if(d->rotation!=1800){unsigned swap=width;width=height;height=swap;}
		}else{
			if(width%(256/d->scale_x)||height%(256/d->scale_y))return -1;
			width=width*d->scale_x/256,height=height*d->scale_y/256;
		}
		origin.x2=origin.x1+width-1,origin.y2=origin.y1+height-1;
		if(!lv_area_intersect(&clip,&clip,&origin))return 0;
	}
	width=lv_area_get_width(&clip),height=lv_area_get_height(&clip);
	struct gfx2d_cmd op={.dst=target->dest.id,.to={clip.x1,clip.y1,width,height},.alpha=255};
	if(task->type==LV_DRAW_TASK_TYPE_FILL){
		lv_draw_fill_dsc_t*fill=task->draw_dsc;
		op.op=GFX2D_FILL,op.argb=0xff000000U|lv_color_to_u32(fill->color);
	}else{
		if(target->source.id&&(target->source.width!=image->header.w||target->source.height!=image->header.h))
			if(gui_gfx2d_bo_release(target->client,&target->source)<0)goto out;
		if(!target->source.id&&create_bo(target,&target->source,image->header.w,image->header.h)<0)goto out;
		source=target->source;
		for(unsigned y=0;y<source.height;y++){
			uint8_t*row=(uint8_t*)source.cpu+y*source.stride;
			if(memcmp(row,image->data+y*image->header.stride,source.width*4))
				memcpy(row,image->data+y*image->header.stride,source.width*4);
			if(image->header.cf==LV_COLOR_FORMAT_XRGB8888)for(unsigned x=0;x<source.width;x++)row[x*4+3]=255;
		}
		gui_gfx_bo*input=&source;
		if(d->rotation||d->scale_x!=256||d->scale_y!=256){
			if(create_bo(target,&transformed,lv_area_get_width(&origin),lv_area_get_height(&origin))<0)goto out;
			struct gfx2d_cmd transform={.op=d->rotation?GFX2D_ROTATE:GFX2D_SCALE,
				.src=source.id,.dst=transformed.id,.from={0,0,source.width,source.height},
				.to={0,0,transformed.width,transformed.height},.rotation=d->rotation/10};
			if(gui_gfx2d_record(&list,&transform)<0)goto out;
			input=&transformed;
		}
		op.op=task->type==LV_DRAW_TASK_TYPE_LAYER?GFX2D_BLEND:GFX2D_COPY;
		op.src=input->id,op.from=(struct gfx2d_rect){clip.x1-origin.x1,clip.y1-origin.y1,width,height};
	}
	if(gui_gfx2d_record(&list,&op)<0||gui_gfx2d_submit(target->client,&list,NULL,0,&sequence)<0||
		gui_gfx2d_wait(target->client,sequence,-1)<0)goto out;
	r=0;
out:
	if(transformed.id)(void)gui_gfx2d_bo_release(target->client,&transformed);
	gui_gfx2d_fini(&list);
	return r;
}

static int32_t dispatch(lv_draw_unit_t*base,lv_layer_t*layer){
	aux_gfx_unit*u=(aux_gfx_unit*)base;
	lv_draw_task_t*task=lv_draw_get_next_available_task(layer,NULL,AUX_GFX_UNIT);
	if(!task)return LV_DRAW_UNIT_IDLE;
	errno=0;
	if(!supported(u,layer,task)||render(u,layer,task)<0){
		aux_gfx_target*target=target_find(u,layer);
		if(target&&(errno==EPIPE||errno==ECONNRESET||errno==ENOTCONN||errno==EBADF))target->failed=true;
		task->preferred_draw_unit_id=1,task->preference_score=100;
	}else task->state=LV_DRAW_TASK_STATE_READY;
	lv_draw_dispatch_request();
	return 1;
}

static int32_t destroy(lv_draw_unit_t*base){
	aux_gfx_unit*u=(aux_gfx_unit*)base;
	while(u->targets){
		aux_gfx_target*target=u->targets;
		u->targets=target->next;
		target_release(target);
		free(target);
	}
	if(unit==u)unit=NULL;
	return 0;
}

void aux_lv_gfx2d_display_destroy(void*display){
	if(unit)for(aux_gfx_target**link=&unit->targets;*link;link=&(*link)->next)
		if((*link)->display==display){
			aux_gfx_target*target=*link;
			*link=target->next;
			target_release(target);
			free(target);
			break;
		}
}

void aux_lv_gfx2d_display_attach(void*display,void*client){
	aux_gfx_target*target;
	if(!unit||!display||!client)return;
	for(target=unit->targets;target;target=target->next)if(target->display==display)return;
	if(!(target=calloc(1,sizeof(*target))))return;
	target->display=display,target->client=client,target->dest.shm.fd=-1;
	target->next=unit->targets,unit->targets=target;
}

lv_draw_unit_t*aux_lv_gfx2d_init(void){
	const char*enabled=getenv("AUX_LV_GFX2D");
	if(enabled&&(!strcmp(enabled,"0")||!strcmp(enabled,"off")))return NULL;
	if(unit)return &unit->base;
	if(!(unit=lv_draw_create_unit(sizeof(*unit))))return NULL;
	unit->base.evaluate_cb=evaluate,unit->base.dispatch_cb=dispatch,unit->base.delete_cb=destroy;
	return &unit->base;
}
