/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"scenes.h"
#include<lvgl.h>
#include<errno.h>

#define BENCH_RND_NUM 64U
#define BENCH_SCENE_MS 1000U
#define BENCH_ANIM_MIN (BENCH_SCENE_MS/5U)
#define BENCH_OBJ_NUM 8U
#define BENCH_TXT "hello world\nit is a multi line text to test\nthe performance of text rendering"
#define BENCH_LINE_POINTS 16U

static lv_obj_t*scene_bg;
static lv_style_t style_common;
static bool scene_opa;
static uint32_t rnd_act;
LV_IMAGE_DECLARE(img_benchmark_cogwheel_alpha256);
LV_IMAGE_DECLARE(img_benchmark_cogwheel_argb);
LV_IMAGE_DECLARE(img_benchmark_cogwheel_indexed16);
LV_IMAGE_DECLARE(img_benchmark_cogwheel_rgb);
static const uint32_t rnd_map[BENCH_RND_NUM]={
	0xbd13204f,0x67d8167f,0x20211c99,0xb0a7cc05,0x06d5c703,0xeafb01a7,0xd0473b5c,0xc999aaa2,
	0x86f9d5d9,0x294bdb29,0x12a3c207,0x78914d14,0x10a30006,0x6134c7db,0x194443af,0x142d1099,
	0x376292d5,0x20f433c5,0x074d2a59,0x4e74c293,0x072a0810,0xdd0f136d,0x5cca6dbc,0x623bfdd8,
	0xb645eb2f,0xbe50894a,0xc9b56717,0xe0f912c8,0x4f6b5e24,0xfe44b128,0xe12d57a8,0x9b15c9cc,
	0xab2ae1d3,0xb4dc5074,0x67d457c8,0x8e46b00c,0xa29a1871,0xcee40332,0x80f93aa1,0x85286096,
	0x09bd6b49,0x95072088,0x2093924b,0x6a27228f,0xa796079b,0xc3b488bc,0xe29bcce0,0x07048a0c,
	0x7d81bd99,0x27aacb30,0x44fc7a0e,0xa2382241,0x8357a17d,0x97e9c9cc,0xad10ff52,0x9923fc5c,
	0x8f2c840a,0x20356ba2,0x7997a677,0x9a7f1800,0x35c7562b,0xd901fe51,0x8f4e053d,0xa5b94923,
};

static int32_t obj_min(void){
	return LV_MAX(lv_display_get_dpi(NULL)/20,5);
}

static int32_t obj_max(void){
	return LV_MAX(lv_display_get_horizontal_resolution(NULL)/2,obj_min());
}

static int32_t radius(void){
	return LV_MAX(lv_display_get_dpi(NULL)/15,2);
}

static int32_t border_width(void){
	return LV_MAX(lv_display_get_dpi(NULL)/40,1);
}

static int32_t shadow_width(bool large){
	return LV_MAX(lv_display_get_dpi(NULL)/(large?5:15),large?10:5);
}

static int32_t shadow_offset(bool large){
	return LV_MAX(lv_display_get_dpi(NULL)/(large?10:20),large?5:2);
}

static int32_t shadow_spread(void){
	return LV_MAX(lv_display_get_dpi(NULL)/30,2);
}

static unsigned image_count(void){
	int32_t w=lv_obj_get_width(scene_bg),h=lv_obj_get_height(scene_bg);
	int32_t count=(w*h)/5/100/100;
	return count>0?(unsigned)count:1;
}

static int32_t rnd_next(int32_t min,int32_t max){
	int32_t value;
	if(min==max)return min;
	if(min>max)min^=max,max^=min,min^=max;
	value=(int32_t)(rnd_map[rnd_act++]%(uint32_t)(max-min))+min;
	if(rnd_act>=BENCH_RND_NUM)rnd_act=0;
	return value;
}

static void rnd_reset(void){
	rnd_act=0;
}

static int anim_start(lv_anim_t*anim){
	return lv_anim_start(anim)?0:-ENOMEM;
}

