/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../touch-test-private.h"
#include"../../gui/tests/window-fake.h"
#include<gui/i18n.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<stdio.h>
#include<string.h>
#include<time.h>

#define SAMPLES 7U

static touch_test_ui ui;
static window_fake output;
static uint64_t damage;

static uint64_t microseconds(void){
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC,&now);
	return (uint64_t)now.tv_sec*1000000U+(uint64_t)now.tv_nsec/1000U;
}

static int record_damage(window_fake*fake,const char*method,ipcbus_view args,gui_window_answer*answer){
	int64_t width,height;
	(void)fake,(void)answer;
	if(!strcmp(method,"Damage")&&window_fake_arg_int(args,"width",&width)&&
		window_fake_arg_int(args,"height",&height)&&width>0&&height>0)damage+=(uint64_t)width*height;
	return WINDOW_FAKE_UNHANDLED;
}

static size_t objects(lv_obj_t*root){
	size_t count=1;
	for(uint32_t index=0;index<lv_obj_get_child_count(root);index++)
		count+=objects(lv_obj_get_child(root,index));
	return count;
}

static uint64_t median(uint64_t*values){
	for(unsigned i=1;i<SAMPLES;i++)for(unsigned j=i;j&&values[j]<values[j-1];j--){
		uint64_t value=values[j];values[j]=values[j-1];values[j-1]=value;
	}
	return values[SAMPLES/2];
}

static void input(unsigned point){
	unsigned phase=point%150U;
	int x,y;
	if(phase<50)x=100+(int)phase*8,y=200;
	else if(phase<75)x=500,y=200+(int)(phase-50)*8;
	else if(phase<125)x=500-(int)(phase-75)*8,y=400;
	else x=100,y=400-(int)(phase-125)*8;
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=point?WINDOW_EVENT_TOUCH_MOTION:WINDOW_EVENT_TOUCH_DOWN,
		.input={.slot=1,.local_x=x,.local_y=y},
	};
	(void)touch_test_ui_event(&event,&ui);
}

int main(void){
	static const unsigned counts[]={1,256,1024,4096,8192,16384};
	struct aux_lv_window_create options={
		.width=1080,.height=2248,.title="Touch rendering benchmark",
		.start_hidden=true,.ops=&window_fake_ops,.ops_opaque=&output,
	};
	uint64_t update[SAMPLES],render[SAMPLES],total[SAMPLES],pixels[SAMPLES];
	unsigned point=0;
	aux_lv_window*window;
	lv_obj_t*screen;
	(void)gui_i18n_set_locale("en");
	window_fake_init(&output,1080,2248);
	output.hook=record_damage;
	if(aux_lv_init()<0||touch_test_ui_init(&ui)<0)return 1;
	if(!(window=aux_lv_window_create(&options)))return 1;
	screen=aux_lv_window_screen(window);
	(void)aux_m3_theme_init(lv_obj_get_display(screen),SHELL_PREFS_THEME_DARK);
	aux_lv_fonts_apply(lv_obj_get_display(screen));
	touch_test_ui_build(screen,&ui);
	lv_obj_update_layout(screen);
	lv_refr_now(lv_obj_get_display(screen));
	if(aux_lv_window_present(window)<0)return 1;
	for(unsigned row=0;row<sizeof(counts)/sizeof(counts[0]);row++){
		while(point<counts[row])input(point++);
		lv_refr_now(lv_obj_get_display(screen));
		if(aux_lv_window_present(window)<0)return 1;
		for(unsigned sample=0;sample<SAMPLES;sample++){
			uint64_t start=microseconds(),draw;
			damage=0;
			input(point++);
			draw=microseconds();
			lv_refr_now(lv_obj_get_display(screen));
			update[sample]=draw-start;
			render[sample]=microseconds()-draw;
			total[sample]=update[sample]+render[sample];
			pixels[sample]=damage;
			if(aux_lv_window_present(window)<0)return 1;
		}
		printf("{\"points\":%zu,\"update_us\":%llu,\"render_us\":%llu,\"total_us\":%llu,\"objects\":%zu,\"damage_pixels\":%llu}\n",
			ui.count,(unsigned long long)median(update),(unsigned long long)median(render),
			(unsigned long long)median(total),objects(screen),(unsigned long long)median(pixels));
	}
	aux_lv_window_destroy(window);
	touch_test_ui_destroy(&ui);
	window_fake_fini(&output);
	puts("touch-test benchmark complete");
	return 0;
}
