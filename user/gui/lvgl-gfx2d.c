/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"lvgl-gfx2d.h"
#include<draw/lv_draw_private.h>
#include<draw/lv_draw_label_private.h>
#include<draw/lv_draw_mask_private.h>
#include<display/lv_display_private.h>
#include<misc/lv_area_private.h>
#include<core/lv_refr_private.h>
#include<gui/gfx2d-client.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define AUX_GFX_UNIT 2
#define FP 65536
#define ATLAS_SIZE 512U
#define CACHE_SIZE 16U

typedef struct aux_gfx_image{
	const void*key;
	gui_gfx_bo bo;
}aux_gfx_image;

typedef struct aux_gfx_glyph{
	struct aux_gfx_glyph*next;
	const lv_font_t*font;
	uint32_t index,x,y,w,h;
}aux_gfx_glyph;

typedef struct aux_gfx_target{
	struct aux_gfx_target*next;
	lv_display_t*display;
	gui_window_client*client;
	gui_gfx_bo dest,scratch,atlas;
	aux_gfx_image images[CACHE_SIZE];
	aux_gfx_glyph*glyphs;
	unsigned image_next,atlas_x,atlas_y,atlas_row;
	void*pixels;
	uint64_t generation,hardware,software;
	aux_lv_gfx2d_stats stats;
	gui_gfx2d_list pending;
	lv_draw_task_t*pending_task[GFX2D_MAX_OPS];
	unsigned pending_tasks;
	bool failed;
}aux_gfx_target;

typedef struct aux_gfx_unit{
	lv_draw_unit_t base;
	aux_gfx_target*targets,*active;
	lv_layer_t*layer;
	lv_draw_task_t*task;
	gui_gfx2d_list list;
	gui_gfx_bo*dest;
	int error;
	struct{
		lv_draw_unit_t*base;
		int32_t(*dispatch)(lv_draw_unit_t*,lv_layer_t*);
	}software[LV_DRAW_SW_DRAW_UNIT_CNT];
	unsigned software_count;
}aux_gfx_unit;

static aux_gfx_unit*unit;

static bool queued(aux_gfx_target*t,lv_draw_task_t*task){
	for(unsigned i=0;i<t->pending_tasks;i++)if(t->pending_task[i]==task)return true;
	return false;
}

static int submit(aux_gfx_target*t,const gui_gfx2d_list*list,unsigned tasks){
	uint64_t seq,hw=0,sw=0;
	int r;
	if(gui_gfx2d_submit(t->client,list,NULL,0,&seq)<0)goto fail;
	r=gui_gfx2d_wait_stats(t->client,seq,-1,&hw,&sw);
	if(r<0&&errno!=EPROTO)goto fail;
	if(!r){
		if(hw>t->hardware&&sw==t->software)t->stats.gpu_tasks+=tasks;
		else t->stats.cpu_tasks+=tasks;
		t->stats.gpu_ops+=hw-t->hardware,t->stats.cpu_ops+=sw-t->software;
		t->hardware=hw,t->software=sw;
	}else t->stats.unknown_tasks+=tasks;
	return 0;
fail:
	t->failed=true,t->stats.unknown_tasks+=tasks;
	return -1;
}

static int flush_target(aux_gfx_target*t){
	if(!t->pending.count)return 0;
	int r=submit(t,&t->pending,t->pending_tasks);
	for(unsigned i=0;i<t->pending_tasks;i++){
		lv_draw_task_t*task=t->pending_task[i];
		if(r<0){
			task->preferred_draw_unit_id=1,task->preference_score=100;
			task->state=LV_DRAW_TASK_STATE_QUEUED;
		}else task->state=LV_DRAW_TASK_STATE_READY;
	}
	gui_gfx2d_reset(&t->pending);
	t->pending_tasks=0;
	lv_draw_dispatch_request();
	return r;
}

static int flush_all(aux_gfx_unit*u){
	int r=0;
	for(aux_gfx_target*t=u->targets;t;t=t->next)if(flush_target(t)<0)r=-1;
	return r;
}

static bool pending_reads(aux_gfx_target*t,const gui_gfx_bo*bo,unsigned x,unsigned y,unsigned w,unsigned h){
	for(size_t i=0;i<t->pending.count;i++){
		const struct gfx2d_cmd*c=&t->pending.ops[i];
		if(c->dst==bo->id)return true;
		if(c->src==bo->id&&x<(uint64_t)c->from.x+c->from.w&&
			c->from.x<(uint64_t)x+w&&y<(uint64_t)c->from.y+c->from.h&&c->from.y<(uint64_t)y+h)return true;
	}
	return false;
}

