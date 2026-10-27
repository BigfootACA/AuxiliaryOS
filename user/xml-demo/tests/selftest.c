/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../demo.h"
#include<gui/lvgl-xml.h>
#include<errno.h>
#include<lvgl.h>
#include<stdio.h>
#include<string.h>

#define TEST_WIDTH 360
#define TEST_HEIGHT 280

static uint32_t pixels[TEST_WIDTH*TEST_HEIGHT];
static unsigned failures,checks;

static void check(bool condition,const char*message){
	checks++;
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void flush_display(lv_display_t*display,const lv_area_t*area,uint8_t*map){
	(void)area;(void)map;
	lv_display_flush_ready(display);
}

static uint32_t pixel(int32_t x,int32_t y){
	return pixels[y*TEST_WIDTH+x]&0xffffffU;
}

int main(void){
	lv_display_t*display;
	lv_obj_t*screen,*root,*card,*value,*slider,*button;
	xml_demo demo;
	lv_area_t area;
	aux_lv_script_ui*ui;
	lv_init();
	display=lv_display_create(TEST_WIDTH,TEST_HEIGHT);
	check(display!=NULL,"a software display is created");
	if(!display)return 1;
	lv_display_set_color_format(display,LV_COLOR_FORMAT_ARGB8888);
	lv_display_set_buffers(display,pixels,NULL,sizeof(pixels),
		LV_DISPLAY_RENDER_MODE_DIRECT);
	lv_display_set_flush_cb(display,flush_display);
	screen=lv_display_get_screen_active(display);
	xml_demo_init(&demo);
	xml_demo_build(screen,&demo);
	ui=xml_demo_ui(&demo);
	check(ui!=NULL&&!demo.failed,"the embedded XML and script load");
	root=ui?aux_lv_script_ui_root(ui):NULL;
	check(root!=NULL&&lv_obj_get_child_count(root)==3,
		"the demo builds its XML view");
	if(!root){
		xml_demo_cleanup(&demo);
		lv_display_delete(display);
		lv_deinit();
		printf("xml-demo-selftest: %u passed, %u failed\n",checks-failures,failures);
		return 1;
	}
	card=lv_obj_get_child(root,1);
	value=card?lv_obj_get_child(card,0):NULL;
	slider=card?lv_obj_get_child(card,1):NULL;
	button=lv_obj_get_child(root,2);
	check(value&&!strcmp(lv_label_get_text(value),"25"),
		"the subject binds its initial value");
	check(xml_demo_tick(&demo)==0,"the demo tick dispatches and steps");
	lv_obj_update_layout(screen);
	lv_refr_now(display);
	lv_obj_get_coords(root,&area);
	check(pixel(area.x1+1,area.y1+1)==0x0f172a,
		"the XML view paints its CSS background");
	if(slider){
		lv_slider_set_value(slider,80,LV_ANIM_OFF);
		(void)lv_obj_send_event(slider,LV_EVENT_VALUE_CHANGED,NULL);
	}
	check(xml_demo_tick(&demo)==0,"the slider event runs through the demo tick");
	check(value&&!strcmp(lv_label_get_text(value),"80"),
		"the script callback updates the bound text");
	check(button&&aux_css_get_class(button)&&
		strstr(aux_css_get_class(button),"hot"),
		"the script callback changes a CSS class");
	lv_obj_update_layout(screen);
	lv_refr_now(display);
	if(button){
		lv_obj_get_coords(button,&area);
		check(pixel((area.x1+area.x2)/2,area.y1+4)==0xea580c,
			"the scripted class changes rendered pixels");
		(void)lv_obj_send_event(button,LV_EVENT_CLICKED,NULL);
	}
	check(xml_demo_tick(&demo)==0,"the close event runs through the demo tick");
	check(aux_lv_script_ui_closed(ui),"the script closes its XML view");
	xml_demo_cleanup(&demo);
	check(xml_demo_ui(&demo)==NULL&&!demo.script,
		"cleanup releases the bridge before the script engine");
	lv_display_delete(display);
	lv_deinit();
	printf("xml-demo-selftest: %u passed, %u failed\n",checks-failures,failures);
	return failures?1:0;
}
