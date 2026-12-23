/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"lvgl-gfx2d.h"
#include<defines.h>
#include<draw/lv_draw_private.h>
#include<draw/lv_draw_label_private.h>
#include<draw/lv_draw_mask_private.h>
#include<font/lv_font_fmt_txt.h>
#include<display/lv_display_private.h>
#include<misc/lv_area_private.h>
#include<core/lv_obj_private.h>
#include<core/lv_obj_draw_private.h>
#include<core/lv_refr_private.h>
#include<gui/gfx2d-client.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>

#define AUX_GFX_UNIT 2
#define FP 65536
#define ATLAS_SIZE 512U
#define ATLAS_SIZE_LARGE 1024U
#define SOLID_MASK_W 1024U
#define SOLID_MASK_H 256U
#define CACHE_SIZE 64U
#define GLYPH_BUCKETS 256U
#define LAYER_BUCKETS 256U
#define LAYER_CACHE_COUNT 512U
#define LAYER_CACHE_BYTES (64U*1024U*1024U)
#define TINT_CACHE_SLOTS 4U
#define DIRTY_RECT_MAX 16U

typedef struct aux_gfx_tint{
	gui_gfx_bo bo;
	uint32_t recolor;
	uint8_t recolor_opa;
	uint64_t used;
	bool valid;
}aux_gfx_tint;

typedef struct aux_gfx_image{
	const void*key;
	gui_gfx_bo bo,raw,scaled;
	uint32_t scaled_w,scaled_h;
	int32_t scaled_sx,scaled_sy;
	bool scaled_aa,scaled_valid;
	aux_gfx_tint tints[TINT_CACHE_SLOTS];
	uint64_t tint_clock;
	uint8_t*shadow;
	size_t shadow_size;
	uint64_t used;
	unsigned format,stride;
	bool valid;
}aux_gfx_image;

typedef struct aux_gfx_glyph{
	struct aux_gfx_glyph*next;
	struct aux_gfx_glyph*hash_next;
	const lv_font_t*font;
	uint32_t index,x,y,w,h;
	bool valid;
}aux_gfx_glyph;

typedef struct aux_gfx_cache_profile{
	uint64_t compare_us,upload_us,compare_bytes,upload_bytes,hits,misses;
}aux_gfx_cache_profile;

typedef struct aux_gfx_layer{
	struct aux_gfx_layer*next;
	struct aux_gfx_layer*hash_next;
	lv_layer_t*layer;
	lv_draw_task_t*completed;
	lv_draw_task_t*cursor;
	gui_gfx_bo bo;
	uint64_t used;
	bool dirty,upload,stale;
}aux_gfx_layer;

typedef struct aux_gfx_target{
	struct aux_gfx_target*next;
	lv_display_t*display;
	gui_window_client*client;
	gui_gfx_bo dest[2], dest_spare, atlas, solid_mask, snapshot;
	unsigned back;
	bool double_buffered,swap_disabled,swapped_once,prev_dirty_valid,cur_dirty_valid;
	lv_area_t prev_dirty[DIRTY_RECT_MAX],cur_dirty[DIRTY_RECT_MAX];
	unsigned prev_dirty_count,cur_dirty_count;
	bool scroll_pending, scroll_damage_valid;
	lv_area_t scroll_rect, scroll_damage;
	int32_t scroll_dy;
	uint64_t scroll_hits, scroll_misses;
	uint8_t*atlas_shadow;
	aux_gfx_layer*layers;
	aux_gfx_layer*layer_buckets[LAYER_BUCKETS];
	void(*layer_deinit)(lv_display_t*display,lv_layer_t*layer);
	bool (*scroll_blit)(lv_display_t *disp, lv_obj_t *obj,
			    int32_t dx, int32_t dy);
	aux_gfx_image images[CACHE_SIZE];
	aux_gfx_glyph*glyphs;
	aux_gfx_glyph*glyph_buckets[GLYPH_BUCKETS];
	unsigned atlas_x, atlas_y, atlas_row, atlas_size;
	unsigned font_serial;
	void*pixels;
	uint64_t generation,hardware,software;
	uint64_t image_clock;
	uint64_t layer_clock,layer_hits,layer_misses,layer_evictions;
	uint64_t frame_submits;
	uint64_t dispatch_us,record_us,available_us,check_us,submit_us,wait_us,scan_steps;
	uint64_t layer_us,upload_us,copyback_us,upload_bytes,copyback_bytes;
	uint64_t last_profile,profile_id,profile_frames,callbacks,replay_us,cache_wait_us;
	uint64_t first_seq,last_seq,batches,profile_ops,flushes,profile_cpu,profile_software,profile_unknown;
	aux_gfx_cache_profile image_profile,glyph_profile;
	bool profile;
	bool inventory;
	uint64_t commands[GFX2D_OP_COUNT],tasks[32],fallbacks[32];
	aux_lv_gfx2d_stats stats;
	gui_gfx2d_list pending;
	lv_draw_task_t*pending_task[GFX2D_MAX_OPS];
	lv_draw_task_t*cursor;
	unsigned pending_tasks;
	size_t pending_checkpoint;
	uint32_t reported_fallback,reported_software;
	bool failed,generating,automatic,available,frame_software,opaque;
	bool enabled;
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
extern bool aux_lv_font_bitmap_immutable(const lv_font_t*font);
extern unsigned aux_lv_font_serial(void);
static void rows(void*to,unsigned stride,const void*from,unsigned row,unsigned w,unsigned h);
static aux_gfx_layer*layer_find(aux_gfx_target*t,lv_layer_t*layer);
static void layer_copyback(aux_gfx_target*t,aux_gfx_layer*entry);

static uint64_t now_us(void){
	struct timespec ts={0};
	clock_gettime(CLOCK_MONOTONIC,&ts);
	return (uint64_t)ts.tv_sec*1000000U+ts.tv_nsec/1000U;
}

static bool diagnostics(void){
	const char*value=getenv("AUX_LV_GFX2D_STATS");
	return value&&strcmp(value,"0");
}

static bool queued(aux_gfx_target*t,lv_draw_task_t*task){
	if(t->profile)t->scan_steps++;
	return task->state==LV_DRAW_TASK_STATE_IN_PROGRESS&&task->preferred_draw_unit_id==AUX_GFX_UNIT;
}

static int submit(aux_gfx_target*t,const gui_gfx2d_list*list,unsigned tasks){
	uint64_t seq,hw=0,sw=0;
	uint64_t start=t->profile?now_us():0;
	int r;
	if(t->inventory)for(size_t i=0;i<list->count;i++){
		unsigned op=list->ops[i].op;
		if(op<GFX2D_OP_COUNT)t->commands[op]++;
	}
	if (t->automatic) {
		if (gui_gfx2d_submit_checked(t->client, list, NULL, 0, &seq) < 0)
			goto fail;
	} else {
		if (gui_gfx2d_submit(t->client, list, NULL, 0, &seq) < 0)
			goto fail;
	}
	if(t->profile){
		if(!t->batches)t->first_seq=seq;
		t->last_seq=seq,t->batches++;
		t->profile_ops+=list->count;
	}
	if(t->profile)t->submit_us+=now_us()-start,start=now_us();
	t->frame_submits++;
	do r=gui_gfx2d_wait_stats(t->client,seq,-1,&hw,&sw);
	while(r<0&&errno==EINTR);
	if(t->profile)t->wait_us+=now_us()-start;
	if(r<0&&errno!=EPROTO)goto fail;
	if(!r){
		if(hw>t->hardware&&sw==t->software)t->stats.gpu_tasks+=tasks;
		else t->stats.cpu_tasks+=tasks;
		t->stats.gpu_ops+=hw-t->hardware,t->stats.cpu_ops+=sw-t->software;
		t->hardware=hw,t->software=sw;
	}else t->stats.unknown_tasks+=tasks;
	return 0;
fail:
	r=errno;
	if(diagnostics())fprintf(stderr,"gfx2d submit: %s\n",strerror(errno));
	if (r != EINVAL && r != ENOTSUP && r != E2BIG && r != EAGAIN)
		t->failed = true;
	t->stats.unknown_tasks += tasks;
	errno=r;
	return -1;
}

static void cull_occluded(gui_gfx2d_list*list){
	if(!list||list->count<2U||list->count>1024U)return;
	struct gfx2d_cmd*ops=list->ops;
	size_t count=list->count;
	bool dropped=false;
	for(size_t j=1U;j<count;j++){
		const struct gfx2d_cmd*occ=&ops[j];
		if(!occ->to.w||!occ->to.h||occ->flags)continue;
		if(occ->op!=GFX2D_FILL&&occ->op!=GFX2D_COPY)continue;
		if(occ->op==GFX2D_COPY&&occ->src==occ->dst)continue;
		if((uint64_t)occ->to.w*occ->to.h<16384U)continue;
		uint32_t d=occ->dst;
		uint32_t rx1=occ->to.x,ry1=occ->to.y;
		uint32_t rx2=rx1+occ->to.w,ry2=ry1+occ->to.h;
		for(size_t i=j;i-- >0;){
			struct gfx2d_cmd*prev=&ops[i];
			if(!prev->to.w)continue;
			if(prev->src==d||(prev->dst==d&&prev->op==GFX2D_SHADOW))break;
			if(prev->dst!=d)continue;
			uint32_t px1=prev->to.x,py1=prev->to.y;
			uint32_t px2=px1+prev->to.w,py2=py1+prev->to.h;
			if(px1>=rx1&&py1>=ry1&&px2<=rx2&&py2<=ry2){
				prev->to.w=0;
				dropped=true;
				continue;
			}
			if(prev->flags||(prev->op!=GFX2D_FILL&&prev->op!=GFX2D_COPY))continue;
			uint32_t ox1=px1>rx1?px1:rx1,oy1=py1>ry1?py1:ry1;
			uint32_t ox2=px2<rx2?px2:rx2,oy2=py2<ry2?py2:ry2;
			if(ox2<=ox1||oy2<=oy1)continue;
			uint64_t area=(uint64_t)prev->to.w*prev->to.h;
			uint64_t ov=(uint64_t)(ox2-ox1)*(oy2-oy1);
			bool split=(prev->op==GFX2D_FILL&&area>=65536U&&ov*5U>=area*2U)||
				(prev->op==GFX2D_COPY&&area>=262144U&&ov*2U>=area);
			if(!split)continue;
			struct gfx2d_rect strips[4];
			unsigned nstrips=0;
			if(py1<oy1)strips[nstrips++]=(struct gfx2d_rect){px1,py1,px2-px1,oy1-py1};
			if(py2>oy2)strips[nstrips++]=(struct gfx2d_rect){px1,oy2,px2-px1,py2-oy2};
			if(px1<ox1)strips[nstrips++]=(struct gfx2d_rect){px1,oy1,ox1-px1,oy2-oy1};
			if(px2>ox2)strips[nstrips++]=(struct gfx2d_rect){ox2,oy1,px2-ox2,oy2-oy1};
			if(!nstrips){
				prev->to.w=0;
				dropped=true;
				continue;
			}
			if(nstrips>1U&&count+(nstrips-1U)>list->capacity)continue;
			struct gfx2d_cmd base=*prev;
			if(nstrips>1U){
				size_t extra=nstrips-1U;
				memmove(&ops[i+1U+extra],&ops[i+1U],(count-i-1U)*sizeof(*ops));
				count+=extra;
				j+=extra;
				list->count=count;
			}
			for(unsigned s=0;s<nstrips;s++){
				struct gfx2d_cmd piece=base;
				piece.to=strips[s];
				if(piece.op==GFX2D_COPY){
					piece.from.x=base.from.x+(strips[s].x-base.to.x);
					piece.from.y=base.from.y+(strips[s].y-base.to.y);
					piece.from.w=strips[s].w;
					piece.from.h=strips[s].h;
				}
				ops[i+s]=piece;
			}
		}
	}
	if(!dropped)return;
	size_t out=0;
	for(size_t i=0;i<count;i++)if(ops[i].to.w)ops[out++]=ops[i];
	list->count=out;
}

static int flush_target(aux_gfx_target*t){
	if(!t->pending.count)return 0;
	cull_occluded(&t->pending);
	if(!t->pending.count)return 0;
	uint64_t cpu=t->stats.cpu_tasks;
	int r=submit(t,&t->pending,t->pending_tasks);
	for(aux_gfx_layer*entry=t->layers;entry;entry=entry->next)if(entry->layer&&entry->dirty){
		if(!r)entry->stale=true;
		entry->dirty=false;
		if(r<0)entry->upload=true;
	}
	for(unsigned i=0;i<t->pending_tasks;i++){
		lv_draw_task_t*task=t->pending_task[i];
		if(t->stats.cpu_tasks>cpu&&task->type<ARRAY_SIZE(t->stats.cpu_by_type))
			t->stats.cpu_by_type[task->type]++;
		if(r<0){
			task->preferred_draw_unit_id=1,task->preference_score=100;
			task->state=LV_DRAW_TASK_STATE_QUEUED;
			if(task->type==LV_DRAW_TASK_TYPE_LAYER){
				lv_layer_t*source=(lv_layer_t*)((lv_draw_image_dsc_t*)task->draw_dsc)->src;
				if(source&&source->draw_task_head)task->state=LV_DRAW_TASK_STATE_WAITING;
			}
		}else{
			task->state=LV_DRAW_TASK_STATE_READY;
			if(task->type==LV_DRAW_TASK_TYPE_LAYER){
				lv_layer_t*source=(lv_layer_t*)((lv_draw_image_dsc_t*)task->draw_dsc)->src;
				aux_gfx_layer*entry=layer_find(t,source);
				if(source->draw_task_head&&entry){
					entry->completed=task;
					task->state=LV_DRAW_TASK_STATE_WAITING;
				}
			}
		}
	}
	gui_gfx2d_reset(&t->pending);
	t->pending_tasks=0;
	t->pending_checkpoint=0;
	t->cursor=NULL;
	for(aux_gfx_layer*entry=t->layers;entry;entry=entry->next)entry->cursor=NULL;
	lv_draw_dispatch_request();
	return r;
}

static int flush_all(aux_gfx_unit*u){
	int r=0;
	for(aux_gfx_target*t=u->targets;t;t=t->next)if(flush_target(t)<0)r=-1;
	return r;
}

static bool list_reads(const gui_gfx2d_list*list,const gui_gfx_bo*bo,unsigned x,unsigned y,unsigned w,unsigned h){
	for(size_t i=0;i<list->count;i++){
		const struct gfx2d_cmd*c=&list->ops[i];
		if(c->dst==bo->id)return true;
		if(c->src==bo->id&&x<(uint64_t)c->from.x+c->from.w&&
			c->from.x<(uint64_t)x+w&&y<(uint64_t)c->from.y+c->from.h&&c->from.y<(uint64_t)y+h)return true;
	}
	return false;
}

static bool pending_reads(aux_gfx_target*t,const gui_gfx_bo*bo,unsigned x,unsigned y,unsigned w,unsigned h){
	return list_reads(&t->pending,bo,x,y,w,h);
}

static int source_sync(aux_gfx_unit*u,const gui_gfx_bo*bo,unsigned x,unsigned y,unsigned w,unsigned h){
	aux_gfx_target*t=u->active;
	bool current=list_reads(&u->list,bo,x,y,w,h);
	if(current){errno=ENOSPC;return -1;}
	uint64_t start=t->profile?now_us():0;
	int r=0;
	if(pending_reads(t,bo,x,y,w,h))r=flush_target(t);
	if(t->profile)t->cache_wait_us+=now_us()-start;
	return r;
}

static bool source_equal(aux_gfx_target*t,aux_gfx_cache_profile*p,bool fresh,
	const uint8_t*shadow,unsigned stride,const uint8_t*data,unsigned row,unsigned w,unsigned h){
	uint64_t start=t->profile?now_us():0,bytes=0;
	bool equal=!fresh;
	if (equal) {
		if (stride == w && row == w) {
			bytes = (uint64_t)w * h;
			equal = !memcmp(shadow, data, (size_t)bytes);
		} else
			for (unsigned y = 0; y < h && equal; y++) {
				bytes += w;
				equal = !memcmp(shadow + y * stride,
						data + y * row, w);
			}
	}
	if(t->profile){
		p->compare_us+=now_us()-start,p->compare_bytes+=bytes;
		if(equal)p->hits++;else p->misses++;
	}
	return equal;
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
			return !d->skew_x&&!d->skew_y&&!d->clip_radius&&!d->bitmap_mask_src&&
				(!d->tile||(!d->rotation&&d->scale_x==256&&d->scale_y==256))&&
				d->blend_mode==LV_BLEND_MODE_NORMAL&&d->scale_x>0&&d->scale_y>0&&
				(task->type==LV_DRAW_TASK_TYPE_LAYER||lv_image_src_get_type(d->src)==LV_IMAGE_SRC_VARIABLE);
		}
		default:return false;
	}
}