static int fall_anim(lv_obj_t*obj){
	lv_anim_t anim;
	int32_t time=rnd_next(BENCH_ANIM_MIN,BENCH_SCENE_MS);
	lv_obj_update_layout(scene_bg),lv_obj_update_layout(obj);
	lv_obj_set_x(obj,rnd_next(0,lv_obj_get_width(scene_bg)-lv_obj_get_width(obj)));
	lv_anim_init(&anim);
	lv_anim_set_var(&anim,obj);
	lv_anim_set_exec_cb(&anim,(lv_anim_exec_xcb_t)lv_obj_set_y);
	lv_anim_set_values(&anim,0,lv_obj_get_height(scene_bg)-lv_obj_get_height(obj));
	lv_anim_set_duration(&anim,time);
	lv_anim_set_playback_duration(&anim,time);
	lv_anim_set_repeat_count(&anim,LV_ANIM_REPEAT_INFINITE);
	return anim_start(&anim);
}

static int rect_create(void){
	for(unsigned i=0;i<BENCH_OBJ_NUM;i++){
		lv_obj_t*obj=lv_obj_create(scene_bg);
		if(!obj)return -ENOMEM;
		lv_obj_remove_style_all(obj);
		lv_obj_add_style(obj,&style_common,0);
		lv_obj_set_style_bg_color(obj,lv_color_hex(rnd_next(0,0xfffff0)),0);
		lv_obj_set_style_border_color(obj,lv_color_hex(rnd_next(0,0xfffff0)),0);
		lv_obj_set_style_shadow_color(obj,lv_color_hex(rnd_next(0,0xfffff0)),0);
		lv_obj_set_size(obj,rnd_next(obj_min(),obj_max()),rnd_next(obj_min(),obj_max()));
		if(fall_anim(obj)<0)return -ENOMEM;
	}
	return 0;
}

static int image_create(const void*source,bool rotate,bool zoom,bool aa){
	for(unsigned i=0;i<image_count();i++){
		lv_obj_t*obj=lv_image_create(scene_bg);
		if(!obj)return -ENOMEM;
		lv_obj_remove_style_all(obj);
		lv_obj_add_style(obj,&style_common,0);
		lv_image_set_src(obj,source);
		lv_obj_set_style_image_recolor(obj,lv_color_hex(rnd_next(0,0xfffff0)),0);
		if(rotate)lv_image_set_rotation(obj,rnd_next(0,3599));
		if(zoom)lv_image_set_scale(obj,rnd_next(128,320));
		lv_image_set_antialias(obj,aa);
		if(fall_anim(obj)<0)return -ENOMEM;
	}
	return 0;
}

static int text_create(void){
	for(unsigned i=0;i<BENCH_OBJ_NUM;i++){
		lv_obj_t*obj=lv_label_create(scene_bg);
		if(!obj)return -ENOMEM;
		lv_obj_remove_style_all(obj);
		lv_obj_add_style(obj,&style_common,0);
		lv_obj_set_style_text_color(obj,lv_color_hex(rnd_next(0,0xfffff0)),0);
		lv_label_set_text(obj,BENCH_TXT);
		if(fall_anim(obj)<0)return -ENOMEM;
	}
	return 0;
}

static int line_create(void){
	static lv_point_precise_t points[BENCH_OBJ_NUM][BENCH_LINE_POINTS];
	int32_t diff_min=LV_MAX(lv_display_get_dpi(NULL)/10,1);
	int32_t diff_max=LV_MAX(lv_obj_get_width(scene_bg)/(int32_t)(BENCH_LINE_POINTS+2),diff_min*2);
	for(unsigned i=0;i<BENCH_OBJ_NUM;i++){
		points[i][0].x=0,points[i][0].y=0;
		for(unsigned j=1;j<BENCH_LINE_POINTS;j++){
			points[i][j].x=points[i][j-1].x+rnd_next(diff_min,diff_max);
			points[i][j].y=rnd_next(diff_min,diff_max);
		}
		lv_obj_t*obj=lv_line_create(scene_bg);
		if(!obj)return -ENOMEM;
		lv_obj_remove_style_all(obj);
		lv_obj_add_style(obj,&style_common,0);
		lv_obj_set_style_line_color(obj,lv_color_hex(rnd_next(0,0xfffff0)),0);
		lv_line_set_points(obj,points[i],BENCH_LINE_POINTS);
		if(fall_anim(obj)<0)return -ENOMEM;
	}
	return 0;
}