static bool format_ok(lv_color_format_t format){
	return format==LV_COLOR_FORMAT_ARGB8888||format==LV_COLOR_FORMAT_XRGB8888;
}

static aux_gfx_target*target_find(aux_gfx_unit*u,lv_layer_t*layer){
	while(layer&&layer->parent)layer=layer->parent;
	for(aux_gfx_target*t=u->targets;t;t=t->next)if(t->display->layer_head==layer)return t;
	return NULL;
}

static uint32_t argb(lv_color_t c){return 0xff000000U|lv_color_to_u32(c);}

static uint32_t premul(lv_color_t c,unsigned a){
	return (a<<24)|(((unsigned)c.red*a+127)/255<<16)|
		(((unsigned)c.green*a+127)/255<<8)|((unsigned)c.blue*a+127)/255;
}

static bool grad_ok(const lv_grad_dsc_t*g){
	return g->dir==LV_GRAD_DIR_NONE||((g->dir==LV_GRAD_DIR_HOR||g->dir==LV_GRAD_DIR_VER)&&
		g->stops_count&&g->stops_count<=GFX2D_MAX_STOPS);
}

static bool supported(aux_gfx_unit*u,lv_layer_t*layer,lv_draw_task_t*task){
	aux_gfx_target*t=target_find(u,layer);
	if(!task->draw_dsc||!t||t->failed||!format_ok(layer->color_format))return false;
	switch(task->type){
		case LV_DRAW_TASK_TYPE_FILL:return grad_ok(&((lv_draw_fill_dsc_t*)task->draw_dsc)->grad);
		case LV_DRAW_TASK_TYPE_BORDER:return true;
		case LV_DRAW_TASK_TYPE_BOX_SHADOW:return ((lv_draw_box_shadow_dsc_t*)task->draw_dsc)->width<=64;
		case LV_DRAW_TASK_TYPE_TRIANGLE:return grad_ok(&((lv_draw_triangle_dsc_t*)task->draw_dsc)->bg_grad);
		case LV_DRAW_TASK_TYPE_MASK_RECTANGLE:return true;
		case LV_DRAW_TASK_TYPE_ARC:return !((lv_draw_arc_dsc_t*)task->draw_dsc)->img_src;
		case LV_DRAW_TASK_TYPE_LINE:{
			lv_draw_line_dsc_t*d=task->draw_dsc;
			return !d->dash_width&&!d->dash_gap&&d->blend_mode==LV_BLEND_MODE_NORMAL;
		}
		case LV_DRAW_TASK_TYPE_LABEL:return ((lv_draw_label_dsc_t*)task->draw_dsc)->blend_mode==LV_BLEND_MODE_NORMAL;
		case LV_DRAW_TASK_TYPE_IMAGE:
		case LV_DRAW_TASK_TYPE_LAYER:{
			lv_draw_image_dsc_t*d=task->draw_dsc;
			return !d->skew_x&&!d->skew_y&&!d->tile&&!d->clip_radius&&!d->bitmap_mask_src&&
				d->blend_mode==LV_BLEND_MODE_NORMAL&&d->scale_x>0&&d->scale_y>0&&
				(task->type==LV_DRAW_TASK_TYPE_LAYER||lv_image_src_get_type(d->src)==LV_IMAGE_SRC_VARIABLE);
		}
		default:return false;
	}
}

static int32_t evaluate(lv_draw_unit_t*base,lv_draw_task_t*task){
	aux_gfx_unit*u=(aux_gfx_unit*)base;
	lv_layer_t*layer=task->draw_dsc?((lv_draw_dsc_base_t*)task->draw_dsc)->layer:NULL;
	if(layer&&supported(u,layer,task)&&task->preference_score>80)
		task->preferred_draw_unit_id=AUX_GFX_UNIT,task->preference_score=80;
	return 0;
}

static int bo_get(aux_gfx_target*t,gui_gfx_bo*bo,unsigned w,unsigned h,unsigned format){
	if(bo->id&&(bo->width!=w||bo->height!=h||bo->format!=format)){
		if(flush_target(t)<0)return -1;
		if(gui_gfx2d_bo_release(t->client,bo)<0)return -1;
	}
	return bo->id?0:gui_gfx2d_bo_create(t->client,w,h,0,format,bo);
}

