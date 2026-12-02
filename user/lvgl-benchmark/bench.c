/* SPDX-License-Identifier: LGPL-3.0-or-later */

/*
 * The upstream 9.2.2 demo only exposes a run-all entry point.  Include its
 * implementation here so the app can select a scene and stop after a known
 * number of passes without changing the imported LVGL sources.
 */
#include"bench.h"
#include"../gui/lvgl-gfx2d.h"
#include<gui/lvgl-material.h>
#include<errno.h>
#include<lvgl.h>
#include<stdlib.h>
#include<string.h>
#include<sys/resource.h>
#include<time.h>

/*
 * The imported demo resets its scene padding to fixed lengths whenever it
 * loads a scene.  Route the screen's lengths through the Material density
 * helper so the benchmark follows the display it runs on.
 */
static void bench_pad_all(lv_obj_t*obj,int32_t value,lv_style_selector_t selector){
	if(obj==lv_screen_active()&&value>0)value=aux_m3_dp(value);
	lv_obj_set_style_pad_all(obj,value,selector);
}

static void bench_pad_top(lv_obj_t*obj,int32_t value,lv_style_selector_t selector){
	if(obj==lv_screen_active()&&value>0)value=aux_m3_dp(value);
	lv_obj_set_style_pad_top(obj,value,selector);
}

static void bench_pad_gap(lv_obj_t*obj,int32_t value,lv_style_selector_t selector){
	if(obj==lv_screen_active()&&value>0)value=aux_m3_dp(value);
	lv_obj_set_style_pad_gap(obj,value,selector);
}

#define lv_obj_set_style_pad_all bench_pad_all
#define lv_obj_set_style_pad_top bench_pad_top
#define lv_obj_set_style_pad_gap bench_pad_gap
#include"../../libs/lvgl/demos/benchmark/lv_demo_benchmark.c"
#undef lv_obj_set_style_pad_all
#undef lv_obj_set_style_pad_top
#undef lv_obj_set_style_pad_gap

#define BENCH_SCENE_MAX 32U
#define BENCH_SAMPLE_MS 300U

typedef struct bench_accum{
	uint64_t cpu,fps,render_us,flush_us;
	uint64_t runtime_us,frames;
	uint32_t samples;
}bench_accum;

typedef struct bench_timing{
	uint64_t render_us,flush_us,flush_in_render_us;
	uint64_t cpu_start_us,wall_start_us;
	uint32_t renders;
}bench_timing;

static bench_accum accum[BENCH_SCENE_MAX];
static bench_timing timing;
static lvgl_bench_scene_result results[BENCH_SCENE_MAX];
static lvgl_bench_report result;
static lv_timer_t*scene_timer,*sample_timer;
static lv_display_t*display_ref;
static lv_obj_t*stats_label;
static lvgl_bench_done_fn done_cb;
static void*done_opaque;
static uint64_t started_ms;
static uint64_t render_start,flush_start;
static unsigned first_scene,scene_count,cursor,repeats,round;
static bool active,skip_sample,render_active,flush_active,flush_in_render;

static bool backend_off(const char*value){
	return !value||!*value||!strcmp(value,"0")||!strcmp(value,"off");
}

unsigned lvgl_bench_scene_count(void){
	unsigned count=0;
	while(count<BENCH_SCENE_MAX&&scenes[count].create_cb)count++;
	return count;
}

const char*lvgl_bench_scene_name(unsigned index){
	return index<lvgl_bench_scene_count()?scenes[index].name:NULL;
}

int lvgl_bench_scene_find(const char*name){
	char*end;
	unsigned long index;
	if(!name||!name[0])return -1;
	errno=0;
	index=strtoul(name,&end,10);
	if(!errno&&end!=name&&!*end)
		return index<lvgl_bench_scene_count()?(int)index:-1;
	for(unsigned i=0;i<lvgl_bench_scene_count();i++)
		if(!strcasecmp(name,scenes[i].name))return (int)i;
	return -1;
}

const char*lvgl_bench_requested_backend(void){
	const char*value=getenv("AUX_LV_GFX2D");
	if(!value||!*value||!strcmp(value,"auto"))return "auto";
	return backend_off(value)?"software":"gfx2d";
}

unsigned lvgl_bench_draw_units(void){
	return lv_draw_get_unit_count();
}

const char*lvgl_bench_backend(void){
	return aux_lv_gfx2d_active(lv_display_get_default())?"gfx2d":"software";
}