static void arc_end_anim(void*obj,int32_t value){
	lv_arc_set_end_angle(obj,value);
}

static int arc_create(void){
	for(unsigned i=0;i<BENCH_OBJ_NUM;i++){
		lv_obj_t*obj=lv_arc_create(scene_bg);
		if(!obj)return -ENOMEM;
		lv_anim_t anim;
		int32_t time=rnd_next(BENCH_ANIM_MIN/4,BENCH_SCENE_MS/4);
		lv_obj_remove_style_all(obj);
		lv_obj_set_size(obj,rnd_next(obj_min(),obj_max()),rnd_next(obj_min(),obj_max()));
		lv_obj_add_style(obj,&style_common,LV_PART_INDICATOR);
		lv_obj_set_style_arc_color(obj,lv_color_hex(rnd_next(0,0xfffff0)),LV_PART_INDICATOR);
		lv_arc_set_start_angle(obj,0);
		lv_anim_init(&anim);
		lv_anim_set_var(&anim,obj);
		lv_anim_set_exec_cb(&anim,arc_end_anim);
		lv_anim_set_values(&anim,0,359);
		lv_anim_set_duration(&anim,time);
		lv_anim_set_playback_duration(&anim,time);
		lv_anim_set_repeat_count(&anim,LV_ANIM_REPEAT_INFINITE);
		if(anim_start(&anim)<0)return -ENOMEM;
		if(fall_anim(obj)<0)return -ENOMEM;
	}
	return 0;
}

static lv_opa_t opa(bool high){
	return scene_opa?(high?LV_OPA_80:LV_OPA_50):LV_OPA_COVER;
}

static void style_reset(void){
	lv_style_reset(&style_common);
}

static int rectangle(void){
	style_reset();
	lv_style_set_bg_opa(&style_common,opa(false));
	return rect_create();
}

static int rectangle_rounded(void){
	style_reset();
	lv_style_set_radius(&style_common,radius());
	lv_style_set_bg_opa(&style_common,opa(false));
	return rect_create();
}

static int circle(void){
	style_reset();
	lv_style_set_radius(&style_common,LV_RADIUS_CIRCLE);
	lv_style_set_bg_opa(&style_common,opa(false));
	return rect_create();
}

static int border(void){
	style_reset();
	lv_style_set_border_width(&style_common,border_width());
	lv_style_set_border_opa(&style_common,opa(false));
	return rect_create();
}

static int border_rounded(void){
	style_reset();
	lv_style_set_radius(&style_common,radius());
	lv_style_set_border_width(&style_common,border_width());
	lv_style_set_border_opa(&style_common,opa(false));
	return rect_create();
}

static int circle_border(void){
	style_reset();
	lv_style_set_radius(&style_common,LV_RADIUS_CIRCLE);
	lv_style_set_border_width(&style_common,border_width());
	lv_style_set_border_opa(&style_common,opa(false));
	return rect_create();
}

static int border_side(lv_border_side_t side){
	style_reset();
	lv_style_set_radius(&style_common,radius());
	lv_style_set_border_width(&style_common,border_width());
	lv_style_set_border_opa(&style_common,opa(false));
	lv_style_set_border_side(&style_common,side);
	return rect_create();
}

static int border_top(void){return border_side(LV_BORDER_SIDE_TOP);}
static int border_left(void){return border_side(LV_BORDER_SIDE_LEFT);}
static int border_top_left(void){return border_side(LV_BORDER_SIDE_LEFT|LV_BORDER_SIDE_TOP);}
static int border_left_right(void){return border_side(LV_BORDER_SIDE_LEFT|LV_BORDER_SIDE_RIGHT);}
static int border_top_bottom(void){return border_side(LV_BORDER_SIDE_TOP|LV_BORDER_SIDE_BOTTOM);}