static void rows(void*to,unsigned stride,const void*from,unsigned row,unsigned w,unsigned h){
	for(unsigned y=0;y<h;y++)memcpy((uint8_t*)to+y*stride,(const uint8_t*)from+y*row,w);
}

static gui_gfx_bo*destination(aux_gfx_target*t,lv_layer_t*layer){
	if(!lv_draw_layer_alloc_buf(layer))return NULL;
	gui_window_client*c=t->client;
	if(layer->color_format==LV_COLOR_FORMAT_ARGB8888&&
		layer->draw_buf->data==gui_window_client_pixels(c)&&c->info.format==WINDOW_FORMAT_BGRA8888){
		if(t->dest.id&&(t->pixels!=c->mapping||t->generation!=c->mapped_info.generation)){
			if(flush_target(t)<0)return NULL;
			if(gui_gfx2d_bo_release(c,&t->dest)<0)return NULL;
		}
		if(!t->dest.id){
			if(gui_gfx2d_bo_import(c,&c->mapped,c->mapped_info.width,c->mapped_info.height,
				c->mapped_info.stride,FORMAT_BGRA8888,&t->dest)<0)return NULL;
			t->pixels=c->mapping,t->generation=c->mapped_info.generation;
		}
		return &t->dest;
	}
	unsigned w=lv_area_get_width(&layer->buf_area),h=lv_area_get_height(&layer->buf_area);
	if(flush_target(t)<0)return NULL;
	if(bo_get(t,&t->scratch,w,h,FORMAT_BGRA8888)<0)return NULL;
	rows(t->scratch.cpu,t->scratch.stride,layer->draw_buf->data,layer->draw_buf->header.stride,w*4,h);
	if(layer->color_format==LV_COLOR_FORMAT_XRGB8888)
		for(unsigned y=0;y<h;y++)for(unsigned x=0;x<w;x++)((uint8_t*)t->scratch.cpu)[y*t->scratch.stride+x*4+3]=255;
	return &t->scratch;
}

static bool command(aux_gfx_unit*u,struct gfx2d_cmd*c,const lv_area_t*area){
	lv_area_t clip;
	if(!lv_area_intersect(&clip,&u->task->clip_area,area)||
		!lv_area_intersect(&clip,&clip,&u->layer->buf_area))return false;
	c->dst=u->dest->id,c->alpha=255,c->flags=GFX2D_DST_STRAIGHT;
	c->to=(struct gfx2d_rect){clip.x1-u->layer->buf_area.x1,clip.y1-u->layer->buf_area.y1,
		lv_area_get_width(&clip),lv_area_get_height(&clip)};
	c->paint.box[0]=(area->x1-u->layer->buf_area.x1)*FP;
	c->paint.box[1]=(area->y1-u->layer->buf_area.y1)*FP;
	c->paint.box[2]=lv_area_get_width(area)*FP,c->paint.box[3]=lv_area_get_height(area)*FP;
	return true;
}

static void radius(struct gfx2d_cmd*c,int32_t r){
	int32_t limit=LV_MIN(c->paint.box[2],c->paint.box[3])/2;
	int32_t value=r>=LV_RADIUS_CIRCLE?limit:LV_MIN(r*FP,limit);
	for(unsigned i=0;i<4;i++)c->paint.radius[i]=value;
}

static void gradient(struct gfx2d_cmd*c,const lv_grad_dsc_t*g){
	if(g->dir==LV_GRAD_DIR_NONE)return;
	struct gfx2d_paint*p=&c->paint;
	p->gradient=g->dir==LV_GRAD_DIR_HOR?GFX2D_GRAD_HORIZONTAL:GFX2D_GRAD_VERTICAL;
	p->stop_count=g->stops_count;
	for(unsigned i=0;i<p->stop_count;i++)p->stops[i]=(struct gfx2d_stop){
		(unsigned)g->stops[i].frac*65536/255,premul(g->stops[i].color,g->stops[i].opa)};
}

static int record(aux_gfx_unit*u,const struct gfx2d_cmd*c){
	if(u->error)return -1;
	if(gui_gfx2d_record(&u->list,c)<0){u->error=errno?:EIO;return -1;}
	return 0;
}