static int32_t evaluate(lv_draw_unit_t*base,lv_draw_task_t*task){
	aux_gfx_unit*u=(aux_gfx_unit*)base;
	lv_layer_t*layer=task->draw_dsc?((lv_draw_dsc_base_t*)task->draw_dsc)->layer:NULL;
	aux_gfx_target*t=layer?target_find(u,layer):NULL;
	if(t&&!t->enabled)return 0;
	if(t&&t->automatic&&(!t->available||t->frame_software))return 0;
	if(layer&&supported(u,layer,task)&&task->preference_score>80)
		task->preferred_draw_unit_id=AUX_GFX_UNIT,task->preference_score=80;
	return 0;
}

static unsigned bo_stride(unsigned w,unsigned format){
	if(format==FORMAT_BGR565)return (w*2U+3U)&~3U;
	/* Align 32bpp GPU BOs to 128 bytes so hardware 2D blitters accept them. */
	if(format==FORMAT_BGRA8888&&w>=32U)return (w*4U+127U)&~127U;
	return 0U;
}

static int bo_get(aux_gfx_target*t,gui_gfx_bo*bo,unsigned w,unsigned h,unsigned format){
	if(bo->id&&(bo->width!=w||bo->height!=h||bo->format!=format)){
		if(flush_target(t)<0)return -1;
		if(gui_gfx2d_bo_release(t->client,bo)<0)return -1;
	}
	return bo->id?0:gui_gfx2d_bo_create(t->client,w,h,bo_stride(w,format),format,bo);
}

static void rows(void*to,unsigned stride,const void*from,unsigned row,unsigned w,unsigned h){
	for(unsigned y=0;y<h;y++)memcpy((uint8_t*)to+y*stride,(const uint8_t*)from+y*row,w);
}

static void layer_copyback(aux_gfx_target*t,aux_gfx_layer*entry){
	if(!entry||!entry->layer||!entry->stale)return;
	lv_layer_t*layer=entry->layer;
	uint64_t start=t->profile?now_us():0;
	rows(layer->draw_buf->data,layer->draw_buf->header.stride,
		entry->bo.cpu,entry->bo.stride,entry->bo.width*4,entry->bo.height);
	entry->stale=false;
	if(t->profile){
		t->copyback_us+=now_us()-start;
		t->copyback_bytes+=(uint64_t)entry->bo.width*4U*entry->bo.height;
	}
}

static unsigned layer_bucket(lv_layer_t*layer){
	uintptr_t key=(uintptr_t)layer;
	return ((key>>4)^(key>>12))&(LAYER_BUCKETS-1U);
}

static aux_gfx_layer*layer_find(aux_gfx_target*t,lv_layer_t*layer){
	for(aux_gfx_layer*entry=t->layer_buckets[layer_bucket(layer)];entry;entry=entry->hash_next)
		if(entry->layer==layer)return entry;
	return NULL;
}

static void layer_bind(aux_gfx_target*t,aux_gfx_layer*entry,lv_layer_t*layer){
	if(entry->layer){
		aux_gfx_layer**link=&t->layer_buckets[layer_bucket(entry->layer)];
		while(*link&&*link!=entry)link=&(*link)->hash_next;
		if(*link)*link=entry->hash_next;
	}
	entry->layer=layer,entry->hash_next=NULL;
	if(layer){
		unsigned bucket=layer_bucket(layer);
		entry->hash_next=t->layer_buckets[bucket];
		t->layer_buckets[bucket]=entry;
	}else entry->used=++t->layer_clock;
}

static void layer_trim(aux_gfx_target*t){
	for(;;){
		size_t bytes=0,count=0;
		aux_gfx_layer**victim=NULL;
		for(aux_gfx_layer**link=&t->layers;*link;link=&(*link)->next){
			aux_gfx_layer*entry=*link;
			if(entry->layer||pending_reads(t,&entry->bo,0,0,entry->bo.width,entry->bo.height))continue;
			bytes+=(size_t)entry->bo.stride*entry->bo.height,count++;
			if(!victim||entry->used<(*victim)->used)victim=link;
		}
		if(!victim||(count<=LAYER_CACHE_COUNT&&bytes<=LAYER_CACHE_BYTES))return;
		aux_gfx_layer*entry=*victim;
		if(entry->bo.id&&gui_gfx2d_bo_release(t->client,&entry->bo)<0)return;
		*victim=entry->next;
		free(entry);
		t->layer_evictions++;
	}
}

static void layer_upload(aux_gfx_target*t,aux_gfx_layer*entry){
	lv_layer_t*layer=entry->layer;
	uint64_t start=t->profile?now_us():0;
	rows(entry->bo.cpu,entry->bo.stride,layer->draw_buf->data,
		layer->draw_buf->header.stride,entry->bo.width*4,entry->bo.height);
	if(layer->color_format==LV_COLOR_FORMAT_XRGB8888)
		for(unsigned y=0;y<entry->bo.height;y++)for(unsigned x=0;x<entry->bo.width;x++)
			((uint8_t*)entry->bo.cpu)[y*entry->bo.stride+x*4+3]=255;
	entry->upload=false;
	if(t->profile){
		t->upload_us+=now_us()-start;
		t->upload_bytes+=(uint64_t)entry->bo.width*4U*entry->bo.height;
	}
}

static void*dest_cpu(aux_gfx_target*t,unsigned slot){
	return slot==0?gui_window_client_pixels(t->client):t->dest[1].cpu;
}

static void dest_release(aux_gfx_target *t, bool keep_spare)
{
	if (t->dest[0].id)
		(void)gui_gfx2d_bo_release(t->client, &t->dest[0]);
	if (keep_spare && t->dest[1].id) {
		if (t->dest_spare.id)
			(void)gui_gfx2d_bo_release(t->client, &t->dest_spare);
		t->dest_spare = t->dest[1];
		memset(&t->dest[1], 0, sizeof(t->dest[1]));
	} else {
		if (t->dest[1].id)
			(void)gui_gfx2d_bo_release(t->client, &t->dest[1]);
		if (t->dest_spare.id)
			(void)gui_gfx2d_bo_release(t->client, &t->dest_spare);
	}
	t->back=0;
	t->double_buffered=false;
	t->swapped_once=false;
	t->prev_dirty_valid=false;
	t->cur_dirty_valid=false;
	t->prev_dirty_count=0;
	t->cur_dirty_count=0;
	t->scroll_pending = false;
	t->scroll_damage_valid = false;
}

static gui_gfx_bo*destination(aux_gfx_target*t,lv_layer_t*layer){
	uint64_t start=t->profile?now_us():0;
	void*data=lv_draw_layer_alloc_buf(layer);
	if(t->profile)t->layer_us+=now_us()-start;
	if(!data)return NULL;
	gui_window_client*c=t->client;
	unsigned slot=t->double_buffered?t->back:0U;
	void*expected=dest_cpu(t,slot);
	if(layer->color_format==LV_COLOR_FORMAT_ARGB8888&&
		(layer->draw_buf->data==expected||layer->draw_buf->data==gui_window_client_pixels(c))&&
		c->info.format==WINDOW_FORMAT_BGRA8888){
		if(t->dest[0].id&&(t->pixels!=c->mapping||t->generation!=c->mapped_info.generation)){
			if(flush_target(t)<0)return NULL;
			dest_release(t, true);
			slot=0U;
		}
		if(!t->dest[0].id){
			if(gui_gfx2d_bo_import(c,&c->mapped,c->mapped_info.width,c->mapped_info.height,
				c->mapped_info.stride,FORMAT_BGRA8888,&t->dest[0])<0)return NULL;
			t->pixels=c->mapping,t->generation=c->mapped_info.generation;
		}
		return &t->dest[slot];
	}
	unsigned w=lv_area_get_width(&layer->buf_area),h=lv_area_get_height(&layer->buf_area);
	aux_gfx_layer*entry=layer_find(t,layer);
	if(!entry){
		for(entry=t->layers;entry;entry=entry->next)
			if(!entry->layer&&entry->bo.width==w&&entry->bo.height==h&&
				!pending_reads(t,&entry->bo,0,0,w,h))break;
		if(entry)t->layer_hits++;
		if(!entry){
			if(!(entry=calloc(1,sizeof(*entry))))return NULL;
			entry->next=t->layers,t->layers=entry;
			t->layer_misses++;
		}
		if(!entry->bo.id&&gui_gfx2d_bo_create(t->client,w,h,
			bo_stride(w,FORMAT_BGRA8888),FORMAT_BGRA8888,&entry->bo)<0)return NULL;
		layer_bind(t,entry,layer);
		entry->upload=true;
	}
	if(entry->bo.width!=w||entry->bo.height!=h){
		if(flush_target(t)<0)return NULL;
		if(gui_gfx2d_bo_release(t->client,&entry->bo)<0||
			gui_gfx2d_bo_create(t->client,w,h,
				bo_stride(w,FORMAT_BGRA8888),FORMAT_BGRA8888,&entry->bo)<0)return NULL;
		entry->upload=true;
	}
	if(entry->bo.shm.fd>=0){close(entry->bo.shm.fd);entry->bo.shm.fd=-1;}
	/* Retain the last completed image if a later batch needs software replay. */
	layer_copyback(t,entry);
	if(entry->upload)layer_upload(t,entry);
	return &entry->bo;
}

static bool target_dst_opaque(const aux_gfx_unit*u){
	return u->layer->color_format==LV_COLOR_FORMAT_XRGB8888||
		(!u->layer->parent&&u->active&&u->active->opaque);
}

static bool paint_set_box(aux_gfx_unit *u, struct gfx2d_cmd *c,
			  const lv_area_t *area, int32_t r_px,
			  int32_t pad_px, bool has_grad)
{
	const int64_t limit_px = 16383;
	int64_t bx1 = (int64_t)area->x1 - (int64_t)u->layer->buf_area.x1;
	int64_t by1 = (int64_t)area->y1 - (int64_t)u->layer->buf_area.y1;
	int64_t bw = (int64_t)area->x2 - (int64_t)area->x1 + 1;
	int64_t bh = (int64_t)area->y2 - (int64_t)area->y1 + 1;
	int64_t r_fp = 0;

	if (bw < 0 || bh < 0)
		return false;
	if (r_px > 0) {
		int64_t r_limit = (LV_MIN(bw, bh) * (int64_t)FP) / 2;

		r_fp = r_px >= LV_RADIUS_CIRCLE ? r_limit :
			LV_MIN((int64_t)r_px * FP, r_limit);
		if (r_fp > limit_px * FP)
			r_fp = limit_px * FP;
	}
	if (bx1 < -limit_px || bx1 > limit_px || bw > limit_px ||
	    by1 < -limit_px || by1 > limit_px || bh > limit_px) {
		int64_t margin = (r_fp + FP - 1) / FP + (int64_t)pad_px + 4;
		int64_t tx1 = (int64_t)c->to.x;
		int64_t ty1 = (int64_t)c->to.y;
		int64_t tx2 = tx1 + (int64_t)c->to.w;
		int64_t ty2 = ty1 + (int64_t)c->to.h;

		if (has_grad)
			return false;
		if (bx1 < -limit_px || bx1 > limit_px || bw > limit_px) {
			int64_t bx2 = bx1 + bw;

			if (bx1 < tx1 - margin)
				bx1 = tx1 - margin;
			if (bx2 > tx2 + margin)
				bx2 = tx2 + margin;
			bw = bx2 - bx1;
		}
		if (by1 < -limit_px || by1 > limit_px || bh > limit_px) {
			int64_t by2 = by1 + bh;

			if (by1 < ty1 - margin)
				by1 = ty1 - margin;
			if (by2 > ty2 + margin)
				by2 = ty2 + margin;
			bh = by2 - by1;
		}
		if (bx1 < -limit_px || bx1 > limit_px || bw < 0 || bw > limit_px ||
		    by1 < -limit_px || by1 > limit_px || bh < 0 || bh > limit_px)
			return false;
		if (2 * r_fp > LV_MIN(bw, bh) * (int64_t)FP)
			return false;
	}
	c->paint.box[0] = (int32_t)(bx1 * FP);
	c->paint.box[1] = (int32_t)(by1 * FP);
	c->paint.box[2] = (int32_t)(bw * FP);
	c->paint.box[3] = (int32_t)(bh * FP);
	for (unsigned int i = 0; i < 4; i++)
		c->paint.radius[i] = (int32_t)r_fp;
	return true;
}