static int shadow(bool offset,bool large){
	style_reset();
	lv_style_set_radius(&style_common,radius());
	lv_style_set_bg_opa(&style_common,LV_OPA_COVER);
	lv_style_set_shadow_opa(&style_common,opa(true));
	lv_style_set_shadow_width(&style_common,shadow_width(large));
	lv_style_set_shadow_spread(&style_common,shadow_spread());
	if(offset){
		lv_style_set_shadow_offset_x(&style_common,shadow_offset(large));
		lv_style_set_shadow_offset_y(&style_common,shadow_offset(large));
	}
	return rect_create();
}

static int shadow_small(void){return shadow(false,false);}
static int shadow_small_offset(void){return shadow(true,false);}
static int shadow_large(void){return shadow(false,true);}
static int shadow_large_offset(void){return shadow(true,true);}

static int image(const void*source,bool rotate,bool zoom,bool aa){
	style_reset();
	lv_style_set_image_opa(&style_common,opa(false));
	return image_create(source,rotate,zoom,aa);
}

static int image_recolor(const void*source){
	style_reset();
	lv_style_set_image_opa(&style_common,opa(false));
	lv_style_set_image_recolor_opa(&style_common,LV_OPA_50);
	return image_create(source,false,false,false);
}

static int image_rgb(void){return image(&img_benchmark_cogwheel_rgb,false,false,false);}
static int image_argb(void){return image(&img_benchmark_cogwheel_argb,false,false,false);}
static int image_chroma(void){return image(&img_benchmark_cogwheel_alpha256,false,false,false);}
static int image_indexed(void){return image(&img_benchmark_cogwheel_indexed16,false,false,false);}
static int image_rgb_recolor(void){return image_recolor(&img_benchmark_cogwheel_rgb);}
static int image_argb_recolor(void){return image_recolor(&img_benchmark_cogwheel_argb);}
static int image_chroma_recolor(void){return image_recolor(&img_benchmark_cogwheel_alpha256);}
static int image_indexed_recolor(void){return image_recolor(&img_benchmark_cogwheel_indexed16);}
static int image_rgb_rotate(void){return image(&img_benchmark_cogwheel_rgb,true,false,false);}
static int image_rgb_rotate_aa(void){return image(&img_benchmark_cogwheel_rgb,true,false,true);}
static int image_argb_rotate(void){return image(&img_benchmark_cogwheel_argb,true,false,false);}
static int image_argb_rotate_aa(void){return image(&img_benchmark_cogwheel_argb,true,false,true);}
static int image_rgb_zoom(void){return image(&img_benchmark_cogwheel_rgb,false,true,false);}
static int image_rgb_zoom_aa(void){return image(&img_benchmark_cogwheel_rgb,false,true,true);}
static int image_argb_zoom(void){return image(&img_benchmark_cogwheel_argb,false,true,false);}
static int image_argb_zoom_aa(void){return image(&img_benchmark_cogwheel_argb,false,true,true);}

static int text(void){
	style_reset();
	lv_style_set_text_opa(&style_common,opa(false));
	return text_create();
}

static int line(void){
	style_reset();
	lv_style_set_line_width(&style_common,LV_MAX(lv_display_get_dpi(NULL)/50,2));
	lv_style_set_line_opa(&style_common,opa(false));
	return line_create();
}

static int arc(int32_t width){
	style_reset();
	lv_style_set_arc_width(&style_common,width);
	lv_style_set_arc_opa(&style_common,opa(false));
	return arc_create();
}

static int arc_thin(void){return arc(LV_MAX(lv_display_get_dpi(NULL)/50,2));}
static int arc_thick(void){return arc(LV_MAX(lv_display_get_dpi(NULL)/10,5));}

static void subtract(void){
	lv_style_set_blend_mode(&style_common,LV_BLEND_MODE_SUBTRACTIVE);
}

static int sub_rectangle(void){
	style_reset();
	lv_style_set_radius(&style_common,radius());
	lv_style_set_bg_opa(&style_common,opa(false));
	subtract();
	return rect_create();
}