static int fill(aux_gfx_unit*u,const lv_draw_fill_dsc_t*d,const lv_area_t*area){
	struct gfx2d_cmd c={.op=GFX2D_ROUND_RECT};
	if(!command(u,&c,area))return 0;
	c.argb=argb(d->color),c.alpha=d->opa;
	radius(&c,d->radius),gradient(&c,&d->grad);
	return record(u,&c);
}

static int image(aux_gfx_unit*u,lv_draw_task_t*task){
	lv_draw_image_dsc_t*d=task->draw_dsc;
	const lv_image_dsc_t*img=d->src;
	if(task->type==LV_DRAW_TASK_TYPE_LAYER){
		lv_layer_t*layer=(lv_layer_t*)d->src;
		img=layer?(const lv_image_dsc_t*)layer->draw_buf:NULL;
	}
	if(!img||!img->data||!format_ok(img->header.cf)||!img->header.w||!img->header.h||
		(img->header.flags&LV_IMAGE_FLAGS_COMPRESSED)||img->header.stride<img->header.w*4U||
		img->data_size<(size_t)img->header.stride*img->header.h)return -1;
	aux_gfx_target*t=u->active;
	for(aux_gfx_target*target=u->targets;target;target=target->next){
		uintptr_t source=(uintptr_t)img->data,destination=(uintptr_t)target->pixels;
		if(target->pending.count&&target->pixels&&
			(source>=destination?source-destination<target->dest.shm.size:destination-source<img->data_size)&&
			flush_target(target)<0)return -1;
	}
	aux_gfx_image*cache=NULL;
	for(unsigned i=0;i<CACHE_SIZE;i++)if(t->images[i].key==img->data){cache=&t->images[i];break;}
	if(!cache)cache=&t->images[t->image_next++%CACHE_SIZE];
	if(bo_get(t,&cache->bo,img->header.w,img->header.h,FORMAT_BGRA8888)<0)return -1;
	cache->key=img->data;
	bool changed=false;
	for(unsigned y=0;y<img->header.h&&!changed;y++)for(unsigned x=0;x<img->header.w;x++){
		uint32_t expected,actual;
		memcpy(&expected,img->data+y*img->header.stride+x*4,4);
		memcpy(&actual,(uint8_t*)cache->bo.cpu+y*cache->bo.stride+x*4,4);
		if(img->header.cf==LV_COLOR_FORMAT_XRGB8888)expected|=0xff000000U;
		if(expected!=actual){changed=true;break;}
	}
	if(changed&&pending_reads(t,&cache->bo,0,0,img->header.w,img->header.h)&&flush_target(t)<0)return -1;
	for(unsigned y=0;y<img->header.h;y++){
		uint8_t*row=(uint8_t*)cache->bo.cpu+y*cache->bo.stride;
		if(memcmp(row,img->data+y*img->header.stride,img->header.w*4))
			memcpy(row,img->data+y*img->header.stride,img->header.w*4);
		if(img->header.cf==LV_COLOR_FORMAT_XRGB8888)for(unsigned x=0;x<img->header.w;x++)row[x*4+3]=255;
	}
	struct gfx2d_cmd c={.op=GFX2D_AFFINE};
	if(!command(u,&c,&task->_real_area))return 0;
	c.src=cache->bo.id,c.from=(struct gfx2d_rect){0,0,img->header.w,img->header.h};
	c.alpha=d->opa;
	if(!(img->header.flags&LV_IMAGE_FLAGS_PREMULTIPLIED))c.flags|=GFX2D_SRC_STRAIGHT;
	if(d->antialias)c.flags|=GFX2D_BILINEAR;
	c.paint.recolor=lv_color_to_u32(d->recolor),c.paint.recolor_alpha=d->recolor_opa;
	int32_t degrees=(d->rotation%3600+3600)%3600,frac=degrees%10;
	int32_t sn=(lv_trigo_sin(degrees/10)*(10-frac)+lv_trigo_sin(degrees/10+1)*frac)/10;
	int32_t cs=(lv_trigo_cos(degrees/10)*(10-frac)+lv_trigo_cos(degrees/10+1)*frac)/10;
	int64_t a=(int64_t)cs*512/d->scale_x,b=(int64_t)sn*512/d->scale_x;
	int64_t e=-(int64_t)sn*512/d->scale_y,f=(int64_t)cs*512/d->scale_y;
	int64_t ox=task->area.x1-u->layer->buf_area.x1+d->pivot.x;
	int64_t oy=task->area.y1-u->layer->buf_area.y1+d->pivot.y;
	int64_t tx=(int64_t)d->pivot.x*FP-a*ox-b*oy,ty=(int64_t)d->pivot.y*FP-e*ox-f*oy;
	if(a<INT32_MIN||a>INT32_MAX||b<INT32_MIN||b>INT32_MAX||e<INT32_MIN||e>INT32_MAX||
		f<INT32_MIN||f>INT32_MAX||tx<INT32_MIN||tx>INT32_MAX||ty<INT32_MIN||ty>INT32_MAX)return -1;
	c.paint.matrix[0]=a,c.paint.matrix[1]=b,c.paint.matrix[2]=tx;
	c.paint.matrix[3]=e,c.paint.matrix[4]=f,c.paint.matrix[5]=ty;
	return record(u,&c);
}