static bool command(aux_gfx_unit*u,struct gfx2d_cmd*c,const lv_area_t*area){
	lv_area_t clip;
	if(!lv_area_intersect(&clip,&u->task->clip_area,area)||
		!lv_area_intersect(&clip,&clip,&u->layer->buf_area))return false;
	c->dst=u->dest->id;
	c->alpha=255;
	c->flags=target_dst_opaque(u)?0U:GFX2D_DST_STRAIGHT;
	c->to=(struct gfx2d_rect){clip.x1-u->layer->buf_area.x1,clip.y1-u->layer->buf_area.y1,
		lv_area_get_width(&clip),lv_area_get_height(&clip)};
	return true;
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

static int fill_translucent_solid(
	aux_gfx_unit*u,uint32_t color,uint8_t opa,const lv_area_t*clip
){
	aux_gfx_target*t=u->active;
	if(!t->solid_mask.id){
		if(gui_gfx2d_bo_create(t->client,SOLID_MASK_W,SOLID_MASK_H,0,FORMAT_A8,&t->solid_mask)<0)
			return -1;
		memset(t->solid_mask.cpu,0xff,(size_t)t->solid_mask.stride*SOLID_MASK_H);
	}
	int32_t x0=clip->x1-u->layer->buf_area.x1;
	int32_t y0=clip->y1-u->layer->buf_area.y1;
	int32_t w=lv_area_get_width(clip),h=lv_area_get_height(clip);
	for(int32_t ty=0;ty<h;ty+=(int32_t)SOLID_MASK_H){
		uint32_t th=(uint32_t)LV_MIN((int32_t)SOLID_MASK_H,h-ty);
		for(int32_t tx=0;tx<w;tx+=(int32_t)SOLID_MASK_W){
			uint32_t tw=(uint32_t)LV_MIN((int32_t)SOLID_MASK_W,w-tx);
			struct gfx2d_cmd c={
				.op=GFX2D_MASK,
				.src=t->solid_mask.id,
				.dst=u->dest->id,
				.flags=target_dst_opaque(u)?0U:GFX2D_DST_STRAIGHT,
				.argb=color,
				.alpha=opa,
				.from={0,0,tw,th},
				.to={(uint32_t)(x0+tx),(uint32_t)(y0+ty),tw,th},
			};
			if(record(u,&c)<0)return -1;
		}
	}
	return 0;
}

static int fill_piece(
	aux_gfx_unit*u,const lv_draw_fill_dsc_t*d,const lv_area_t*box,
	const lv_area_t*piece,bool solid,uint8_t opa
){
	struct gfx2d_cmd c={0};
	lv_area_t clip;
	if(!lv_area_intersect(&clip,&u->task->clip_area,piece)||
		!lv_area_intersect(&clip,&clip,&u->layer->buf_area))return 0;
	if(solid&&opa<255U)
		return fill_translucent_solid(u,argb(d->color),opa,&clip);
	c.dst=u->dest->id;
	c.to=(struct gfx2d_rect){clip.x1-u->layer->buf_area.x1,clip.y1-u->layer->buf_area.y1,
		lv_area_get_width(&clip),lv_area_get_height(&clip)};
	c.argb=argb(d->color);
	c.alpha=opa;
	if(solid){
		c.op=GFX2D_FILL;
		c.flags=0;
	}else{
		c.op=GFX2D_ROUND_RECT;
		c.flags=target_dst_opaque(u)?0U:GFX2D_DST_STRAIGHT;
		if (!paint_set_box(u, &c, box, d->radius, 0, false)) {
			errno = ERANGE;
			return -1;
		}
	}
	return record(u,&c);
}

static int fill(aux_gfx_unit*u,const lv_draw_fill_dsc_t*d,const lv_area_t*area){
	struct gfx2d_cmd c={.op=GFX2D_ROUND_RECT};
	uint8_t opa=d->opa>=LV_OPA_MAX?255U:d->opa;
	if(opa<=LV_OPA_MIN&&d->grad.dir==LV_GRAD_DIR_NONE)return 0;
	if(d->radius>0&&d->grad.dir==LV_GRAD_DIR_NONE){
		int32_t w=lv_area_get_width(area),h=lv_area_get_height(area);
		if(w>0&&h>0){
			int32_t limit=LV_MIN(w,h)*FP/2;
			int32_t r_fp=d->radius>=LV_RADIUS_CIRCLE?limit:LV_MIN(d->radius*FP,limit);
			int32_t r=(r_fp+FP-1)/FP;
			if(r>0&&2*r<=w&&2*r<=h){
				uint64_t interior=(uint64_t)(w-2*r)*(uint64_t)h+
					(uint64_t)(h-2*r)*(uint64_t)(2*r);
				if (interior >= 2048U) {
					lv_area_t p;
					if(h>2*r){
						p=(lv_area_t){area->x1,area->y1+r,area->x2,area->y2-r};
						if(fill_piece(u,d,area,&p,true,opa)<0)return -1;
					}
					if(w>2*r){
						if(h==2*r){
							p=(lv_area_t){area->x1+r,area->y1,area->x2-r,area->y2};
							if(fill_piece(u,d,area,&p,true,opa)<0)return -1;
						}else{
							p=(lv_area_t){area->x1+r,area->y1,area->x2-r,area->y1+r-1};
							if(fill_piece(u,d,area,&p,true,opa)<0)return -1;
							p=(lv_area_t){area->x1+r,area->y2-r+1,area->x2-r,area->y2};
							if(fill_piece(u,d,area,&p,true,opa)<0)return -1;
						}
					}
					p=(lv_area_t){area->x1,area->y1,area->x1+r-1,area->y1+r-1};
					if(fill_piece(u,d,area,&p,false,opa)<0)return -1;
					p=(lv_area_t){area->x2-r+1,area->y1,area->x2,area->y1+r-1};
					if(fill_piece(u,d,area,&p,false,opa)<0)return -1;
					p=(lv_area_t){area->x1,area->y2-r+1,area->x1+r-1,area->y2};
					if(fill_piece(u,d,area,&p,false,opa)<0)return -1;
					p=(lv_area_t){area->x2-r+1,area->y2-r+1,area->x2,area->y2};
					if(fill_piece(u,d,area,&p,false,opa)<0)return -1;
					return 0;
				}
			} else if (r > 0 && 2 * r < w &&
				   (uint64_t)(w - 2 * r) * (uint64_t)h >= 2048U) {
				lv_area_t p={area->x1+r,area->y1,area->x2-r,area->y2};
				if(fill_piece(u,d,area,&p,true,opa)<0)return -1;
				p=(lv_area_t){area->x1,area->y1,area->x1+r-1,area->y2};
				if(fill_piece(u,d,area,&p,false,opa)<0)return -1;
				p=(lv_area_t){area->x2-r+1,area->y1,area->x2,area->y2};
				if(fill_piece(u,d,area,&p,false,opa)<0)return -1;
				return 0;
			} else if (r > 0 && 2 * r < h &&
				   (uint64_t)(h - 2 * r) * (uint64_t)w >= 2048U) {
				lv_area_t p={area->x1,area->y1+r,area->x2,area->y2-r};
				if(fill_piece(u,d,area,&p,true,opa)<0)return -1;
				p=(lv_area_t){area->x1,area->y1,area->x2,area->y1+r-1};
				if(fill_piece(u,d,area,&p,false,opa)<0)return -1;
				p=(lv_area_t){area->x1,area->y2-r+1,area->x2,area->y2};
				if(fill_piece(u,d,area,&p,false,opa)<0)return -1;
				return 0;
			}
		}
	}
	if(!d->radius&&opa<255U&&d->grad.dir==LV_GRAD_DIR_NONE){
		lv_area_t clip;
		if(!lv_area_intersect(&clip,&u->task->clip_area,area)||
			!lv_area_intersect(&clip,&clip,&u->layer->buf_area))return 0;
		if((uint64_t)lv_area_get_width(&clip)*(uint64_t)lv_area_get_height(&clip)>=4096U)
			return fill_translucent_solid(u,argb(d->color),opa,&clip);
	}
	if(!command(u,&c,area))return 0;
	c.argb=argb(d->color),c.alpha=opa;
	if (!d->radius && opa == 255U && d->grad.dir == LV_GRAD_DIR_NONE) {
		c.op = GFX2D_FILL;
		c.flags = 0;
		return record(u, &c);
	}
	if (!paint_set_box(u, &c, area, d->radius, 0,
			   d->grad.dir != LV_GRAD_DIR_NONE)) {
		errno = ERANGE;
		return -1;
	}
	gradient(&c, &d->grad);
	return record(u,&c);
}

static gui_gfx_bo*image_bo(aux_gfx_unit*u,const lv_image_dsc_t*img,aux_gfx_image**entry_out){
	aux_gfx_target*t=u->active;
	if(entry_out)*entry_out=NULL;
	if(t->snapshot.id&&img->data==t->snapshot.cpu&&
		t->snapshot.width==img->header.w&&t->snapshot.height==img->header.h)
		return &t->snapshot;
	for(aux_gfx_target*target=u->targets;target;target=target->next){
		unsigned slot=target->double_buffered?target->back:0U;
		void*base=dest_cpu(target,slot);
		uintptr_t source=(uintptr_t)img->data,destination=(uintptr_t)base;
		size_t dsize=target->dest[slot].shm.size?:target->client->mapping_size;
		if(target->pending.count&&base&&
			(source>=destination?source-destination<dsize:destination-source<img->data_size)&&
			flush_target(target)<0)return NULL;
	}
	struct aux_gfx_image *cache = NULL;
	struct aux_gfx_image *lru = NULL;
	for (unsigned i = 0; i < CACHE_SIZE; i++) {
		if (t->images[i].key == img->data) {
			cache = &t->images[i];
			break;
		}
		if (!t->images[i].valid && !lru)
			lru = &t->images[i];
	}
	if (!cache) {
		cache = lru;
		if (!cache) {
			cache = &t->images[0];
			for (unsigned i = 1; i < CACHE_SIZE; i++)
				if (t->images[i].used < cache->used)
					cache = &t->images[i];
		}
	}
	unsigned bytes=img->header.cf==LV_COLOR_FORMAT_RGB565?2U:4U,row=img->header.w*bytes;
	size_t size=(size_t)row*img->header.h;
	bool fresh=!cache->valid||cache->key!=img->data||cache->bo.width!=img->header.w||
		cache->bo.height!=img->header.h||cache->format!=img->header.cf||cache->stride!=img->header.stride;
	bool immutable=(img->header.flags&AUX_LV_IMAGE_FLAG_IMMUTABLE)!=0;
	if(!fresh&&immutable){
		if(t->profile)t->image_profile.hits++;
		cache->used=++t->image_clock;
		if(entry_out)*entry_out=cache;
		return &cache->bo;
	}
	if (!immutable && cache->shadow &&
	    source_equal(t, &t->image_profile, fresh, cache->shadow, row,
			 img->data, img->header.stride, row, img->header.h)) {
		cache->used = ++t->image_clock;
		if(entry_out)*entry_out=cache;
		return &cache->bo;
	}
	cache->valid=false;
	cache->scaled_valid=false;
	for(unsigned i=0;i<TINT_CACHE_SLOTS;i++)cache->tints[i].valid=false;
	if(!immutable){
		if(cache->shadow_size!=size){
			uint8_t*shadow=malloc(size);
			if(!shadow)return NULL;
			free(cache->shadow);cache->shadow=shadow,cache->shadow_size=size;
		}
	}else if(cache->shadow){
		free(cache->shadow);
		cache->shadow=NULL;
		cache->shadow_size=0;
	}
	if(bo_get(t,&cache->bo,img->header.w,img->header.h,FORMAT_BGRA8888)<0)return NULL;
	if(img->header.cf==LV_COLOR_FORMAT_RGB565){
		/* LVGL puts red in the high five bits: FORMAT_BGR565 here. */
		if(bo_get(t,&cache->raw,img->header.w,img->header.h,FORMAT_BGR565)<0)return NULL;
	}
	gui_gfx_bo*upload=bytes==2?&cache->raw:&cache->bo;
	if(source_sync(u,upload,0,0,img->header.w,img->header.h)<0)return NULL;
	uint64_t start=t->profile?now_us():0;
	if(img->header.cf==LV_COLOR_FORMAT_XRGB8888){
		for(unsigned y=0;y<img->header.h;y++){
			uint32_t*dst=(uint32_t*)((uint8_t*)upload->cpu+(size_t)y*upload->stride);
			const uint32_t*src=(const uint32_t*)(img->data+(size_t)y*img->header.stride);
			for(unsigned x=0;x<img->header.w;x++)dst[x]=src[x]|0xff000000U;
		}
	}else{
		rows(upload->cpu,upload->stride,img->data,img->header.stride,row,img->header.h);
	}
	if(!immutable)rows(cache->shadow,row,img->data,img->header.stride,row,img->header.h);
	if(t->profile){
		t->image_profile.upload_us+=now_us()-start;
		t->image_profile.upload_bytes+=size;
	}
	if(bytes==2){
		struct gfx2d_cmd c={.op=GFX2D_CONVERT,.src=cache->raw.id,.dst=cache->bo.id,.alpha=255,
			.from={0,0,img->header.w,img->header.h},.to={0,0,img->header.w,img->header.h}};
		if(record(u,&c)<0)return NULL;
	}
	cache->key = img->data, cache->format = img->header.cf,
	cache->stride = img->header.stride;
	cache->used = ++t->image_clock, cache->valid = true;
	if(entry_out)*entry_out=cache;
	return &cache->bo;
}

static unsigned glyph_bucket(const lv_font_t*font,uint32_t index){
	uintptr_t key=(uintptr_t)font;
	return (unsigned)(((key>>4)^(key>>12)^(index*2654435761U))&(GLYPH_BUCKETS-1U));
}

static unsigned target_atlas_size(aux_gfx_target*t){
	if(!t->atlas_size){
		int32_t w=t->display?lv_display_get_horizontal_resolution(t->display):0;
		int32_t h=t->display?lv_display_get_vertical_resolution(t->display):0;
		t->atlas_size=(w>=720||h>=720)?ATLAS_SIZE_LARGE:ATLAS_SIZE;
	}
	return t->atlas_size;
}

static int atlas_reset(aux_gfx_unit*u){
	aux_gfx_target*t=u->active;
	unsigned size=target_atlas_size(t);
	if(source_sync(u,&t->atlas,0,0,size,size)<0)return -1;
	while(t->glyphs){aux_gfx_glyph*g=t->glyphs;t->glyphs=g->next;free(g);}
	memset(t->glyph_buckets,0,sizeof(t->glyph_buckets));
	t->atlas_x=t->atlas_y=t->atlas_row=0;
	return 0;
}

static int image_record(aux_gfx_unit*u,const lv_draw_image_dsc_t*d,const lv_image_dsc_t*img,
	const gui_gfx_bo*source,aux_gfx_image*entry,const lv_area_t*origin,const lv_area_t*coverage){
	if(!d->rotation&&d->scale_x==LV_SCALE_NONE&&d->scale_y==LV_SCALE_NONE&&
		!d->recolor_opa&&source->format==u->dest->format&&
		!(img->header.flags&LV_IMAGE_FLAGS_PREMULTIPLIED)&&
		(img->header.cf==LV_COLOR_FORMAT_ARGB8888||
		 img->header.cf==LV_COLOR_FORMAT_XRGB8888||
		 img->header.cf==LV_COLOR_FORMAT_RGB565)){
		bool opaque_src=img->header.cf==LV_COLOR_FORMAT_XRGB8888||
			img->header.cf==LV_COLOR_FORMAT_RGB565;
		bool fast_copy=opaque_src&&d->opa==LV_OPA_COVER;
		struct gfx2d_cmd c={.op=fast_copy?GFX2D_COPY:GFX2D_BLEND};
		if(!command(u,&c,coverage))return 0;
		int32_t sx=(int32_t)c.to.x+u->layer->buf_area.x1-origin->x1;
		int32_t sy=(int32_t)c.to.y+u->layer->buf_area.y1-origin->y1;
		if(sx>=0&&sy>=0&&
			(uint64_t)sx+c.to.w<=img->header.w&&
			(uint64_t)sy+c.to.h<=img->header.h){
			bool opaque_dst=target_dst_opaque(u);
			c.src=source->id;
			c.from=(struct gfx2d_rect){(uint32_t)sx,(uint32_t)sy,c.to.w,c.to.h};
			c.flags=fast_copy?0U:((opaque_src?GFX2D_SRC_OPAQUE:GFX2D_ZERO_PASSTHROUGH)|
				(opaque_dst?GFX2D_DST_OPAQUE:0U));
			c.alpha=fast_copy?0U:d->opa;
			memset(&c.paint,0,sizeof(c.paint));
			return record(u,&c);
		}
	}
	/* Cache scaled or tinted immutable opaque images in GPU BOs so redraws use GFX2D_COPY. */
	if(entry&&(img->header.flags&AUX_LV_IMAGE_FLAG_IMMUTABLE)&&
		!d->rotation&&d->pivot.x==0&&d->pivot.y==0&&
		d->scale_x>0&&d->scale_y>0&&d->opa==LV_OPA_COVER&&
		source->format==u->dest->format&&
		(img->header.cf==LV_COLOR_FORMAT_XRGB8888||img->header.cf==LV_COLOR_FORMAT_RGB565)){
		bool is_scaled=d->scale_x!=LV_SCALE_NONE||d->scale_y!=LV_SCALE_NONE;
		if(is_scaled&&!d->recolor_opa){
			uint32_t sw=(uint32_t)(((uint64_t)img->header.w*(uint32_t)d->scale_x+255U)/256U);
			uint32_t sh=(uint32_t)(((uint64_t)img->header.h*(uint32_t)d->scale_y+255U)/256U);
			if(sw>0&&sh>0&&sw<=4096U&&sh<=4096U){
				if(!entry->scaled_valid||!entry->scaled.id||
					entry->scaled_w!=sw||entry->scaled_h!=sh||
					entry->scaled_sx!=d->scale_x||entry->scaled_sy!=d->scale_y||
					entry->scaled_aa!=(bool)d->antialias){
					if(bo_get(u->active,&entry->scaled,sw,sh,FORMAT_BGRA8888)==0){
						struct gfx2d_cmd pre={
							.op=GFX2D_SCALE,
							.src=source->id,
							.dst=entry->scaled.id,
							.from={0,0,img->header.w,img->header.h},
							.to={0,0,sw,sh},
							.alpha=255,
							.flags=d->antialias?GFX2D_BILINEAR:0,
						};
						if(record(u,&pre)==0){
							entry->scaled_w=sw;
							entry->scaled_h=sh;
							entry->scaled_sx=d->scale_x;
							entry->scaled_sy=d->scale_y;
							entry->scaled_aa=d->antialias;
							entry->scaled_valid=true;
						}
					}
				}
				if(entry->scaled_valid&&entry->scaled.id){
					struct gfx2d_cmd c={.op=GFX2D_COPY};
					if(!command(u,&c,coverage))return 0;
					int32_t sx=(int32_t)c.to.x+u->layer->buf_area.x1-origin->x1;
					int32_t sy=(int32_t)c.to.y+u->layer->buf_area.y1-origin->y1;
					if(sx>=0&&sy>=0&&
						(uint64_t)sx+c.to.w<=entry->scaled_w&&
						(uint64_t)sy+c.to.h<=entry->scaled_h){
						c.src=entry->scaled.id;
						c.from=(struct gfx2d_rect){(uint32_t)sx,(uint32_t)sy,c.to.w,c.to.h};
						c.flags=0;
						c.alpha=0;
						memset(&c.paint,0,sizeof(c.paint));
						return record(u,&c);
					}
				}
			}
		}else if(!is_scaled&&d->recolor_opa&&
			img->header.w<=4096U&&img->header.h<=4096U){
			uint32_t recolor=lv_color_to_u32(d->recolor);
			aux_gfx_tint*slot=NULL,*lru=&entry->tints[0];
			for(unsigned i=0;i<TINT_CACHE_SLOTS;i++){
				aux_gfx_tint*cand=&entry->tints[i];
				if(cand->valid&&cand->bo.id&&
					cand->recolor==recolor&&cand->recolor_opa==d->recolor_opa){
					slot=cand;
					break;
				}
				if(!cand->valid||!cand->bo.id){
					if(lru->valid&&lru->bo.id)lru=cand;
				}else if(lru->valid&&lru->bo.id&&cand->used<lru->used){
					lru=cand;
				}
			}
			if(!slot){
				slot=lru;
				if(bo_get(u->active,&slot->bo,img->header.w,img->header.h,
					FORMAT_BGRA8888)==0){
					struct gfx2d_cmd pre={
						.op=GFX2D_AFFINE,
						.src=source->id,
						.dst=slot->bo.id,
						.from={0,0,img->header.w,img->header.h},
						.to={0,0,img->header.w,img->header.h},
						.alpha=255,
					};
					pre.paint.recolor=recolor;
					pre.paint.recolor_alpha=d->recolor_opa;
					pre.paint.matrix[0]=FP;
					pre.paint.matrix[4]=FP;
					if(record(u,&pre)==0){
						slot->recolor=recolor;
						slot->recolor_opa=d->recolor_opa;
						slot->valid=true;
					}
				}
			}
			if(slot&&slot->valid&&slot->bo.id){
				slot->used=++entry->tint_clock;
				struct gfx2d_cmd c={.op=GFX2D_COPY};
				if(!command(u,&c,coverage))return 0;
				int32_t sx=(int32_t)c.to.x+u->layer->buf_area.x1-origin->x1;
				int32_t sy=(int32_t)c.to.y+u->layer->buf_area.y1-origin->y1;
				if(sx>=0&&sy>=0&&
					(uint64_t)sx+c.to.w<=img->header.w&&
					(uint64_t)sy+c.to.h<=img->header.h){
					c.src=slot->bo.id;
					c.from=(struct gfx2d_rect){(uint32_t)sx,(uint32_t)sy,c.to.w,c.to.h};
					c.flags=0;
					c.alpha=0;
					memset(&c.paint,0,sizeof(c.paint));
					return record(u,&c);
				}
			}
		}
	}
	struct gfx2d_cmd c={.op=GFX2D_AFFINE};
	if(!command(u,&c,coverage))return 0;
	c.src=source->id,c.from=(struct gfx2d_rect){0,0,img->header.w,img->header.h};
	c.alpha=d->opa;
	if(!(img->header.flags&LV_IMAGE_FLAGS_PREMULTIPLIED)&&
		img->header.cf!=LV_COLOR_FORMAT_XRGB8888&&img->header.cf!=LV_COLOR_FORMAT_RGB565)
		c.flags|=GFX2D_SRC_STRAIGHT;
	if(d->antialias&&(d->rotation||d->scale_x!=LV_SCALE_NONE||d->scale_y!=LV_SCALE_NONE))
		c.flags|=GFX2D_BILINEAR;
	c.paint.recolor=lv_color_to_u32(d->recolor),c.paint.recolor_alpha=d->recolor_opa;
	int32_t angle=-d->rotation,low=angle/10,frac=angle-low*10;
	int32_t sn=(lv_trigo_sin(low)*(10-frac)+lv_trigo_sin(low+1)*frac)/10;
	int32_t cs=(lv_trigo_sin(low+90)*(10-frac)+lv_trigo_sin(low+91)*frac)/10;
	sn>>=LV_TRIGO_SHIFT-10,cs>>=LV_TRIGO_SHIFT-10;
	int64_t a=(int64_t)cs*16384/d->scale_x,b=-(int64_t)sn*16384/d->scale_x;
	int64_t e=(int64_t)sn*16384/d->scale_y,f=(int64_t)cs*16384/d->scale_y;
	int64_t ox=origin->x1-u->layer->buf_area.x1+d->pivot.x;
	int64_t oy=origin->y1-u->layer->buf_area.y1+d->pivot.y;
	int64_t tx=(int64_t)d->pivot.x*FP-a*ox-b*oy,ty=(int64_t)d->pivot.y*FP-e*ox-f*oy;
	/* LVGL transforms integer pixel positions; gfx2d transforms pixel centres. */
	tx+=FP/2-(a+b)/2,ty+=FP/2-(e+f)/2;
	if(a<INT32_MIN||a>INT32_MAX||b<INT32_MIN||b>INT32_MAX||e<INT32_MIN||e>INT32_MAX||
		f<INT32_MIN||f>INT32_MAX||tx<INT32_MIN||tx>INT32_MAX||ty<INT32_MIN||ty>INT32_MAX){errno=ERANGE;return -1;}
	c.paint.matrix[0]=a,c.paint.matrix[1]=b,c.paint.matrix[2]=tx;
	c.paint.matrix[3]=e,c.paint.matrix[4]=f,c.paint.matrix[5]=ty;
	return record(u,&c);
}

static int image(aux_gfx_unit*u,lv_draw_task_t*task){
	lv_draw_image_dsc_t*d=task->draw_dsc;
	const lv_image_dsc_t*img=d->src;
	gui_gfx_bo*source=NULL;
	aux_gfx_image*entry_img=NULL;
	if(task->type==LV_DRAW_TASK_TYPE_LAYER){
		lv_layer_t*layer=(lv_layer_t*)d->src;
		img=layer?(const lv_image_dsc_t*)layer->draw_buf:NULL;
		aux_gfx_layer*entry=layer?layer_find(u->active,layer):NULL;
		if(entry){
			if(entry->upload)layer_upload(u->active,entry);
			source=&entry->bo;
		}
	}
	unsigned bytes=img&&img->header.cf==LV_COLOR_FORMAT_RGB565?2:4;
	if(!img||!img->data||(!format_ok(img->header.cf)&&img->header.cf!=LV_COLOR_FORMAT_RGB565)||
		!img->header.w||!img->header.h||(img->header.flags&LV_IMAGE_FLAGS_COMPRESSED)||
		img->header.stride<img->header.w*bytes||img->data_size<(size_t)img->header.stride*img->header.h)return -1;
	if(!source&&!(source=image_bo(u,img,&entry_img)))return -1;
	if(!d->tile)return image_record(u,d,img,source,entry_img,&task->area,&task->_real_area);
	lv_area_t clip;
	if(!lv_area_intersect(&clip,&task->area,&task->clip_area)||
		!lv_area_intersect(&clip,&clip,&u->layer->buf_area))return 0;
	lv_area_t origin=lv_area_get_width(&d->image_area)>=0?d->image_area:task->area;
	int32_t x=origin.x1,y=origin.y1,w=img->header.w,h=img->header.h;
	if(clip.x1>x)x+=(clip.x1-x)/w*w;
	if(clip.y1>y)y+=(clip.y1-y)/h*h;
	for(int32_t row=y;row<=clip.y2;row+=h)for(int32_t col=x;col<=clip.x2;col+=w){
		lv_area_t tile={col,row,col+w-1,row+h-1},area;
		if(lv_area_intersect(&area,&tile,&clip)&&image_record(u,d,img,source,entry_img,&tile,&area)<0)return -1;
	}
	return 0;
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
	unsigned atlas_size=target_atlas_size(t);
	unsigned w=lv_area_get_width(g->letter_coords),h=lv_area_get_height(g->letter_coords);
	if(buf->header.cf!=LV_COLOR_FORMAT_A8||w>atlas_size||h>atlas_size||buf->header.stride<w){
		u->error=ENOTSUP;return;
	}
	if(!w||!h)return;
	if(bo_get(t,&t->atlas,atlas_size,atlas_size,FORMAT_A8)<0){u->error=errno;return;}
	if(!t->atlas_shadow){
		t->atlas_shadow=malloc((size_t)atlas_size*atlas_size);
		if(!t->atlas_shadow){u->error=ENOMEM;return;}
	}
	unsigned bucket=glyph_bucket(g->g->resolved_font,g->g->gid.index);
	aux_gfx_glyph*cached;
	/* The address of a freed font may be that of another one now. */
	if(t->font_serial!=aux_lv_font_serial()){
		for(cached=t->glyphs;cached;cached=cached->next)cached->valid=false;
		t->font_serial=aux_lv_font_serial();
	}
	for(cached=t->glyph_buckets[bucket];cached;cached=cached->hash_next)
		if(cached->font==g->g->resolved_font&&cached->index==g->g->gid.index&&cached->w==w&&cached->h==h)break;
	uint8_t*shadow=cached?t->atlas_shadow+(size_t)cached->y*atlas_size+cached->x:NULL;
	bool immutable=cached&&cached->valid&&
		aux_lv_font_bitmap_immutable(g->g->resolved_font);
	bool changed;
	if(immutable){
		changed=false;
		if(t->profile)t->glyph_profile.hits++;
	}else changed=!source_equal(t,&t->glyph_profile,!cached||!cached->valid,shadow,atlas_size,
		buf->data,buf->header.stride,w,h);
	if(changed&&cached&&list_reads(&u->list,&t->atlas,cached->x,cached->y,w,h))cached=NULL;
	if(!cached){
		if(t->atlas_x+w>atlas_size)t->atlas_x=0,t->atlas_y+=t->atlas_row,t->atlas_row=0;
		if(t->atlas_y+h>atlas_size&&atlas_reset(u)<0){u->error=errno;return;}
		if(!(cached=calloc(1,sizeof(*cached)))){u->error=ENOMEM;return;}
		*cached=(aux_gfx_glyph){.next=t->glyphs,.hash_next=t->glyph_buckets[bucket],
			.font=g->g->resolved_font,.index=g->g->gid.index,
			.x=t->atlas_x,.y=t->atlas_y,.w=w,.h=h};
		t->glyphs=cached,t->glyph_buckets[bucket]=cached;
		t->atlas_x+=w,t->atlas_row=LV_MAX(t->atlas_row,h);
		shadow=t->atlas_shadow+(size_t)cached->y*atlas_size+cached->x;
	}
	if(changed){
		cached->valid=false;
		if(source_sync(u,&t->atlas,cached->x,cached->y,w,h)<0){u->error=errno;return;}
		uint64_t start=t->profile?now_us():0;
		rows((uint8_t*)t->atlas.cpu+cached->y*t->atlas.stride+cached->x,t->atlas.stride,
			buf->data,buf->header.stride,w,h);
		rows(shadow,atlas_size,buf->data,buf->header.stride,w,h);
		cached->valid=true;
		if(t->profile){
			t->glyph_profile.upload_us+=now_us()-start;
			t->glyph_profile.upload_bytes+=(uint64_t)w*h;
		}
	}
	struct gfx2d_cmd c={.op=GFX2D_MASK};
	if(!command(u,&c,g->letter_coords))return;
	c.src=t->atlas.id,c.argb=argb(g->color),c.alpha=g->opa;
	c.from=(struct gfx2d_rect){cached->x+c.to.x+u->layer->buf_area.x1-g->letter_coords->x1,
		cached->y+c.to.y+u->layer->buf_area.y1-g->letter_coords->y1,c.to.w,c.to.h};
	(void)record(u,&c);
}

static int border_piece(
	aux_gfx_unit*u,const struct gfx2d_cmd*base,const lv_area_t*real_area,
	const lv_area_t*piece,bool solid
){
	lv_area_t clip;
	struct gfx2d_cmd c;
	if(!lv_area_intersect(&clip,real_area,piece)||
		!lv_area_intersect(&clip,&clip,&u->task->clip_area)||
		!lv_area_intersect(&clip,&clip,&u->layer->buf_area))return 0;
	if(solid){
		c=(struct gfx2d_cmd){
			.op=GFX2D_FILL,
			.dst=u->dest->id,
			.argb=base->argb,
			.alpha=255,
			.to={clip.x1-u->layer->buf_area.x1,clip.y1-u->layer->buf_area.y1,
				lv_area_get_width(&clip),lv_area_get_height(&clip)},
		};
	}else{
		c=*base;
		c.to=(struct gfx2d_rect){clip.x1-u->layer->buf_area.x1,clip.y1-u->layer->buf_area.y1,
			lv_area_get_width(&clip),lv_area_get_height(&clip)};
	}
	return record(u,&c);
}

static int border_pill(aux_gfx_unit *u, const struct gfx2d_cmd *c,
	const lv_draw_task_t *task, int32_t band, int32_t bw,
	bool solid, bool horizontal)
{
	const lv_area_t *a = &task->area;
	uint32_t sides = c->paint.sides;
	lv_area_t piece;

	if (horizontal) {
		if (sides & (GFX2D_BORDER_TOP | GFX2D_BORDER_BOTTOM |
			     GFX2D_BORDER_LEFT)) {
			piece = (lv_area_t){a->x1, a->y1, a->x1 + band - 1, a->y2};
			if (border_piece(u, c, &task->_real_area, &piece, false) < 0)
				return -1;
		}
		if (sides & (GFX2D_BORDER_TOP | GFX2D_BORDER_BOTTOM |
			     GFX2D_BORDER_RIGHT)) {
			piece = (lv_area_t){a->x2 - band + 1, a->y1, a->x2, a->y2};
			if (border_piece(u, c, &task->_real_area, &piece, false) < 0)
				return -1;
		}
		if (sides & GFX2D_BORDER_TOP) {
			piece = (lv_area_t){a->x1 + band, a->y1, a->x2 - band, a->y1 + bw - 1};
			if (border_piece(u, c, &task->_real_area, &piece, solid) < 0)
				return -1;
		}
		if (sides & GFX2D_BORDER_BOTTOM) {
			piece = (lv_area_t){a->x1 + band, a->y2 - bw + 1, a->x2 - band, a->y2};
			if (border_piece(u, c, &task->_real_area, &piece, solid) < 0)
				return -1;
		}
		return 0;
	}
	if (sides & (GFX2D_BORDER_LEFT | GFX2D_BORDER_RIGHT |
		     GFX2D_BORDER_TOP)) {
		piece = (lv_area_t){a->x1, a->y1, a->x2, a->y1 + band - 1};
		if (border_piece(u, c, &task->_real_area, &piece, false) < 0)
			return -1;
	}
	if (sides & (GFX2D_BORDER_LEFT | GFX2D_BORDER_RIGHT |
		     GFX2D_BORDER_BOTTOM)) {
		piece = (lv_area_t){a->x1, a->y2 - band + 1, a->x2, a->y2};
		if (border_piece(u, c, &task->_real_area, &piece, false) < 0)
			return -1;
	}
	if (sides & GFX2D_BORDER_LEFT) {
		piece = (lv_area_t){a->x1, a->y1 + band, a->x1 + bw - 1, a->y2 - band};
		if (border_piece(u, c, &task->_real_area, &piece, solid) < 0)
			return -1;
	}
	if (sides & GFX2D_BORDER_RIGHT) {
		piece = (lv_area_t){a->x2 - bw + 1, a->y1 + band, a->x2, a->y2 - band};
		if (border_piece(u, c, &task->_real_area, &piece, solid) < 0)
			return -1;
	}
	return 0;
}

static int shape(aux_gfx_unit*u,lv_draw_task_t*task){
	struct gfx2d_cmd c={0};
	if(!command(u,&c,&task->_real_area))return 0;
	struct gfx2d_paint*p=&c.paint;
	switch(task->type){
		case LV_DRAW_TASK_TYPE_BORDER:{
			lv_draw_border_dsc_t*d=task->draw_dsc;
			uint8_t opa=d->opa>=LV_OPA_MAX?255U:d->opa;
			if(opa<=LV_OPA_MIN||d->width<=0)return 0;
			c.op=GFX2D_BORDER,c.argb=argb(d->color),c.alpha=opa,p->width=d->width*FP;
			if(d->side&LV_BORDER_SIDE_TOP)p->sides|=GFX2D_BORDER_TOP;
			if(d->side&LV_BORDER_SIDE_RIGHT)p->sides|=GFX2D_BORDER_RIGHT;
			if(d->side&LV_BORDER_SIDE_BOTTOM)p->sides|=GFX2D_BORDER_BOTTOM;
			if(d->side&LV_BORDER_SIDE_LEFT)p->sides|=GFX2D_BORDER_LEFT;
			if (!paint_set_box(u, &c, &task->area, d->radius,
					   d->width, false)) {
				errno = ERANGE;
				return -1;
			}
			int32_t w=lv_area_get_width(&task->area),h=lv_area_get_height(&task->area);
			int32_t bw=d->width;
			if(bw>0&&w>0&&h>0&&p->sides){
				int32_t limit=LV_MIN(w,h)*FP/2;
				int32_t r_fp=d->radius>=LV_RADIUS_CIRCLE?limit:LV_MIN(d->radius*FP,limit);
				int32_t r=(r_fp+FP-1)/FP;
				int32_t band=LV_MAX(r,bw)+1;
				if (w > 2 * band && h > 2 * band &&
				    (uint64_t)(w - 2 * band) * (uint64_t)(h - 2 * band) >= 2048U) {
					const lv_area_t*a=&task->area;
					bool solid=opa==255U;
					lv_area_t piece;
					if(p->sides&(GFX2D_BORDER_TOP|GFX2D_BORDER_LEFT)){
						piece=(lv_area_t){a->x1,a->y1,a->x1+band-1,a->y1+band-1};
						if(border_piece(u,&c,&task->_real_area,&piece,false)<0)return -1;
					}
					if(p->sides&(GFX2D_BORDER_TOP|GFX2D_BORDER_RIGHT)){
						piece=(lv_area_t){a->x2-band+1,a->y1,a->x2,a->y1+band-1};
						if(border_piece(u,&c,&task->_real_area,&piece,false)<0)return -1;
					}
					if(p->sides&(GFX2D_BORDER_BOTTOM|GFX2D_BORDER_LEFT)){
						piece=(lv_area_t){a->x1,a->y2-band+1,a->x1+band-1,a->y2};
						if(border_piece(u,&c,&task->_real_area,&piece,false)<0)return -1;
					}
					if(p->sides&(GFX2D_BORDER_BOTTOM|GFX2D_BORDER_RIGHT)){
						piece=(lv_area_t){a->x2-band+1,a->y2-band+1,a->x2,a->y2};
						if(border_piece(u,&c,&task->_real_area,&piece,false)<0)return -1;
					}
					if(p->sides&GFX2D_BORDER_TOP){
						piece=(lv_area_t){a->x1+band,a->y1,a->x2-band,a->y1+bw-1};
						if(border_piece(u,&c,&task->_real_area,&piece,solid)<0)return -1;
					}
					if(p->sides&GFX2D_BORDER_BOTTOM){
						piece=(lv_area_t){a->x1+band,a->y2-bw+1,a->x2-band,a->y2};
						if(border_piece(u,&c,&task->_real_area,&piece,solid)<0)return -1;
					}
					if(p->sides&GFX2D_BORDER_LEFT){
						piece=(lv_area_t){a->x1,a->y1+band,a->x1+bw-1,a->y2-band};
						if(border_piece(u,&c,&task->_real_area,&piece,solid)<0)return -1;
					}
					if(p->sides&GFX2D_BORDER_RIGHT){
						piece=(lv_area_t){a->x2-bw+1,a->y1+band,a->x2,a->y2-band};
						if(border_piece(u,&c,&task->_real_area,&piece,solid)<0)return -1;
					}
					return 0;
				} else if (w > 2 * band && h > 2 * bw &&
					   (uint64_t)(w - 2 * band) *
					   (uint64_t)(h - 2 * bw) >= 2048U) {
					return border_pill(u, &c, task, band,
							   bw, opa == 255U,
							   true);
				} else if (h > 2 * band && w > 2 * bw &&
					   (uint64_t)(h - 2 * band) *
					   (uint64_t)(w - 2 * bw) >= 2048U) {
					return border_pill(u, &c, task, band,
							   bw, opa == 255U,
							   false);
				}
			}
			break;
		}
		case LV_DRAW_TASK_TYPE_BOX_SHADOW:{
			lv_draw_box_shadow_dsc_t*d=task->draw_dsc;
			int32_t pad = (d->width + 1) / 2 +
				LV_ABS(d->spread) +
				LV_MAX(LV_ABS(d->ofs_x), LV_ABS(d->ofs_y));

			c.op=GFX2D_SHADOW,c.argb=argb(d->color),c.alpha=d->opa;
			p->blur=d->width*FP/2,p->spread=d->spread*FP,p->offset[0]=d->ofs_x*FP,p->offset[1]=d->ofs_y*FP;
			if(!d->bg_cover)c.flags|=GFX2D_SHADOW_KNOCKOUT;
			if (!paint_set_box(u, &c, &task->area, d->radius,
					   pad, false)) {
				errno = ERANGE;
				return -1;
			}
			break;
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
			if (!paint_set_box(u, &c, &d->area, d->radius, 0, false)) {
				errno = ERANGE;
				return -1;
			}
			if(task->_real_area.x1>=d->area.x1&&task->_real_area.y1>=d->area.y1&&
				task->_real_area.x2<=d->area.x2&&task->_real_area.y2<=d->area.y2){
				int32_t w=lv_area_get_width(&d->area),h=lv_area_get_height(&d->area);
				if(d->radius<=0)return 0;
				if(w>0&&h>0){
					int32_t limit=LV_MIN(w,h)*FP/2;
					int32_t r_fp=d->radius>=LV_RADIUS_CIRCLE?limit:LV_MIN(d->radius*FP,limit);
					int32_t r=(r_fp+FP-1)/FP+1;
					if(2*r<w&&2*r<h&&(uint64_t)(w-2*r)*(uint64_t)h>=4096U){
						const lv_area_t*a=&d->area;
						lv_area_t piece;
						piece=(lv_area_t){a->x1,a->y1,a->x1+r-1,a->y1+r-1};
						if(border_piece(u,&c,&task->_real_area,&piece,false)<0)return -1;
						piece=(lv_area_t){a->x2-r+1,a->y1,a->x2,a->y1+r-1};
						if(border_piece(u,&c,&task->_real_area,&piece,false)<0)return -1;
						piece=(lv_area_t){a->x1,a->y2-r+1,a->x1+r-1,a->y2};
						if(border_piece(u,&c,&task->_real_area,&piece,false)<0)return -1;
						piece=(lv_area_t){a->x2-r+1,a->y2-r+1,a->x2,a->y2};
						if(border_piece(u,&c,&task->_real_area,&piece,false)<0)return -1;
						return 0;
					}
				}
			}
			break;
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

static int render_task(aux_gfx_unit*u,lv_layer_t*layer,lv_draw_task_t*task){
	aux_gfx_target*t=target_find(u,layer);
	int r;
	u->active=t,u->layer=layer,u->task=task,u->error=0;
	if(task->type==LV_DRAW_TASK_TYPE_LAYER){
		lv_layer_t*source=(lv_layer_t*)((lv_draw_image_dsc_t*)task->draw_dsc)->src;
		if(source&&source->all_tasks_added&&!source->draw_task_head&&!source->draw_buf)return 0;
	}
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
	if(t->pending.count+u->list.count>GFX2D_MAX_OPS&&flush_target(t)<0)return -1;
	size_t old=t->pending.count;
	for(size_t i=0;i<u->list.count;i++)if(gui_gfx2d_record(&t->pending,&u->list.ops[i])<0){
		t->pending.count=old;
		return -1;
	}
	t->pending_task[t->pending_tasks++]=task;
	task->state=LV_DRAW_TASK_STATE_IN_PROGRESS;
	aux_gfx_layer*entry=layer_find(t,layer);
	if(entry)entry->dirty=true,entry->cursor=task;
	else t->cursor=task;
	return 0;
}

static int render(aux_gfx_unit*u,lv_layer_t*layer,lv_draw_task_t*task){
	aux_gfx_target*t=target_find(u,layer);
	uint64_t start=t&&t->profile?now_us():0;
	int r=render_task(u,layer,task);
	if(r<0&&t)for(unsigned i=0;i<CACHE_SIZE;i++)t->images[i].valid=false;
	if(t&&t->profile)t->record_us+=now_us()-start;
	return r;
}

static int32_t software_dispatch(lv_draw_unit_t*base,lv_layer_t*layer){
	aux_gfx_target*t=target_find(unit,layer);
	if(t&&t->generating)return LV_DRAW_UNIT_IDLE;
	lv_draw_task_t*task=lv_draw_get_next_available_task(layer,NULL,1);
	bool pending=task!=NULL;
	unsigned type=task?task->type:0;
	for(unsigned i=0;i<unit->software_count;i++)if(unit->software[i].base==base){
		if(pending){
			(void)flush_all(unit);
			for(aux_gfx_target*target=unit->targets;target;target=target->next)
				for(aux_gfx_layer*entry=target->layers;entry;entry=entry->next)
					layer_copyback(target,entry);
		}
		if(task&&task->type==LV_DRAW_TASK_TYPE_LAYER){
			lv_layer_t*source=(lv_layer_t*)((lv_draw_image_dsc_t*)task->draw_dsc)->src;
			if(source&&source->draw_task_head){
				task->state=LV_DRAW_TASK_STATE_WAITING;
				lv_draw_dispatch_request();
				return LV_DRAW_UNIT_IDLE;
			}
		}
		uint64_t start=t&&t->profile?now_us():0;
		int32_t r=unit->software[i].dispatch(base,layer);
		if(t&&t->profile&&pending)t->replay_us+=now_us()-start;
		if(t&&pending&&r>0){
			t->stats.software_tasks++;
			if(type<ARRAY_SIZE(t->stats.software_by_type))t->stats.software_by_type[type]++;
			if(t->inventory&&type<ARRAY_SIZE(t->tasks))t->tasks[type]++;
			aux_gfx_layer*entry=layer_find(t,layer);
			if(entry)entry->upload=true;
			if(type<32&&!(t->reported_software&(1U<<type))&&diagnostics()){
				t->reported_software|=1U<<type;
				fprintf(stderr,"gfx2d software: task=%u format=%u failed=%u\n",type,layer->color_format,t->failed);
			}
		}
		return r;
	}
	return LV_DRAW_UNIT_IDLE;
}

static int32_t wait(lv_draw_unit_t*base){
	aux_gfx_unit*u=(aux_gfx_unit*)base;
	int result=0;
	for(aux_gfx_target*t=u->targets;t;t=t->next)if(!t->generating&&t->pending.count){
		if(t->pending_checkpoint==t->pending.count){
			if(flush_target(t)<0)result=-1;
		}else{
			t->pending_checkpoint=t->pending.count;
			lv_draw_dispatch_request();
		}
	}
	return result;
}

static bool layer_recorded(aux_gfx_target*t,lv_layer_t*layer){
	if(!layer||!layer->all_tasks_added)return false;
	if(!layer->draw_buf)return !layer->draw_task_head;
	for(lv_draw_task_t*task=layer->draw_task_head;task;task=task->next)
		if(task->state!=LV_DRAW_TASK_STATE_READY&&!queued(t,task))return false;
	return true;
}

static int32_t dispatch_tasks(lv_draw_unit_t*base,lv_layer_t*layer){
	aux_gfx_unit*u=(aux_gfx_unit*)base;
	aux_gfx_target*t=target_find(u,layer);
	lv_draw_task_t*task;
	if(t){
		aux_gfx_layer*entry=layer_find(t,layer);
		lv_draw_task_t*cursor=entry?entry->cursor:layer->parent?NULL:t->cursor;
		for(task=cursor?cursor->next:layer->draw_task_head;task;task=task->next){
			if(task->state==LV_DRAW_TASK_STATE_READY||queued(t,task))continue;
			if(task->type==LV_DRAW_TASK_TYPE_LAYER){
				lv_layer_t*source=(lv_layer_t*)((lv_draw_image_dsc_t*)task->draw_dsc)->src;
				aux_gfx_layer*entry=source?layer_find(t,source):NULL;
				if(entry&&entry->completed==task){
					if(source->draw_task_head){task=NULL;break;}
					entry->completed=NULL,task->state=LV_DRAW_TASK_STATE_READY;
					lv_draw_dispatch_request();
					return 1;
				}
			}
			if(task->state==LV_DRAW_TASK_STATE_WAITING&&task->type==LV_DRAW_TASK_TYPE_LAYER&&
				task->preferred_draw_unit_id==AUX_GFX_UNIT&&
				layer_recorded(t,(lv_layer_t*)((lv_draw_image_dsc_t*)task->draw_dsc)->src))
				task->state=LV_DRAW_TASK_STATE_QUEUED;
			if(task->state!=LV_DRAW_TASK_STATE_QUEUED||task->preferred_draw_unit_id!=AUX_GFX_UNIT)task=NULL;
			break;
		}
	}else task=lv_draw_get_next_available_task(layer,NULL,AUX_GFX_UNIT);
	if(!task)return LV_DRAW_UNIT_IDLE;
	errno=0;
	if(!supported(u,layer,task)||render(u,layer,task)<0){
		int saved=errno;
		if(t&&t->inventory&&task->type<ARRAY_SIZE(t->fallbacks))t->fallbacks[task->type]++;
		if(t&&task->type<32&&!(t->reported_fallback&(1U<<task->type))&&diagnostics()){
			t->reported_fallback|=1U<<task->type;
			fprintf(stderr,"gfx2d fallback: task=%u format=%u error=%s\n",
				task->type,layer->color_format,strerror(saved?:ENOTSUP));
		}
		errno=saved;
		if(t&&(errno==EPIPE||errno==ECONNRESET||errno==ENOTCONN||errno==EBADF))t->failed=true;
		task->preferred_draw_unit_id=1,task->preference_score=100;
	}else{
		if(t&&t->inventory&&task->type<ARRAY_SIZE(t->tasks))t->tasks[task->type]++;
		task->state=t&&queued(t,task)?LV_DRAW_TASK_STATE_IN_PROGRESS:LV_DRAW_TASK_STATE_READY;
	}
	lv_draw_dispatch_request();
	return 1;
}

static int32_t dispatch(lv_draw_unit_t*base,lv_layer_t*layer){
	aux_gfx_target*t=target_find((aux_gfx_unit*)base,layer);
	if(t&&t->generating)return LV_DRAW_UNIT_IDLE;
	uint64_t start=t&&t->profile?now_us():0;
	int32_t r,count=0;
	do{
		r=dispatch_tasks(base,layer);
		if(r>0)count+=r;
	}while(r>0&&count<GFX2D_MAX_OPS);
	if(t&&t->profile)t->dispatch_us+=now_us()-start;
	return count?:r;
}

static void layer_deinit(lv_display_t*display,lv_layer_t*layer){
	if(unit)for(aux_gfx_target*t=unit->targets;t;t=t->next)if(t->display==display){
		aux_gfx_layer*entry=layer_find(t,layer);
		if(entry){
			layer_bind(t,entry,NULL);
			entry->completed=NULL,entry->cursor=NULL;
			entry->dirty=false,entry->upload=false,entry->stale=false;
		}
		if(t->layer_deinit)t->layer_deinit(display,layer);
		break;
	}
}

static void generation_end(aux_gfx_target*t){
	if(t->generating){
		if(t->automatic){
			for(lv_layer_t*layer=t->display->layer_head;layer;layer=layer->next)
				for(lv_draw_task_t*task=layer->draw_task_head;task;task=task->next)
					if(!supported(unit,layer,task))t->frame_software=true;
			if(t->frame_software)for(lv_layer_t*layer=t->display->layer_head;layer;layer=layer->next)
				for(lv_draw_task_t*task=layer->draw_task_head;task;task=task->next)
					if(task->preferred_draw_unit_id==AUX_GFX_UNIT)
						task->preferred_draw_unit_id=1,task->preference_score=100;
		}
		t->generating=false;
		lv_draw_dispatch_resume(t->display);
	}
}

static void generation_done(lv_event_t*event){
	aux_gfx_target*t=lv_event_get_user_data(event);
	if(lv_event_get_target(event)==lv_display_get_layer_sys(t->display))generation_end(t);
}

static void scroll_fallback(aux_gfx_target *t, lv_display_t *display,
			    lv_area_t *rects, unsigned int *rcount,
			    unsigned int last)
{
	lv_area_t sr;

	if (!t->scroll_pending)
		return;
	sr = t->scroll_rect;
	t->scroll_pending = false;
	if (display->inv_p < LV_INV_BUF_SIZE) {
		display->inv_areas[display->inv_p] = sr;
		display->inv_area_joined[display->inv_p] = 0;
		display->inv_p++;
	} else {
		lv_area_join(&display->inv_areas[last],
			     &display->inv_areas[last], &sr);
		display->inv_area_joined[last] = 0;
	}
	if (rects && rcount) {
		if (*rcount < DIRTY_RECT_MAX)
			rects[(*rcount)++] = sr;
		else
			lv_area_join(&rects[0], &rects[0], &sr);
	}
}

static bool obj_has_bg_pattern(const lv_obj_t *obj)
{
	const lv_grad_dsc_t *grad;

	if (lv_obj_get_style_bg_grad_dir(obj, LV_PART_MAIN) != LV_GRAD_DIR_NONE)
		return true;
	grad = lv_obj_get_style_bg_grad(obj, LV_PART_MAIN);
	if (grad && grad->dir != LV_GRAD_DIR_NONE)
		return true;
	return lv_obj_get_style_bg_image_src(obj, LV_PART_MAIN) != NULL;
}

static void area_inset_border(const lv_obj_t *obj, lv_area_t *area)
{
	int32_t bw = lv_obj_get_style_border_width(obj, LV_PART_MAIN);
	lv_border_side_t side;

	if (bw <= 0 || lv_obj_get_style_border_opa(obj, LV_PART_MAIN) <= LV_OPA_MIN)
		return;
	side = lv_obj_get_style_border_side(obj, LV_PART_MAIN);
	if (side & LV_BORDER_SIDE_LEFT)
		area->x1 += bw;
	if (side & LV_BORDER_SIDE_RIGHT)
		area->x2 -= bw;
	if (side & LV_BORDER_SIDE_TOP)
		area->y1 += bw;
	if (side & LV_BORDER_SIDE_BOTTOM)
		area->y2 -= bw;
}

static bool layer_children_overlap(lv_obj_t *layer_obj, const lv_area_t *clip)
{
	uint32_t count;

	if (!layer_obj)
		return false;
	count = lv_obj_get_child_count(layer_obj);
	for (uint32_t i = 0; i < count; i++) {
		lv_obj_t *child = lv_obj_get_child(layer_obj, (int32_t)i);

		if (!child || lv_obj_has_flag(child, LV_OBJ_FLAG_HIDDEN))
			continue;
		if (lv_area_is_on(&child->coords, clip))
			return true;
	}
	return false;
}

static bool scroll_blit(lv_display_t *display, lv_obj_t *obj,
			int32_t dx, int32_t dy)
{
	aux_gfx_target *t = NULL;
	lv_obj_t *screen, *cur, *parent;
	lv_area_t clip, hor_sb, ver_sb, ver_strip, hor_strip;
	lv_area_t extra_invs[LV_INV_BUF_SIZE];
	unsigned int extra_count = 0;
	bool opaque_bg, has_ver_sb = false, has_hor_sb = false;
	int32_t w, h, mw, mh;
	uint32_t shift;

	if (!unit || !display)
		return false;
	for (aux_gfx_target *cand = unit->targets; cand; cand = cand->next) {
		if (cand->display == display) {
			t = cand;
			break;
		}
	}
	if (!t)
		return false;
	if (!obj || (dx == 0 && dy == 0)) {
		if (t->scroll_pending) {
			lv_area_t prev = t->scroll_rect;

			t->scroll_pending = false;
			lv_inv_area(display, &prev);
		}
		return false;
	}
	if (dx != 0)
		goto cancel_pending;
	if (!t->double_buffered || !t->swapped_once || t->failed ||
	    t->frame_software || !t->dest[0].id || !t->dest[1].id ||
	    display->render_mode != LV_DISPLAY_RENDER_MODE_DIRECT ||
	    lv_display_get_rotation(display) != LV_DISPLAY_ROTATION_0 ||
	    !lv_display_is_invalidation_enabled(display))
		goto cancel_pending;
	screen = lv_display_get_screen_active(display);
	if (!screen || lv_obj_get_screen(obj) != screen)
		goto cancel_pending;
	if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN) ||
	    lv_obj_get_layer_type(obj) != LV_LAYER_TYPE_NONE ||
	    lv_obj_get_style_opa(obj, LV_PART_MAIN) < LV_OPA_COVER ||
	    lv_obj_get_style_radius(obj, LV_PART_MAIN) > 0 ||
	    obj_has_bg_pattern(obj))
		goto cancel_pending;

	clip = obj->coords;
	area_inset_border(obj, &clip);
	opaque_bg = lv_obj_get_style_bg_opa(obj, LV_PART_MAIN) >= LV_OPA_COVER;
	for (cur = obj; (parent = lv_obj_get_parent(cur)) != NULL; cur = parent) {
		lv_area_t pbox;

		if (lv_obj_has_flag(parent, LV_OBJ_FLAG_HIDDEN) ||
		    lv_obj_get_layer_type(parent) != LV_LAYER_TYPE_NONE ||
		    lv_obj_get_style_opa(parent, LV_PART_MAIN) < LV_OPA_COVER ||
		    lv_obj_get_style_radius(parent, LV_PART_MAIN) > 0)
			goto cancel_pending;
		if (!opaque_bg) {
			if (obj_has_bg_pattern(parent))
				goto cancel_pending;
			if (lv_obj_get_style_bg_opa(parent, LV_PART_MAIN) >= LV_OPA_COVER)
				opaque_bg = true;
		}
		pbox = parent->coords;
		area_inset_border(parent, &pbox);
		if (!lv_area_intersect(&clip, &clip, &pbox))
			goto cancel_pending;
	}
	if (!opaque_bg)
		goto cancel_pending;
	mw = (int32_t)t->client->mapped_info.width;
	mh = (int32_t)t->client->mapped_info.height;
	if (mw <= 0 || mh <= 0)
		goto cancel_pending;
	{
		lv_area_t bounds = {0, 0, mw - 1, mh - 1};

		if (!lv_area_intersect(&clip, &clip, &bounds))
			goto cancel_pending;
	}

	lv_obj_get_scrollbar_area(obj, &hor_sb, &ver_sb);
	if (ver_sb.x2 >= ver_sb.x1 && ver_sb.y2 >= ver_sb.y1) {
		if (ver_sb.x1 > clip.x1 && ver_sb.x1 <= clip.x2) {
			ver_strip = (lv_area_t){ver_sb.x1, clip.y1, clip.x2, clip.y2};
			clip.x2 = ver_sb.x1 - 1;
			has_ver_sb = true;
		} else if (ver_sb.x2 >= clip.x1 && ver_sb.x2 < clip.x2) {
			ver_strip = (lv_area_t){clip.x1, clip.y1, ver_sb.x2, clip.y2};
			clip.x1 = ver_sb.x2 + 1;
			has_ver_sb = true;
		}
	}
	if (hor_sb.x2 >= hor_sb.x1 && hor_sb.y2 >= hor_sb.y1 &&
	    hor_sb.y1 > clip.y1 && hor_sb.y1 <= clip.y2) {
		hor_strip = (lv_area_t){clip.x1, hor_sb.y1, clip.x2, clip.y2};
		clip.y2 = hor_sb.y1 - 1;
		has_hor_sb = true;
	}

	w = lv_area_get_width(&clip);
	h = lv_area_get_height(&clip);
	shift = (uint32_t)(dy > 0 ? dy : -dy);
	if (w < 64 || h < 64 || shift == 0 || shift * 4U >= (uint32_t)h * 3U)
		goto cancel_pending;

	{
		uint32_t ccount = lv_obj_get_child_count(obj);

		for (uint32_t i = 0; i < ccount; i++) {
			lv_obj_t *c = lv_obj_get_child(obj, (int32_t)i);

			if (c && !lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN) &&
			    lv_obj_has_flag(c, LV_OBJ_FLAG_FLOATING))
				goto cancel_pending;
		}
	}
	for (cur = obj; (parent = lv_obj_get_parent(cur)) != NULL; cur = parent) {
		uint32_t pcount = lv_obj_get_child_count(parent);
		bool after = false;

		for (uint32_t i = 0; i < pcount; i++) {
			lv_obj_t *sib = lv_obj_get_child(parent, (int32_t)i);

			if (!after) {
				if (sib == cur)
					after = true;
				continue;
			}
			if (sib && !lv_obj_has_flag(sib, LV_OBJ_FLAG_HIDDEN) &&
			    lv_area_is_on(&sib->coords, &clip))
				goto cancel_pending;
		}
	}
	if (layer_children_overlap(lv_display_get_layer_top(display), &clip) ||
	    layer_children_overlap(lv_display_get_layer_sys(display), &clip))
		goto cancel_pending;

	for (uint32_t i = 0; i < display->inv_p; i++) {
		if (!display->inv_area_joined[i] &&
		    lv_area_is_in(&clip, &display->inv_areas[i], 0))
			goto cancel_pending;
	}

	if (t->scroll_pending) {
		bool same_rect = t->scroll_rect.x1 == clip.x1 &&
			t->scroll_rect.y1 == clip.y1 &&
			t->scroll_rect.x2 == clip.x2 &&
			t->scroll_rect.y2 == clip.y2;

		if (same_rect && ((t->scroll_dy > 0) == (dy > 0))) {
			int64_t total_dy = (int64_t)t->scroll_dy + (int64_t)dy;
			uint64_t total_shift = total_dy > 0 ?
				(uint64_t)total_dy : (uint64_t)-total_dy;

			if (total_shift * 4ULL >= (uint64_t)h * 3ULL)
				goto cancel_pending;
			t->scroll_dy = (int32_t)total_dy;
		} else {
			goto cancel_pending;
		}
	} else {
		t->scroll_rect = clip;
		t->scroll_dy = dy;
		t->scroll_pending = true;
	}

	for (uint32_t i = 0; i < display->inv_p; ) {
		lv_area_t *a, ov, shifted;
		bool has_shifted;

		if (display->inv_area_joined[i]) {
			i++;
			continue;
		}
		a = &display->inv_areas[i];
		if (!lv_area_intersect(&ov, a, &clip)) {
			i++;
			continue;
		}
		shifted = (lv_area_t){ov.x1, ov.y1 + dy, ov.x2, ov.y2 + dy};
		has_shifted = lv_area_intersect(&shifted, &shifted, &clip);
		if (lv_area_is_in(a, &clip, 0)) {
			if (has_shifted) {
				*a = shifted;
				i++;
			} else {
				uint32_t last_idx = --display->inv_p;

				if (i < last_idx) {
					display->inv_areas[i] =
						display->inv_areas[last_idx];
					display->inv_area_joined[i] =
						display->inv_area_joined[last_idx];
				}
				display->inv_area_joined[last_idx] = 0;
			}
		} else {
			if (has_shifted && extra_count < LV_INV_BUF_SIZE)
				extra_invs[extra_count++] = shifted;
			i++;
		}
	}
	for (unsigned int k = 0; k < extra_count; k++)
		lv_inv_area(display, &extra_invs[k]);

	{
		lv_area_t strip = clip;

		if (dy < 0)
			strip.y1 = clip.y2 - (int32_t)shift + 1;
		else
			strip.y2 = clip.y1 + (int32_t)shift - 1;
		lv_inv_area(display, &strip);
	}
	if (has_ver_sb)
		lv_inv_area(display, &ver_strip);
	if (has_hor_sb)
		lv_inv_area(display, &hor_strip);
	t->scroll_hits++;
	return true;

cancel_pending:
	t->scroll_misses++;
	if (t->scroll_pending) {
		lv_area_t prev = t->scroll_rect;

		t->scroll_pending = false;
		lv_inv_area(display, &prev);
	}
	return false;
}

static void render_begin(lv_event_t*event){
	aux_gfx_target*t=lv_event_get_user_data(event);
	lv_display_t*display=t->display;
	lv_area_t bounds={0},rects[DIRTY_RECT_MAX];
	unsigned last=0,rcount=0;
	uint64_t sum_area=0;
	bool found=false,overflow=false;
	if(t->profile)t->callbacks++;
	if(t->automatic&&t->enabled){
		if(!t->available){
			bool available=false;
			uint64_t start=t->profile?now_us():0;
			t->available=!gui_gfx2d_available(t->client,&available)&&available;
			if(t->profile)t->available_us+=now_us()-start;
		}
		t->frame_software=!t->available;
		if (!t->available) {
			scroll_fallback(t, display, NULL, NULL, 0);
			return;
		}
	}
	if (t->failed || display->render_mode != LV_DISPLAY_RENDER_MODE_DIRECT ||
	    t->client->info.format != WINDOW_FORMAT_BGRA8888 ||
	    lv_obj_has_flag(lv_display_get_layer_sys(display),
			    LV_OBJ_FLAG_HIDDEN)) {
		scroll_fallback(t, display, NULL, NULL, 0);
		return;
	}
	if (!t->enabled)
		return;
	for(unsigned i=0;i<display->inv_p;i++)if(!display->inv_area_joined[i]){
		const lv_area_t*a=&display->inv_areas[i];
		if(!found)bounds=*a;
		else lv_area_join(&bounds,&bounds,a);
		if(rcount<DIRTY_RECT_MAX)rects[rcount++]=*a;
		else overflow=true;
		int32_t aw=lv_area_get_width(a),ah=lv_area_get_height(a);
		if(aw>0&&ah>0)sum_area+=(uint64_t)aw*(uint64_t)ah;
		found=true,last=i;
	}
	if(!found)return;
	uint64_t bounds_area=(uint64_t)LV_MAX(0,lv_area_get_width(&bounds))*
		(uint64_t)LV_MAX(0,lv_area_get_height(&bounds));
	bool keep_separate=!overflow&&rcount>1U&&bounds_area>sum_area*2U;
	if(!keep_separate){
		for(unsigned i=0;i<display->inv_p;i++)display->inv_area_joined[i]=1;
		display->inv_areas[last]=bounds,display->inv_area_joined[last]=0;
		rects[0]=bounds;
		rcount=1U;
	}
	gui_window_client*c=t->client;
	bool scroll_used = false;

	if(c->mapping&&display->buf_act&&!t->swap_disabled&&
		!(c->eink_output&&c->eink_output->enabled)&&
		c->mapped_info.width==(uint32_t)lv_display_get_horizontal_resolution(display)&&
		c->mapped_info.height==(uint32_t)lv_display_get_vertical_resolution(display)){
		if(t->dest[0].id&&(t->pixels!=c->mapping||t->generation!=c->mapped_info.generation)){
			(void)flush_target(t);
			dest_release(t, true);
		}
		if(!t->dest[0].id&&
			gui_gfx2d_bo_import(c,&c->mapped,c->mapped_info.width,c->mapped_info.height,
				c->mapped_info.stride,FORMAT_BGRA8888,&t->dest[0])==0){
			t->pixels=c->mapping,t->generation=c->mapped_info.generation;
		}
		if(t->dest[0].id&&!t->dest[1].id){
			if (t->dest_spare.id &&
			    t->dest_spare.width == c->mapped_info.width &&
			    t->dest_spare.height == c->mapped_info.height &&
			    t->dest_spare.stride == c->mapped_info.stride &&
			    t->dest_spare.cpu) {
				t->dest[1] = t->dest_spare;
				memset(&t->dest_spare, 0, sizeof(t->dest_spare));
			} else if (gui_gfx2d_bo_create(
					c, c->mapped_info.width,
					c->mapped_info.height,
					c->mapped_info.stride,
					FORMAT_BGRA8888, &t->dest[1]) < 0 ||
				   t->dest[1].stride != c->mapped_info.stride ||
				   !t->dest[1].cpu) {
				if (t->dest[1].id)
					(void)gui_gfx2d_bo_release(c, &t->dest[1]);
				t->swap_disabled = true;
			}
		}
		if(t->dest[0].id&&t->dest[1].id&&!t->swap_disabled){
			void*pixels=dest_cpu(t,t->back);
			if(pixels){
				t->double_buffered=true;
				display->buf_act->data=pixels;
				display->buf_act->unaligned_data=pixels;
				lv_area_t cover[DIRTY_RECT_MAX + 1];
				unsigned cover_count = rcount;

				memcpy(cover, rects, rcount * sizeof(*rects));
				if (t->scroll_pending && t->swapped_once) {
					cover[cover_count++] = t->scroll_rect;
					scroll_used = true;
				}
				if(t->prev_dirty_valid&&t->prev_dirty_count){
					int32_t w=(int32_t)c->mapped_info.width;
					int32_t h=(int32_t)c->mapped_info.height;
					for(unsigned p=0;p<t->prev_dirty_count;p++){
						int32_t px1=LV_CLAMP(0,t->prev_dirty[p].x1,w-1);
						int32_t py1=LV_CLAMP(0,t->prev_dirty[p].y1,h-1);
						int32_t px2=LV_CLAMP(0,t->prev_dirty[p].x2,w-1);
						int32_t py2=LV_CLAMP(0,t->prev_dirty[p].y2,h-1);
						if(px2<px1||py2<py1)continue;
						bool covered=false;
						int best=-1;
						uint64_t best_ov=0;
						for (unsigned k = 0; k < cover_count; k++) {
							int32_t cx1 = LV_CLAMP(0, cover[k].x1, w - 1);
							int32_t cy1 = LV_CLAMP(0, cover[k].y1, h - 1);
							int32_t cx2 = LV_CLAMP(0, cover[k].x2, w - 1);
							int32_t cy2 = LV_CLAMP(0, cover[k].y2, h - 1);
							if(cx1<=px1&&cy1<=py1&&cx2>=px2&&cy2>=py2){
								covered=true;
								break;
							}
							int32_t ox1=LV_MAX(px1,cx1),oy1=LV_MAX(py1,cy1);
							int32_t ox2=LV_MIN(px2,cx2),oy2=LV_MIN(py2,cy2);
							if(ox2>=ox1&&oy2>=oy1){
								uint64_t ov=(uint64_t)(ox2-ox1+1)*(uint64_t)(oy2-oy1+1);
								if(ov>best_ov)best_ov=ov,best=(int)k;
							}
						}
						if(covered)continue;
						lv_area_t strips[4];
						unsigned nstrips=0;
						if(best<0){
							strips[nstrips++]=(lv_area_t){px1,py1,px2,py2};
						}else{
							int32_t bx1 = LV_CLAMP(0, cover[best].x1, w - 1);
							int32_t by1 = LV_CLAMP(0, cover[best].y1, h - 1);
							int32_t bx2 = LV_CLAMP(0, cover[best].x2, w - 1);
							int32_t by2 = LV_CLAMP(0, cover[best].y2, h - 1);
							int32_t my1=LV_MAX(py1,by1),my2=LV_MIN(py2,by2);
							if(py1<by1)strips[nstrips++]=(lv_area_t){px1,py1,px2,by1-1};
							if(py2>by2)strips[nstrips++]=(lv_area_t){px1,by2+1,px2,py2};
							if(px1<bx1&&my2>=my1)strips[nstrips++]=(lv_area_t){px1,my1,bx1-1,my2};
							if(px2>bx2&&my2>=my1)strips[nstrips++]=(lv_area_t){bx2+1,my1,px2,my2};
						}
						for(unsigned s=0;s<nstrips;s++){
							bool strip_covered=false;
							for (unsigned k = 0; k < cover_count; k++) {
								int32_t cx1 = LV_CLAMP(0, cover[k].x1, w - 1);
								int32_t cy1 = LV_CLAMP(0, cover[k].y1, h - 1);
								int32_t cx2 = LV_CLAMP(0, cover[k].x2, w - 1);
								int32_t cy2 = LV_CLAMP(0, cover[k].y2, h - 1);
								if(cx1<=strips[s].x1&&cy1<=strips[s].y1&&
									cx2>=strips[s].x2&&cy2>=strips[s].y2){
									strip_covered=true;
									break;
								}
							}
							if(strip_covered)continue;
							uint32_t sx=(uint32_t)strips[s].x1;
							uint32_t sy=(uint32_t)strips[s].y1;
							uint32_t sw=(uint32_t)(strips[s].x2-strips[s].x1+1);
							uint32_t sh=(uint32_t)(strips[s].y2-strips[s].y1+1);
							struct gfx2d_cmd copy={
								.op=GFX2D_COPY,
								.src=t->dest[1U-t->back].id,
								.dst=t->dest[t->back].id,
								.from={sx,sy,sw,sh},
								.to={sx,sy,sw,sh},
							};
							(void)gui_gfx2d_record(&t->pending,&copy);
						}
					}
				}
				if (scroll_used) {
					uint32_t sx = (uint32_t)t->scroll_rect.x1;
					uint32_t sy = (uint32_t)t->scroll_rect.y1;
					uint32_t sw = (uint32_t)(t->scroll_rect.x2 -
								 t->scroll_rect.x1 + 1);
					uint32_t sh = (uint32_t)(t->scroll_rect.y2 -
								 t->scroll_rect.y1 + 1);
					uint32_t shift = (uint32_t)(t->scroll_dy > 0 ?
								    t->scroll_dy : -t->scroll_dy);

					if (shift > 0 && shift < sh) {
						struct gfx2d_cmd copy = {
							.op = GFX2D_COPY,
							.src = t->dest[1U - t->back].id,
							.dst = t->dest[t->back].id,
							.from = {
								sx,
								t->scroll_dy > 0 ? sy : sy + shift,
								sw, sh - shift,
							},
							.to = {
								sx,
								t->scroll_dy > 0 ? sy + shift : sy,
								sw, sh - shift,
							},
						};
						(void)gui_gfx2d_record(&t->pending, &copy);
					}
					t->scroll_damage = t->scroll_rect;
					t->scroll_damage_valid = true;
				}
			}
		}
	}
	if (t->scroll_pending && !scroll_used)
		scroll_fallback(t, display, rects, &rcount, last);
	t->scroll_pending = false;
	memcpy(t->cur_dirty,rects,rcount*sizeof(*rects));
	t->cur_dirty_count=rcount;
	if (scroll_used) {
		if (t->cur_dirty_count < DIRTY_RECT_MAX)
			t->cur_dirty[t->cur_dirty_count++] = t->scroll_damage;
		else
			lv_area_join(&t->cur_dirty[0], &t->cur_dirty[0],
				     &t->scroll_damage);
	}
	t->cur_dirty_valid=true;
	if(!t->generating)lv_draw_dispatch_suspend(display);
	t->generating=true;
}

static void target_release(aux_gfx_target*t){
	generation_end(t);
	(void)lv_display_remove_event_cb_with_user_data(t->display,render_begin,t);
	(void)lv_obj_remove_event_cb_with_user_data(lv_display_get_layer_sys(t->display),generation_done,t);
	if(t->display->layer_deinit==layer_deinit)t->display->layer_deinit=t->layer_deinit;
	if (t->display->scroll_blit == scroll_blit)
		t->display->scroll_blit = t->scroll_blit;
	(void)flush_target(t);
	if(t->inventory){
		for(unsigned i=0;i<ARRAY_SIZE(t->commands);i++)if(t->commands[i])
			fprintf(stderr,"gfx2d inventory: command=%u count=%llu\n",i,
				(unsigned long long)t->commands[i]);
		for(unsigned i=0;i<ARRAY_SIZE(t->tasks);i++)if(t->tasks[i]||t->fallbacks[i])
			fprintf(stderr,"gfx2d inventory: task=%u count=%llu fallback=%llu\n",i,
				(unsigned long long)t->tasks[i],(unsigned long long)t->fallbacks[i]);
	}
	gui_gfx2d_fini(&t->pending);
	dest_release(t, false);
	while(t->layers){
		aux_gfx_layer*entry=t->layers;t->layers=entry->next;
		if(entry->bo.id)(void)gui_gfx2d_bo_release(t->client,&entry->bo);
		free(entry);
	}
	if(t->atlas.id)(void)gui_gfx2d_bo_release(t->client,&t->atlas);
	if(t->solid_mask.id)(void)gui_gfx2d_bo_release(t->client,&t->solid_mask);
	if(t->snapshot.id)(void)gui_gfx2d_bo_release(t->client,&t->snapshot);
	free(t->atlas_shadow);
	for(unsigned i=0;i<CACHE_SIZE;i++){
		if(t->images[i].bo.id)(void)gui_gfx2d_bo_release(t->client,&t->images[i].bo);
		if(t->images[i].raw.id)(void)gui_gfx2d_bo_release(t->client,&t->images[i].raw);
		if(t->images[i].scaled.id)(void)gui_gfx2d_bo_release(t->client,&t->images[i].scaled);
		for(unsigned j=0;j<TINT_CACHE_SLOTS;j++)
			if(t->images[i].tints[j].bo.id)
				(void)gui_gfx2d_bo_release(t->client,&t->images[i].tints[j].bo);
		free(t->images[i].shadow);
	}
	while(t->glyphs){aux_gfx_glyph*g=t->glyphs;t->glyphs=g->next;free(g);}
	memset(t->glyph_buckets,0,sizeof(t->glyph_buckets));
}

static void cache_profile(const char*name,const aux_gfx_cache_profile*p){
	fprintf(stderr,"gfx2d %s cache: compare_us=%llu upload_us=%llu compare_bytes=%llu upload_bytes=%llu hits=%llu misses=%llu\n",
		name,(unsigned long long)p->compare_us,(unsigned long long)p->upload_us,
		(unsigned long long)p->compare_bytes,(unsigned long long)p->upload_bytes,
		(unsigned long long)p->hits,(unsigned long long)p->misses);
}

static void frame(lv_event_t*event){
	aux_gfx_target*t=lv_event_get_user_data(event);
	generation_end(t);
	uint64_t stamp=t->profile?now_us():0;
	bool sample=t->profile&&stamp-t->last_profile>=1000000U;
	if(t->profile){
		t->profile_frames++;
		t->profile_cpu+=t->stats.cpu_tasks,t->profile_software+=t->stats.software_tasks;
		t->profile_unknown+=t->stats.unknown_tasks;
	}
	if(diagnostics()||(t->automatic&&t->available))for(unsigned i=0;i<ARRAY_SIZE(t->stats.software_by_type);i++)
		if(t->stats.software_by_type[i]||t->stats.cpu_by_type[i])fprintf(stderr,
			"gfx2d fallback counts: task=%u software=%llu cpu=%llu\n",i,
			(unsigned long long)t->stats.software_by_type[i],
			(unsigned long long)t->stats.cpu_by_type[i]);
	if(diagnostics()&&(!t->profile||sample))fprintf(stderr,
		"gfx2d frame: gpu=%llu cpu=%llu software=%llu unknown=%llu gpu_ops=%llu cpu_ops=%llu submits=%llu\n",
		(unsigned long long)t->stats.gpu_tasks,(unsigned long long)t->stats.cpu_tasks,
		(unsigned long long)t->stats.software_tasks,(unsigned long long)t->stats.unknown_tasks,
		(unsigned long long)t->stats.gpu_ops,(unsigned long long)t->stats.cpu_ops,
		(unsigned long long)t->frame_submits);
	if(sample){
		fprintf(stderr,
			"gfx2d profile: stamp_us=%llu dispatch_us=%llu record_us=%llu available_us=%llu check_us=%llu submit_us=%llu wait_us=%llu scans=%llu\n",
			(unsigned long long)stamp,(unsigned long long)t->dispatch_us,(unsigned long long)t->record_us,
			(unsigned long long)t->available_us,(unsigned long long)t->check_us,
			(unsigned long long)t->submit_us,(unsigned long long)t->wait_us,
			(unsigned long long)t->scan_steps);
		fprintf(stderr,
			"gfx2d layers: alloc_us=%llu upload_us=%llu copyback_us=%llu upload_bytes=%llu copyback_bytes=%llu\n",
			(unsigned long long)t->layer_us,(unsigned long long)t->upload_us,
			(unsigned long long)t->copyback_us,(unsigned long long)t->upload_bytes,
			(unsigned long long)t->copyback_bytes);
		fprintf(stderr,"gfx2d layer pool: hits=%llu misses=%llu evictions=%llu\n",
			(unsigned long long)t->layer_hits,(unsigned long long)t->layer_misses,
			(unsigned long long)t->layer_evictions);
		fprintf(stderr,
			"gfx2d sample: id=%u sample=%llu elapsed_us=%llu frames=%llu callbacks=%llu flushes=%llu first_seq=%llu last_seq=%llu batches=%llu ops=%llu replay_us=%llu cache_wait_us=%llu cpu=%llu software=%llu unknown=%llu\n",
			t->client->id,(unsigned long long)++t->profile_id,(unsigned long long)(stamp-t->last_profile),
			(unsigned long long)t->profile_frames,(unsigned long long)t->callbacks,(unsigned long long)t->flushes,
			(unsigned long long)t->first_seq,(unsigned long long)t->last_seq,(unsigned long long)t->batches,
			(unsigned long long)t->profile_ops,(unsigned long long)t->replay_us,(unsigned long long)t->cache_wait_us,
			(unsigned long long)t->profile_cpu,(unsigned long long)t->profile_software,(unsigned long long)t->profile_unknown);
		cache_profile("image",&t->image_profile),cache_profile("glyph",&t->glyph_profile);
		if (t->scroll_hits || t->scroll_misses) {
			fprintf(stderr, "gfx2d scroll: hits=%llu misses=%llu\n",
				(unsigned long long)t->scroll_hits,
				(unsigned long long)t->scroll_misses);
			t->scroll_hits = 0;
			t->scroll_misses = 0;
		}
		t->dispatch_us=t->record_us=t->available_us=t->check_us=t->submit_us=t->wait_us=t->scan_steps=0;
		t->layer_us=t->upload_us=t->copyback_us=t->upload_bytes=t->copyback_bytes=0;
		t->layer_hits=t->layer_misses=t->layer_evictions=0;
		t->last_profile=stamp,t->profile_frames=t->callbacks=t->replay_us=t->cache_wait_us=0;
		t->first_seq=t->last_seq=t->batches=t->profile_ops=t->flushes=0;
		t->profile_cpu=t->profile_software=t->profile_unknown=0;
		t->image_profile=t->glyph_profile=(aux_gfx_cache_profile){0};
	}
	t->stats=(aux_lv_gfx2d_stats){0};
	t->frame_submits=0;
}

bool aux_lv_gfx2d_active(void*display){
	if(unit)for(aux_gfx_target*t=unit->targets;t;t=t->next)if(t->display==display)
		return t->enabled&&!t->failed&&(!t->automatic||(t->available&&!t->frame_software));
	return false;
}

int aux_lv_gfx2d_get_stats(void*display,aux_lv_gfx2d_stats*out){
	if(unit&&out)for(aux_gfx_target*t=unit->targets;t;t=t->next)if(t->display==display){
		if(flush_target(t)<0)return -1;
		*out=t->stats;return 0;
	}
	return -1;
}

int aux_lv_gfx2d_flush(void*display){
	if(unit)for(aux_gfx_target*t=unit->targets;t;t=t->next)if(t->display==display){
		if(!t->enabled){
			t->pending.count=0;
			t->pending_tasks=0;
			return 0;
		}
		if(t->profile)t->flushes++;
		int r=flush_target(t);
		aux_gfx_layer*entry=layer_find(t,t->display->layer_head);
		if(entry){layer_copyback(t,entry);entry->upload=true;}
		layer_trim(t);
		return r;
	}
	return 0;
}

uint32_t aux_lv_gfx2d_commit_bo(void*display){
	if(unit)for(aux_gfx_target*t=unit->targets;t;t=t->next)if(t->display==display)
		return t->double_buffered&&t->cur_dirty_valid&&t->dest[t->back].id?t->dest[t->back].id:0U;
	return 0U;
}

void aux_lv_gfx2d_swap_bo(void*display,bool ok){
	if(unit)for(aux_gfx_target*t=unit->targets;t;t=t->next)if(t->display==display){
		if(!t->double_buffered)return;
		if(ok){
			if(!t->swapped_once){
				t->prev_dirty[0]=(lv_area_t){0,0,
					(int32_t)t->client->mapped_info.width-1,
					(int32_t)t->client->mapped_info.height-1};
				t->prev_dirty_count=1U;
				t->swapped_once=true;
			}else{
				memcpy(t->prev_dirty,t->cur_dirty,
					t->cur_dirty_count*sizeof(*t->cur_dirty));
				t->prev_dirty_count=t->cur_dirty_count;
			}
			t->prev_dirty_valid=true;
			t->cur_dirty_valid=false;
			t->cur_dirty_count=0;
			t->back^=1U;
			void*pixels=dest_cpu(t,t->back);
			if(pixels&&t->display->buf_act){
				t->display->buf_act->data=pixels;
				t->display->buf_act->unaligned_data=pixels;
			}
		}else{
			t->double_buffered=false;
			t->swap_disabled=true;
			t->back=0U;
			t->prev_dirty_valid=false;
			t->cur_dirty_valid=false;
			t->prev_dirty_count=0;
			t->cur_dirty_count=0;
			t->scroll_pending = false;
			t->scroll_damage_valid = false;
			void*pixels=gui_window_client_pixels(t->client);
			if(pixels&&t->display->buf_act){
				t->display->buf_act->data=pixels;
				t->display->buf_act->unaligned_data=pixels;
			}
		}
		return;
	}
}

void aux_lv_gfx2d_prewarm_tint(void*display,const void*data,uint32_t recolor,uint8_t opa){
	if(!unit||!data||!opa)return;
	for(aux_gfx_target*t=unit->targets;t;t=t->next)if(t->display==display){
		if((t->automatic&&!t->available)||flush_target(t)<0)return;
		aux_gfx_image*entry=NULL;
		for(unsigned i=0;i<CACHE_SIZE;i++)
			if(t->images[i].valid&&t->images[i].bo.id&&t->images[i].key==data){
				entry=&t->images[i];
				break;
			}
		if(!entry||entry->bo.width>4096U||entry->bo.height>4096U)return;
		aux_gfx_tint*lru=&entry->tints[0];
		for(unsigned i=0;i<TINT_CACHE_SLOTS;i++){
			aux_gfx_tint*cand=&entry->tints[i];
			if(cand->valid&&cand->bo.id&&
				cand->recolor==recolor&&cand->recolor_opa==opa)return;
			if(!cand->valid||!cand->bo.id){
				if(lru->valid&&lru->bo.id)lru=cand;
			}else if(lru->valid&&lru->bo.id&&cand->used<lru->used){
				lru=cand;
			}
		}
		if(bo_get(t,&lru->bo,entry->bo.width,entry->bo.height,FORMAT_BGRA8888)<0)return;
		gui_gfx2d_list list={0};
		struct gfx2d_cmd pre={
			.op=GFX2D_AFFINE,
			.src=entry->bo.id,
			.dst=lru->bo.id,
			.from={0,0,entry->bo.width,entry->bo.height},
			.to={0,0,entry->bo.width,entry->bo.height},
			.alpha=255,
		};
		pre.paint.recolor=recolor;
		pre.paint.recolor_alpha=opa;
		pre.paint.matrix[0]=FP;
		pre.paint.matrix[4]=FP;
		uint64_t seq=0;
		if(gui_gfx2d_record(&list,&pre)==0&&
			gui_gfx2d_submit(t->client,&list,NULL,0,&seq)==0&&
			gui_gfx2d_wait(t->client,seq,5000)==0){
			lru->recolor=recolor;
			lru->recolor_opa=opa;
			lru->used=++entry->tint_clock;
			lru->valid=true;
		}
		gui_gfx2d_fini(&list);
		return;
	}
}

void aux_lv_gfx2d_release_snapshot(void*display){
	if(!unit||!display)return;
	for(aux_gfx_target*t=unit->targets;t;t=t->next)if(t->display==display){
		if(t->snapshot.id){
			(void)flush_target(t);
			(void)gui_gfx2d_bo_release(t->client,&t->snapshot);
		}
		return;
	}
}

bool aux_lv_gfx2d_display_clean(void*display){
	lv_display_t*disp=display;
	if(!disp||disp->inv_p)return false;
	if(unit)for(aux_gfx_target*t=unit->targets;t;t=t->next)
		if(t->display==display)return !t->pending.count;
	return true;
}

int aux_lv_gfx2d_capture_rect(
	void*display,uint32_t x,uint32_t y,uint32_t w,uint32_t h,lv_image_dsc_t*out
){
	if(!unit||!display||!out||!w||!h){errno=EINVAL;return -1;}
	for(aux_gfx_target*t=unit->targets;t;t=t->next)if(t->display==display){
		if((t->automatic&&!t->available)||t->failed||t->frame_software){
			errno=ENOTSUP;
			return -1;
		}
		if(t->display&&t->display->inv_p){errno=EAGAIN;return -1;}
		if(flush_target(t)<0)return -1;
		unsigned front=(t->double_buffered&&t->swapped_once)?(t->back^1U):0U;
		gui_gfx_bo*src=&t->dest[front];
		if(!src->id||x>=src->width||y>=src->height||
			w>src->width-x||h>src->height-y){
			errno=EINVAL;
			return -1;
		}
		if(bo_get(t,&t->snapshot,w,h,FORMAT_BGRA8888)<0)return -1;
		gui_gfx2d_list list={0};
		struct gfx2d_cmd copy={
			.op=GFX2D_COPY,
			.src=src->id,
			.dst=t->snapshot.id,
			.from={x,y,w,h},
			.to={0,0,w,h},
		};
		uint64_t seq=0;
		int r=gui_gfx2d_record(&list,&copy)==0&&
			gui_gfx2d_submit(t->client,&list,NULL,0,&seq)==0?0:-1;
		gui_gfx2d_fini(&list);
		if(r<0)return -1;
		*out=(lv_image_dsc_t){
			.header={
				.magic=LV_IMAGE_HEADER_MAGIC,
				.cf=LV_COLOR_FORMAT_XRGB8888,
				.flags=AUX_LV_IMAGE_FLAG_IMMUTABLE,
				.w=w,
				.h=h,
				.stride=t->snapshot.stride,
			},
			.data_size=(uint32_t)((uint64_t)t->snapshot.stride*h),
			.data=(const uint8_t*)t->snapshot.cpu,
		};
		return 0;
	}
	errno=ENOENT;
	return -1;
}

int aux_lv_gfx2d_sync_back_buffer(void*display){
	if(!unit||!display){errno=EINVAL;return -1;}
	for(aux_gfx_target*t=unit->targets;t;t=t->next)if(t->display==display){
		if(!t->double_buffered||!t->swapped_once||
			!t->prev_dirty_valid||!t->prev_dirty_count)return 0;
		if((t->automatic&&!t->available)||t->failed||t->frame_software){
			errno=ENOTSUP;
			return -1;
		}
		if(flush_target(t)<0)return -1;
		unsigned front=t->back^1U;
		gui_gfx_bo*src=&t->dest[front];
		gui_gfx_bo*dst=&t->dest[t->back];
		if(!src->id||!dst->id||src->width!=dst->width||src->height!=dst->height){
			errno=EINVAL;
			return -1;
		}
		gui_gfx2d_list list={0};
		struct gfx2d_cmd copy={
			.op=GFX2D_COPY,
			.src=src->id,
			.dst=dst->id,
			.from={0,0,src->width,src->height},
			.to={0,0,dst->width,dst->height},
		};
		uint64_t seq=0;
		int r=gui_gfx2d_record(&list,&copy)==0&&
			gui_gfx2d_submit(t->client,&list,NULL,0,&seq)==0&&
			gui_gfx2d_wait(t->client,seq,5000)==0?0:-1;
		gui_gfx2d_fini(&list);
		if(r<0)return -1;
		t->prev_dirty_valid=false;
		t->prev_dirty_count=0;
		return 0;
	}
	errno=ENOENT;
	return -1;
}

int aux_lv_gfx2d_scroll_rect(
	void *display, int32_t x, int32_t y,
	uint32_t width, uint32_t height, int32_t dy
)
{
	if (!unit || !display || !width || !height || !dy) {
		errno = EINVAL;
		return -1;
	}
	for (aux_gfx_target *t = unit->targets; t; t = t->next) {
		if (t->display != display)
			continue;
		if (!t->double_buffered || !t->swapped_once || t->failed ||
		    t->frame_software || !t->dest[0].id || !t->dest[1].id ||
		    lv_display_get_rotation(t->display) != LV_DISPLAY_ROTATION_0) {
			t->scroll_pending = false;
			errno = ENOTSUP;
			return -1;
		}
		if (t->scroll_pending) {
			t->scroll_pending = false;
			errno = EBUSY;
			return -1;
		}
		uint32_t mw = t->client->mapped_info.width;
		uint32_t mh = t->client->mapped_info.height;
		uint32_t shift = (uint32_t)(dy > 0 ? dy : -dy);
		if (x < 0 || y < 0 || shift >= height ||
		    (uint64_t)x + width > mw || (uint64_t)y + height > mh) {
			errno = EINVAL;
			return -1;
		}
		t->scroll_rect = (lv_area_t){
			x, y, x + (int32_t)width - 1, y + (int32_t)height - 1
		};
		t->scroll_dy = dy;
		t->scroll_pending = true;
		return 0;
	}
	errno = ENOENT;
	return -1;
}

void aux_lv_gfx2d_expand_damage(void *display, gui_rect *damage)
{
	if (!unit || !display || !damage)
		return;
	for (aux_gfx_target *t = unit->targets; t; t = t->next) {
		if (t->display != display)
			continue;
		if (!t->scroll_damage_valid)
			return;
		gui_rect sr = {
			.x = t->scroll_damage.x1,
			.y = t->scroll_damage.y1,
			.width = (uint32_t)(t->scroll_damage.x2 - t->scroll_damage.x1 + 1),
			.height = (uint32_t)(t->scroll_damage.y2 - t->scroll_damage.y1 + 1),
		};
		*damage = gui_rect_union(damage, &sr);
		t->scroll_damage_valid = false;
		return;
	}
}

void aux_lv_gfx2d_release_image(void*display,const void*data){
	if(!unit||!data)return;
	for(aux_gfx_target*t=unit->targets;t;t=t->next)if(t->display==display){
		if(flush_target(t)<0)return;
		for(unsigned i=0;i<CACHE_SIZE;i++)if(t->images[i].key==data){
			if(t->images[i].bo.id)(void)gui_gfx2d_bo_release(t->client,&t->images[i].bo);
			if(t->images[i].raw.id)(void)gui_gfx2d_bo_release(t->client,&t->images[i].raw);
			if(t->images[i].scaled.id)(void)gui_gfx2d_bo_release(t->client,&t->images[i].scaled);
			for(unsigned j=0;j<TINT_CACHE_SLOTS;j++)
				if(t->images[i].tints[j].bo.id)
					(void)gui_gfx2d_bo_release(t->client,&t->images[i].tints[j].bo);
			free(t->images[i].shadow);
			t->images[i]=(aux_gfx_image){0};
		}
		return;
	}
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

void aux_lv_gfx2d_display_suspend(void *display)
{
	aux_gfx_target *t;

	if (!unit || !display)
		return;
	for (t = unit->targets; t; t = t->next) {
		if (t->display != display)
			continue;
		generation_end(t);
		(void)flush_target(t);
		dest_release(t, false);
		while (t->layers) {
			aux_gfx_layer *entry = t->layers;

			t->layers = entry->next;
			if (entry->bo.id)
				(void)gui_gfx2d_bo_release(t->client, &entry->bo);
			free(entry);
		}
		memset(t->layer_buckets, 0, sizeof(t->layer_buckets));
		t->pixels = NULL;
		t->generation = 0;
		t->cursor = NULL;
		t->pending_tasks = 0;
		t->pending_checkpoint = 0;
		t->scroll_pending = false;
		t->scroll_damage_valid = false;
		t->failed = false;
		t->frame_software = false;
		break;
	}
}

void aux_lv_gfx2d_display_destroy(void*display){
	if(unit)for(aux_gfx_target**link=&unit->targets;*link;link=&(*link)->next)if((*link)->display==display){
		aux_gfx_target*t=*link;*link=t->next;
		(void)lv_display_remove_event_cb_with_user_data(t->display,frame,t);
		target_release(t);free(t);break;
	}
}

void aux_lv_gfx2d_set_opaque(void*display,bool opaque){
	if(!unit||!display)return;
	for(aux_gfx_target*t=unit->targets;t;t=t->next)
		if(t->display==display){t->opaque=opaque;return;}
}

void aux_lv_gfx2d_display_attach(void*display,void*client){
	aux_gfx_target*t;
	if(!unit||!display||!client)return;
	for(t=unit->targets;t;t=t->next)if(t->display==display)return;
	if(!(t=calloc(1,sizeof(*t))))return;
	t->display=display,t->client=client,t->next=unit->targets,unit->targets=t;
	const char*enabled=getenv("AUX_LV_GFX2D");
	t->automatic=!enabled||!*enabled||!strcmp(enabled,"auto");
	t->enabled=true;
	if(t->automatic)(void)gui_gfx2d_available(t->client,&t->available);
	const char*profile=getenv("AUX_LV_GFX2D_PROFILE");
	t->profile=profile&&strcmp(profile,"0");
	if(t->profile)t->last_profile=now_us();
	const char*inventory=getenv("AUX_LV_GFX2D_INVENTORY");
	t->inventory=inventory&&strcmp(inventory,"0");
	t->layer_deinit=t->display->layer_deinit,t->display->layer_deinit=layer_deinit;
	t->scroll_blit = t->display->scroll_blit;
	t->display->scroll_blit = scroll_blit;
	lv_display_add_event_cb(display,render_begin,LV_EVENT_RENDER_START,t);
	lv_obj_add_event_cb(lv_display_get_layer_sys(display),generation_done,LV_EVENT_DRAW_POST_END,t);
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

void aux_lv_gfx2d_set_enabled(void*display,bool enabled){
	if(unit)for(aux_gfx_target*t=unit->targets;t;t=t->next)if(t->display==display){
		t->enabled=enabled;
		if(!enabled)t->frame_software=true;
		else t->frame_software=false;
		return;
	}
}