static int sub_border(void){
	style_reset();
	lv_style_set_radius(&style_common,radius());
	lv_style_set_border_width(&style_common,border_width());
	lv_style_set_border_opa(&style_common,opa(false));
	subtract();
	return rect_create();
}

static int sub_shadow(void){
	style_reset();
	lv_style_set_radius(&style_common,radius());
	lv_style_set_bg_opa(&style_common,LV_OPA_COVER);
	lv_style_set_shadow_opa(&style_common,opa(true));
	lv_style_set_shadow_width(&style_common,shadow_width(false));
	lv_style_set_shadow_spread(&style_common,shadow_width(false));
	subtract();
	return rect_create();
}

static int sub_image(void){
	style_reset();
	lv_style_set_image_opa(&style_common,opa(false));
	subtract();
	return image_create(&img_benchmark_cogwheel_argb,false,false,false);
}

static int sub_line(void){
	style_reset();
	lv_style_set_line_width(&style_common,LV_MAX(lv_display_get_dpi(NULL)/50,2));
	lv_style_set_line_opa(&style_common,opa(false));
	subtract();
	return line_create();
}

static int sub_arc(void){
	style_reset();
	lv_style_set_arc_width(&style_common,LV_MAX(lv_display_get_dpi(NULL)/10,5));
	lv_style_set_arc_opa(&style_common,opa(false));
	subtract();
	return arc_create();
}

static int sub_text(void){
	style_reset();
	lv_style_set_text_font(&style_common,lv_theme_get_font_normal(NULL));
	lv_style_set_text_opa(&style_common,opa(false));
	subtract();
	return text_create();
}