static void glyph(lv_draw_unit_t*base,lv_draw_glyph_dsc_t*g,lv_draw_fill_dsc_t*d,const lv_area_t*area){
	aux_gfx_unit*u=(aux_gfx_unit*)base;
	aux_gfx_target*t=u->active;
	if(u->error)return;
	if(d&&area&&fill(u,d,area)<0)return;
	if(!g)return;
	if(g->format==LV_FONT_GLYPH_FORMAT_NONE){
#if LV_USE_FONT_PLACEHOLDER
		struct gfx2d_cmd c={.op=GFX2D_BORDER};
		if(g->bg_coords&&command(u,&c,g->bg_coords)){
			c.argb=argb(g->color),c.alpha=g->opa,c.paint.width=FP,c.paint.sides=15;
			(void)record(u,&c);
		}
#endif
		return;
	}
	if(g->format<LV_FONT_GLYPH_FORMAT_A1||g->format>LV_FONT_GLYPH_FORMAT_A8||!g->g||!g->glyph_data){
		u->error=ENOTSUP;return;
	}
	const lv_draw_buf_t*buf=g->glyph_data;
	unsigned w=lv_area_get_width(g->letter_coords),h=lv_area_get_height(g->letter_coords);
	if(buf->header.cf!=LV_COLOR_FORMAT_A8||w>ATLAS_SIZE||h>ATLAS_SIZE||buf->header.stride<w){
		u->error=ENOTSUP;return;
	}
	if(!w||!h)return;
	if(bo_get(t,&t->atlas,ATLAS_SIZE,ATLAS_SIZE,FORMAT_A8)<0){u->error=errno;return;}
	aux_gfx_glyph*cached;
	for(cached=t->glyphs;cached;cached=cached->next)
		if(cached->font==g->g->resolved_font&&cached->index==g->g->gid.index&&cached->w==w&&cached->h==h)break;
	if(!cached){
		if(t->atlas_x+w>ATLAS_SIZE)t->atlas_x=0,t->atlas_y+=t->atlas_row,t->atlas_row=0;
		if(t->atlas_y+h>ATLAS_SIZE){u->error=ENOSPC;return;}
		if(!(cached=calloc(1,sizeof(*cached)))){u->error=ENOMEM;return;}
		*cached=(aux_gfx_glyph){.next=t->glyphs,.font=g->g->resolved_font,.index=g->g->gid.index,
			.x=t->atlas_x,.y=t->atlas_y,.w=w,.h=h};
		t->glyphs=cached,t->atlas_x+=w,t->atlas_row=LV_MAX(t->atlas_row,h);
	}
	bool changed=false;
	for(unsigned y=0;y<h&&!changed;y++)changed=memcmp(
		(uint8_t*)t->atlas.cpu+(cached->y+y)*t->atlas.stride+cached->x,
		buf->data+y*buf->header.stride,w)!=0;
	if(changed&&pending_reads(t,&t->atlas,cached->x,cached->y,w,h)&&flush_target(t)<0){u->error=errno;return;}
	rows((uint8_t*)t->atlas.cpu+cached->y*t->atlas.stride+cached->x,t->atlas.stride,
		buf->data,buf->header.stride,w,h);
	struct gfx2d_cmd c={.op=GFX2D_MASK};
	if(!command(u,&c,g->letter_coords))return;
	c.src=t->atlas.id,c.argb=argb(g->color),c.alpha=g->opa;
	c.from=(struct gfx2d_rect){cached->x+c.to.x+u->layer->buf_area.x1-g->letter_coords->x1,
		cached->y+c.to.y+u->layer->buf_area.y1-g->letter_coords->y1,c.to.w,c.to.h};
	(void)record(u,&c);
}