static uint64_t now_ms(void){
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return 0;
	return (uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
}

static uint64_t now_us(void){
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return 0;
	return (uint64_t)now.tv_sec*1000000U+(uint64_t)now.tv_nsec/1000U;
}

static uint64_t cpu_us(void){
	struct rusage usage;
	if(getrusage(RUSAGE_SELF,&usage)<0)return 0;
	return (uint64_t)usage.ru_utime.tv_sec*1000000U+(uint64_t)usage.ru_utime.tv_usec+
		(uint64_t)usage.ru_stime.tv_sec*1000000U+(uint64_t)usage.ru_stime.tv_usec;
}

static void timing_reset(void){
	memset(&timing,0,sizeof(timing));
	timing.cpu_start_us=cpu_us(),timing.wall_start_us=now_us();
	render_active=flush_active=false;
}

static void display_event(lv_event_t*event){
	lv_event_code_t code=lv_event_get_code(event);
	uint64_t now,elapsed;
	switch(code){
	case LV_EVENT_RENDER_START:
		render_start=now_us(),render_active=true;
		break;
	case LV_EVENT_RENDER_READY:
		if(render_active)timing.render_us+=now_us()-render_start;
		render_active=false,timing.renders++;
		break;
	case LV_EVENT_FLUSH_START:
	case LV_EVENT_FLUSH_WAIT_START:
		flush_start=now_us(),flush_active=true,flush_in_render=render_active;
		break;
	case LV_EVENT_FLUSH_FINISH:
	case LV_EVENT_FLUSH_WAIT_FINISH:
		if(!flush_active)break;
		now=now_us(),elapsed=now-flush_start,timing.flush_us+=elapsed;
		if(flush_in_render)timing.flush_in_render_us+=elapsed;
		flush_active=false;
		break;
	default:
		break;
	}
}

static void sample(lv_timer_t*t){
	(void)t;
	const char*name=scenes[scene_act].name;
	uint64_t wall=now_us(),cpu=cpu_us();
	uint64_t wall_delta=wall-timing.wall_start_us;
	uint64_t cpu_delta=cpu>=timing.cpu_start_us?cpu-timing.cpu_start_us:0;
	uint32_t fps=0,cpu_percent=0,renders=timing.renders;
	uint64_t render_us=0,flush_us=0;
	char scene_name[96];
	if(!active)return;
	if(wall_delta){
		fps=(uint32_t)(((uint64_t)renders*1000000U+wall_delta/2)/wall_delta);
		cpu_percent=(uint32_t)((cpu_delta*100U+wall_delta/2)/wall_delta);
		if(cpu_percent>100)cpu_percent=100;
	}
	if(renders){
		render_us=(timing.render_us>timing.flush_in_render_us?
			timing.render_us-timing.flush_in_render_us:0)/renders;
		flush_us=timing.flush_us/renders;
	}
	lv_snprintf(scene_name,sizeof(scene_name),"%s [%s]: ",name,lvgl_bench_backend());
	lv_label_set_text_fmt(stats_label,
		"%s%u FPS, %u%% CPU\n%llu us = %llu us render + %llu us flush",
		scene_name,fps,cpu_percent,(unsigned long long)(render_us+flush_us),
		(unsigned long long)render_us,(unsigned long long)flush_us);
	timing_reset();
	if(skip_sample){skip_sample=false;return;}
	if(renders){
		accum[scene_act].cpu+=cpu_percent;
		accum[scene_act].runtime_us+=cpu_delta,accum[scene_act].frames+=renders;
		accum[scene_act].fps+=fps;
		accum[scene_act].render_us+=render_us;
		accum[scene_act].flush_us+=flush_us;
		accum[scene_act].samples++;
	}
}

static void finish(void){
	unsigned valid=0;
	uint64_t cpu=0,fps=0,render_us=0,flush_us=0;
	uint64_t runtime_us=0,frames=0;
	memset(results,0,sizeof(results));
	for(unsigned n=0;n<scene_count;n++){
		unsigned index=first_scene+n;
		lvgl_bench_scene_result*r=&results[n];
		bench_accum*a=&accum[index];
		r->index=index,r->name=scenes[index].name,r->samples=a->samples;
		if(!a->samples)continue;
		r->valid=true;
		r->cpu_percent=a->cpu/a->samples;
		r->fps=a->fps/a->samples;
		r->render_us=a->render_us/a->samples;
		r->flush_us=a->flush_us/a->samples;
		r->total_us=r->render_us+r->flush_us;
		r->cpu_us_per_frame=a->frames?a->runtime_us/a->frames:0;
		runtime_us+=a->runtime_us,frames+=a->frames;
		cpu+=r->cpu_percent,fps+=r->fps;
		render_us+=r->render_us,flush_us+=r->flush_us;
		valid++;
	}
	result=(lvgl_bench_report){
		.backend=lvgl_bench_backend(),
		.requested_backend=lvgl_bench_requested_backend(),
		.draw_units=lvgl_bench_draw_units(),
		.width=lv_display_get_horizontal_resolution(NULL),
		.height=lv_display_get_vertical_resolution(NULL),
		.repeats=repeats,
		.scenes=results,
		.count=scene_count,
		.valid=valid!=0,
		.elapsed_ms=now_ms()-started_ms,
		.cpu_us_per_frame=frames?runtime_us/frames:0,
	};
	if(valid){
		result.cpu_percent=cpu/valid;
		result.fps=fps/valid;
		result.render_us=render_us/valid;
		result.flush_us=flush_us/valid;
		result.total_us=result.render_us+result.flush_us;
	}
	if(display_ref)lv_display_remove_event_cb_with_user_data(display_ref,display_event,NULL);
	display_ref=NULL;
	if(sample_timer)lv_timer_delete(sample_timer),sample_timer=NULL;
	stats_label=NULL;
	active=false;
	if(done_cb)done_cb(&result,done_opaque);
}

static void next_scene(lv_timer_t*t){
	if(++cursor==first_scene+scene_count){
		if(++round==repeats){
			lv_timer_delete(t),scene_timer=NULL;
			finish();
			return;
		}
		cursor=first_scene;
	}
	scene_act=cursor;
	timing_reset();
	load_scene(scene_act);
	skip_sample=true;
	lv_timer_set_period(t,scenes[scene_act].scene_time);
}

void lvgl_bench_freeze(void){
	lv_anim_delete_all();
	lv_timer_enable(false);
}

int lvgl_bench_start(unsigned first,unsigned count,unsigned passes,
	lvgl_bench_done_fn done,void*opaque
){
	lv_display_t*display=lv_display_get_default();
	lv_obj_t*screen;
	unsigned total=lvgl_bench_scene_count();
	if(active)return -EBUSY;
	if(!display||!count||first>=total||count>total-first||!passes)return -EINVAL;
	memset(accum,0,sizeof(accum));
	first_scene=first,scene_count=count,cursor=first,repeats=passes,round=0;
	done_cb=done,done_opaque=opaque;
	started_ms=now_ms();
	scene_act=first;
	skip_sample=true;
	timing_reset();
	screen=lv_screen_active();
	lv_obj_remove_style_all(screen);
	lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
	lv_obj_set_style_text_color(screen,lv_color_black(),0);
	lv_obj_set_style_bg_color(screen,lv_palette_lighten(LV_PALETTE_GREY,4),0);
	lv_obj_set_style_pad_all(screen,aux_m3_dp(8),0);
	lv_obj_set_style_pad_top(screen,aux_m3_dp(48),0);
	lv_obj_set_style_pad_gap(screen,aux_m3_dp(8),0);
	stats_label=lv_label_create(lv_layer_top());
	lv_obj_set_style_bg_opa(stats_label,LV_OPA_COVER,0);
	lv_obj_set_style_bg_color(stats_label,lv_color_white(),0);
	lv_obj_set_style_text_color(stats_label,lv_color_black(),0);
	lv_obj_set_width(stats_label,lv_pct(100));
	lv_label_set_text(stats_label,"LVGL Benchmark");
	load_scene(scene_act);
	timing_reset();
	display_ref=display;
	lv_display_add_event_cb(display,display_event,LV_EVENT_ALL,NULL);
	scene_timer=lv_timer_create(next_scene,scenes[scene_act].scene_time,NULL);
	sample_timer=lv_timer_create(sample,BENCH_SAMPLE_MS,NULL);
	active=true;
	if(!scene_timer||!sample_timer){
		if(scene_timer)lv_timer_delete(scene_timer),scene_timer=NULL;
		if(sample_timer)lv_timer_delete(sample_timer),sample_timer=NULL;
		lv_display_remove_event_cb_with_user_data(display,display_event,NULL);
		display_ref=NULL;
		stats_label=NULL;
		active=false;
		return -ENOMEM;
	}
	return 0;
}