const lvgl_bench_case lvgl_bench_cases[]={
	{.name="Rectangle",.time_ms=BENCH_SCENE_MS,.weight=30,.create=rectangle},
	{.name="Rectangle rounded",.time_ms=BENCH_SCENE_MS,.weight=20,.create=rectangle_rounded},
	{.name="Circle",.time_ms=BENCH_SCENE_MS,.weight=10,.create=circle},
	{.name="Border",.time_ms=BENCH_SCENE_MS,.weight=20,.create=border},
	{.name="Border rounded",.time_ms=BENCH_SCENE_MS,.weight=30,.create=border_rounded},
	{.name="Circle border",.time_ms=BENCH_SCENE_MS,.weight=10,.create=circle_border},
	{.name="Border top",.time_ms=BENCH_SCENE_MS,.weight=3,.create=border_top},
	{.name="Border left",.time_ms=BENCH_SCENE_MS,.weight=3,.create=border_left},
	{.name="Border top + left",.time_ms=BENCH_SCENE_MS,.weight=3,.create=border_top_left},
	{.name="Border left + right",.time_ms=BENCH_SCENE_MS,.weight=3,.create=border_left_right},
	{.name="Border top + bottom",.time_ms=BENCH_SCENE_MS,.weight=3,.create=border_top_bottom},
	{.name="Shadow small",.time_ms=BENCH_SCENE_MS,.weight=3,.create=shadow_small},
	{.name="Shadow small offset",.time_ms=BENCH_SCENE_MS,.weight=5,.create=shadow_small_offset},
	{.name="Shadow large",.time_ms=BENCH_SCENE_MS,.weight=5,.create=shadow_large},
	{.name="Shadow large offset",.time_ms=BENCH_SCENE_MS,.weight=3,.create=shadow_large_offset},
	{.name="Image RGB",.time_ms=BENCH_SCENE_MS,.weight=20,.create=image_rgb},
	{.name="Image ARGB",.time_ms=BENCH_SCENE_MS,.weight=20,.create=image_argb},
	{.name="Image chroma keyed",.time_ms=BENCH_SCENE_MS,.weight=5,.create=image_chroma},
	{.name="Image indexed",.time_ms=BENCH_SCENE_MS,.weight=5,.create=image_indexed},
	{.name="Image RGB recolor",.time_ms=BENCH_SCENE_MS,.weight=5,.create=image_rgb_recolor},
	{.name="Image ARGB recolor",.time_ms=BENCH_SCENE_MS,.weight=20,.create=image_argb_recolor},
	{.name="Image chroma keyed recolor",.time_ms=BENCH_SCENE_MS,
		.weight=3,.create=image_chroma_recolor},
	{.name="Image indexed recolor",.time_ms=BENCH_SCENE_MS,.weight=3,.create=image_indexed_recolor},
	{.name="Image RGB rotate",.time_ms=BENCH_SCENE_MS,.weight=3,.create=image_rgb_rotate},
	{.name="Image RGB rotate anti aliased",.time_ms=BENCH_SCENE_MS,
		.weight=3,.create=image_rgb_rotate_aa},
	{.name="Image ARGB rotate",.time_ms=BENCH_SCENE_MS,.weight=5,.create=image_argb_rotate},
	{.name="Image ARGB rotate anti aliased",.time_ms=BENCH_SCENE_MS,
		.weight=5,.create=image_argb_rotate_aa},
	{.name="Image RGB zoom",.time_ms=BENCH_SCENE_MS,.weight=3,.create=image_rgb_zoom},
	{.name="Image RGB zoom anti aliased",.time_ms=BENCH_SCENE_MS,.weight=3,.create=image_rgb_zoom_aa},
	{.name="Image ARGB zoom",.time_ms=BENCH_SCENE_MS,.weight=5,.create=image_argb_zoom},
	{.name="Image ARGB zoom anti aliased",.time_ms=BENCH_SCENE_MS,
		.weight=5,.create=image_argb_zoom_aa},
	{.name="Text",.time_ms=BENCH_SCENE_MS,.weight=20,.create=text},
	{.name="Line",.time_ms=BENCH_SCENE_MS,.weight=10,.create=line},
	{.name="Arc thin",.time_ms=BENCH_SCENE_MS,.weight=10,.create=arc_thin},
	{.name="Arc thick",.time_ms=BENCH_SCENE_MS,.weight=10,.create=arc_thick},
	{.name="Substr. rectangle",.time_ms=BENCH_SCENE_MS,.weight=10,.create=sub_rectangle},
	{.name="Substr. border",.time_ms=BENCH_SCENE_MS,.weight=10,.create=sub_border},
	{.name="Substr. shadow",.time_ms=BENCH_SCENE_MS,.weight=10,.create=sub_shadow},
	{.name="Substr. image",.time_ms=BENCH_SCENE_MS,.weight=10,.create=sub_image},
	{.name="Substr. line",.time_ms=BENCH_SCENE_MS,.weight=10,.create=sub_line},
	{.name="Substr. arc",.time_ms=BENCH_SCENE_MS,.weight=10,.create=sub_arc},
	{.name="Substr. text",.time_ms=BENCH_SCENE_MS,.weight=10,.create=sub_text},
	{.name="",.create=NULL}
};

unsigned lvgl_bench_case_count(void){
	unsigned count=0;
	while(lvgl_bench_cases[count].create)count++;
	return count;
}

int lvgl_bench_case_load(unsigned index,bool opa){
	lv_obj_t*screen=lv_screen_active();
	static bool style_ready;
	int result;
	if(index>=lvgl_bench_case_count())return -EINVAL;
	if(!style_ready)lv_style_init(&style_common),style_ready=true;
	lv_anim_delete_all();
	lv_obj_clean(screen);
	lv_obj_remove_style_all(screen);
	lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
	lv_obj_set_style_bg_color(screen,lv_palette_lighten(LV_PALETTE_GREY,4),0);
	scene_bg=lv_obj_create(screen);
	if(!scene_bg)return -ENOMEM;
	lv_obj_remove_style_all(scene_bg);
	lv_obj_set_size(scene_bg,lv_pct(100),lv_pct(100));
	lv_obj_update_layout(screen);
	scene_opa=opa;
	rnd_reset();
	result=lvgl_bench_cases[index].create();
	if(result<0){
		lv_obj_clean(screen);
		scene_bg=NULL;
		return result;
	}
	return 0;
}