static int shape(aux_gfx_unit*u,lv_draw_task_t*task){
	struct gfx2d_cmd c={0};
	if(!command(u,&c,&task->_real_area))return 0;
	struct gfx2d_paint*p=&c.paint;
	p->box[0]=(task->area.x1-u->layer->buf_area.x1)*FP;
	p->box[1]=(task->area.y1-u->layer->buf_area.y1)*FP;
	p->box[2]=lv_area_get_width(&task->area)*FP,p->box[3]=lv_area_get_height(&task->area)*FP;
	switch(task->type){
		case LV_DRAW_TASK_TYPE_BORDER:{
			lv_draw_border_dsc_t*d=task->draw_dsc;
			c.op=GFX2D_BORDER,c.argb=argb(d->color),c.alpha=d->opa,p->width=d->width*FP;
			if(d->side&LV_BORDER_SIDE_TOP)p->sides|=GFX2D_BORDER_TOP;
			if(d->side&LV_BORDER_SIDE_RIGHT)p->sides|=GFX2D_BORDER_RIGHT;
			if(d->side&LV_BORDER_SIDE_BOTTOM)p->sides|=GFX2D_BORDER_BOTTOM;
			if(d->side&LV_BORDER_SIDE_LEFT)p->sides|=GFX2D_BORDER_LEFT;
			radius(&c,d->radius);break;
		}
		case LV_DRAW_TASK_TYPE_BOX_SHADOW:{
			lv_draw_box_shadow_dsc_t*d=task->draw_dsc;
			c.op=GFX2D_SHADOW,c.argb=argb(d->color),c.alpha=d->opa;
			p->blur=d->width*FP/2,p->spread=d->spread*FP,p->offset[0]=d->ofs_x*FP,p->offset[1]=d->ofs_y*FP;
			if(!d->bg_cover)c.flags|=GFX2D_SHADOW_KNOCKOUT;
			radius(&c,d->radius);break;
		}
		case LV_DRAW_TASK_TYPE_LINE:{
			lv_draw_line_dsc_t*d=task->draw_dsc;
			c.op=GFX2D_LINE,c.argb=argb(d->color),c.alpha=d->opa,p->width=d->width*FP;
			p->point[0]=(d->p1.x-u->layer->buf_area.x1)*FP+FP/2;
			p->point[1]=(d->p1.y-u->layer->buf_area.y1)*FP+FP/2;
			p->point[2]=(d->p2.x-u->layer->buf_area.x1)*FP+FP/2;
			p->point[3]=(d->p2.y-u->layer->buf_area.y1)*FP+FP/2;
			if(d->round_start)c.flags|=GFX2D_ROUND_START;
			if(d->round_end)c.flags|=GFX2D_ROUND_END;
			break;
		}
		case LV_DRAW_TASK_TYPE_TRIANGLE:{
			lv_draw_triangle_dsc_t*d=task->draw_dsc;
			c.op=GFX2D_TRIANGLE,c.argb=argb(d->bg_color),c.alpha=d->bg_opa;
			gradient(&c,&d->bg_grad);
			for(unsigned i=0;i<3;i++)p->point[i*2]=(d->p[i].x-u->layer->buf_area.x1)*FP,
				p->point[i*2+1]=(d->p[i].y-u->layer->buf_area.y1)*FP;
			break;
		}
		case LV_DRAW_TASK_TYPE_MASK_RECTANGLE:{
			lv_draw_mask_rect_dsc_t*d=task->draw_dsc;
			c.op=GFX2D_ROUND_RECT,c.flags|=GFX2D_DESTINATION_IN;
			p->box[0]=(d->area.x1-u->layer->buf_area.x1)*FP;
			p->box[1]=(d->area.y1-u->layer->buf_area.y1)*FP;
			p->box[2]=lv_area_get_width(&d->area)*FP,p->box[3]=lv_area_get_height(&d->area)*FP;
			radius(&c,d->radius);break;
		}
		case LV_DRAW_TASK_TYPE_ARC:{
			lv_draw_arc_dsc_t*d=task->draw_dsc;
			c.op=GFX2D_ARC,c.argb=argb(d->color),c.alpha=d->opa,p->width=d->width*FP;
			p->point[0]=(d->center.x-u->layer->buf_area.x1)*FP;
			p->point[1]=(d->center.y-u->layer->buf_area.y1)*FP,p->point[2]=d->radius*FP;
			p->start_angle=d->start_angle*FP,p->end_angle=d->end_angle*FP;
			if(d->rounded)c.flags|=GFX2D_ROUND_START|GFX2D_ROUND_END;
			break;
		}
		default:return -1;
	}
	return record(u,&c);
}

static int render(aux_gfx_unit*u,lv_layer_t*layer,lv_draw_task_t*task){
	aux_gfx_target*t=target_find(u,layer);
	int r;
	u->active=t,u->layer=layer,u->task=task,u->error=0;
	for(unsigned i=0;i<u->software_count;i++){
		lv_draw_unit_t*base=u->software[i].base;
		if(base->wait_for_finish_cb)base->wait_for_finish_cb(base);
	}
	if(!(u->dest=destination(t,layer)))return -1;
	gui_gfx2d_reset(&u->list);
	if(task->type==LV_DRAW_TASK_TYPE_FILL)r=fill(u,task->draw_dsc,&task->area);
	else if(task->type==LV_DRAW_TASK_TYPE_IMAGE||task->type==LV_DRAW_TASK_TYPE_LAYER)r=image(u,task);
	else if(task->type==LV_DRAW_TASK_TYPE_LABEL){
		u->base.target_layer=layer,u->base.clip_area=&task->clip_area;
		lv_draw_label_iterate_characters(&u->base,task->draw_dsc,&task->area,glyph);
		r=u->error?-1:0;
	}else r=shape(u,task);
	if(r<0||u->error)return -1;
	if(!u->list.count)return 0;
	if(u->dest==&t->dest){
		if(t->pending.count+u->list.count>GFX2D_MAX_OPS&&flush_target(t)<0)return -1;
		size_t old=t->pending.count;
		for(size_t i=0;i<u->list.count;i++)if(gui_gfx2d_record(&t->pending,&u->list.ops[i])<0){
			t->pending.count=old;
			return -1;
		}
		t->pending_task[t->pending_tasks++]=task;
	}else{
		if(flush_target(t)<0||submit(t,&u->list,1)<0)return -1;
		rows(layer->draw_buf->data,layer->draw_buf->header.stride,
			t->scratch.cpu,t->scratch.stride,t->scratch.width*4,t->scratch.height);
	}
	return 0;
}

static int32_t software_dispatch(lv_draw_unit_t*base,lv_layer_t*layer){
	bool pending=lv_draw_get_next_available_task(layer,NULL,1)!=NULL;
	aux_gfx_target*t=target_find(unit,layer);
	for(unsigned i=0;i<unit->software_count;i++)if(unit->software[i].base==base){
		if(pending)(void)flush_all(unit);
		int32_t r=unit->software[i].dispatch(base,layer);
		if(t&&pending&&r>0)t->stats.software_tasks++;
		return r;
	}
	return LV_DRAW_UNIT_IDLE;
}

static int32_t wait(lv_draw_unit_t*base){return flush_all((aux_gfx_unit*)base);}

static int32_t dispatch(lv_draw_unit_t*base,lv_layer_t*layer){
	aux_gfx_unit*u=(aux_gfx_unit*)base;
	aux_gfx_target*t=target_find(u,layer);
	lv_draw_task_t*task;
	if(t&&layer==t->display->layer_head){
		for(task=layer->draw_task_head;task;task=task->next){
			if(task->state==LV_DRAW_TASK_STATE_READY||queued(t,task))continue;
			if(task->state!=LV_DRAW_TASK_STATE_QUEUED||task->preferred_draw_unit_id!=AUX_GFX_UNIT)task=NULL;
			break;
		}
	}else task=lv_draw_get_next_available_task(layer,NULL,AUX_GFX_UNIT);
	if(!task)return LV_DRAW_UNIT_IDLE;
	errno=0;
	if(!supported(u,layer,task)||render(u,layer,task)<0){
		if(t&&(errno==EPIPE||errno==ECONNRESET||errno==ENOTCONN||errno==EBADF))t->failed=true;
		task->preferred_draw_unit_id=1,task->preference_score=100;
	}else task->state=t&&queued(t,task)?LV_DRAW_TASK_STATE_IN_PROGRESS:LV_DRAW_TASK_STATE_READY;
	lv_draw_dispatch_request();
	return 1;
}

static void target_release(aux_gfx_target*t){
	(void)flush_target(t);
	gui_gfx2d_fini(&t->pending);
	if(t->dest.id)(void)gui_gfx2d_bo_release(t->client,&t->dest);
	if(t->scratch.id)(void)gui_gfx2d_bo_release(t->client,&t->scratch);
	if(t->atlas.id)(void)gui_gfx2d_bo_release(t->client,&t->atlas);
	for(unsigned i=0;i<CACHE_SIZE;i++)if(t->images[i].bo.id)
		(void)gui_gfx2d_bo_release(t->client,&t->images[i].bo);
	while(t->glyphs){aux_gfx_glyph*g=t->glyphs;t->glyphs=g->next;free(g);}
}

static void frame(lv_event_t*event){
	aux_gfx_target*t=lv_event_get_user_data(event);
	const char*enabled=getenv("AUX_LV_GFX2D_STATS");
	if(enabled&&strcmp(enabled,"0"))fprintf(stderr,
		"gfx2d frame: gpu=%llu cpu=%llu software=%llu unknown=%llu gpu_ops=%llu cpu_ops=%llu\n",
		(unsigned long long)t->stats.gpu_tasks,(unsigned long long)t->stats.cpu_tasks,
		(unsigned long long)t->stats.software_tasks,(unsigned long long)t->stats.unknown_tasks,
		(unsigned long long)t->stats.gpu_ops,(unsigned long long)t->stats.cpu_ops);
	t->stats=(aux_lv_gfx2d_stats){0};
}

int aux_lv_gfx2d_get_stats(void*display,aux_lv_gfx2d_stats*out){
	if(unit&&out)for(aux_gfx_target*t=unit->targets;t;t=t->next)if(t->display==display){
		if(flush_target(t)<0)return -1;
		*out=t->stats;return 0;
	}
	return -1;
}

int aux_lv_gfx2d_flush(void*display){
	if(unit)for(aux_gfx_target*t=unit->targets;t;t=t->next)if(t->display==display)return flush_target(t);
	return 0;
}

static int32_t destroy(lv_draw_unit_t*base){
	aux_gfx_unit*u=(aux_gfx_unit*)base;
	for(unsigned i=0;i<u->software_count;i++)u->software[i].base->dispatch_cb=u->software[i].dispatch;
	while(u->targets){
		aux_gfx_target*t=u->targets;u->targets=t->next;
		(void)lv_display_remove_event_cb_with_user_data(t->display,frame,t);
		target_release(t);free(t);
	}
	gui_gfx2d_fini(&u->list);
	if(unit==u)unit=NULL;
	return 0;
}

void aux_lv_gfx2d_display_destroy(void*display){
	if(unit)for(aux_gfx_target**link=&unit->targets;*link;link=&(*link)->next)if((*link)->display==display){
		aux_gfx_target*t=*link;*link=t->next;
		(void)lv_display_remove_event_cb_with_user_data(t->display,frame,t);
		target_release(t);free(t);break;
	}
}

void aux_lv_gfx2d_display_attach(void*display,void*client){
	aux_gfx_target*t;
	if(!unit||!display||!client)return;
	for(t=unit->targets;t;t=t->next)if(t->display==display)return;
	if(!(t=calloc(1,sizeof(*t))))return;
	t->display=display,t->client=client,t->next=unit->targets,unit->targets=t;
	lv_display_add_event_cb(display,frame,LV_EVENT_REFR_READY,t);
}

lv_draw_unit_t*aux_lv_gfx2d_init(void){
	const char*enabled=getenv("AUX_LV_GFX2D");
	if(enabled&&(!strcmp(enabled,"0")||!strcmp(enabled,"off")))return NULL;
	if(unit)return &unit->base;
	if(!(unit=lv_draw_create_unit(sizeof(*unit))))return NULL;
	unit->base.evaluate_cb=evaluate,unit->base.dispatch_cb=dispatch,unit->base.delete_cb=destroy;
	unit->base.wait_for_finish_cb=wait;
	for(lv_draw_unit_t*base=unit->base.next;base&&unit->software_count<LV_DRAW_SW_DRAW_UNIT_CNT;base=base->next){
		unsigned i=unit->software_count++;
		unit->software[i].base=base,unit->software[i].dispatch=base->dispatch_cb;
		base->dispatch_cb=software_dispatch;
	}
	return &unit->base;
}
