/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/gui.h>
#include"../canvas-private.h"
#include<errno.h>
#include<limits.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static unsigned failures;
static uint8_t font_buffer[48*40*4];
static uint8_t control_buffer[160*48*4];

extern unsigned gui_advanced_selftest(void);
extern unsigned gui_complex_selftest(void);

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static bool color_equal(gui_color first,gui_color second){
	return first.red==second.red&&first.green==second.green&&
		first.blue==second.blue&&first.alpha==second.alpha;
}

static bool canvas_has_alpha(const gui_canvas*canvas){
	for(uint32_t y=0;y<canvas->height;y++)for(uint32_t x=0;x<canvas->width;x++){
		gui_color pixel;
		if(gui_canvas_get_pixel(canvas,(int32_t)x,(int32_t)y,&pixel)==0&&pixel.alpha)return true;
	}
	return false;
}

static bool canvas_has_partial_alpha(const gui_canvas*canvas){
	for(uint32_t y=0;y<canvas->height;y++)for(uint32_t x=0;x<canvas->width;x++){
		gui_color pixel;
		if(gui_canvas_get_pixel(canvas,(int32_t)x,(int32_t)y,&pixel)==0&&
			pixel.alpha&&pixel.alpha<255)return true;
	}
	return false;
}

static void test_geometry(void){
	gui_rect first={-4,2,10,8},second={2,-2,8,8},intersection;
	gui_rect united,inset;
	check(gui_rect_contains(&first,(gui_point){0,3}),"rectangle contains interior point");
	check(!gui_rect_contains(&first,(gui_point){6,3}),"rectangle excludes its right edge");
	check(gui_rect_intersect(&first,&second,&intersection)&&
		intersection.x==2&&intersection.y==2&&intersection.width==4&&intersection.height==4,
		"rectangle intersection is exact");
	united=gui_rect_union(&first,&second);
	check(united.x==-4&&united.y==-2&&united.width==14&&united.height==12,
		"rectangle union includes both inputs");
	inset=gui_rect_inset(&first,5);
	check(gui_rect_empty(&inset),"oversized inset produces an empty rectangle");
}

static void test_canvas(void){
	uint8_t buffer[16*12*4]={0};
	uint8_t source_buffer[4*4*4]={0};
	uint8_t xrgb_buffer[4]={0};
	const uint8_t mask[6]={0,255,128,255,0,255};
	gui_canvas canvas,source,xrgb;
	gui_color pixel;
	gui_rect dirty,clip={8,0,2,2},fill={-2,-2,6,6},source_rect={0,0,4,4};
	check(gui_canvas_init(&canvas,buffer,sizeof(buffer),16,12,16*4,GUI_PIXEL_ARGB8888)==0,
		"ARGB canvas initializes");
	check(gui_canvas_init(&source,source_buffer,sizeof(source_buffer),4,4,4*4,GUI_PIXEL_ARGB8888)==0,
		"source canvas initializes");
	check(gui_canvas_clear(&canvas,GUI_COLOR(0x12,0x34,0x56,0x78))==0&&
		buffer[0]==0x78&&buffer[1]==0x12&&buffer[2]==0x34&&buffer[3]==0x56,
		"ARGB canvas stores pixels in A, R, G, B byte order");
	check(gui_canvas_init(&xrgb,xrgb_buffer,sizeof(xrgb_buffer),1,1,4,GUI_PIXEL_XRGB8888)==0&&
		gui_canvas_put_pixel(&xrgb,0,0,GUI_COLOR(0x12,0x34,0x56,0xff))==0&&
		xrgb_buffer[0]==0xff&&xrgb_buffer[1]==0x12&&xrgb_buffer[2]==0x34&&xrgb_buffer[3]==0x56&&
		gui_canvas_get_pixel(&xrgb,0,0,&pixel)==0&&color_equal(pixel,GUI_COLOR(0x12,0x34,0x56,0xff)),
		"XRGB canvas stores opaque pixels in X, R, G, B byte order");
	gui_canvas_clear(&canvas,GUI_COLOR_TRANSPARENT);
	gui_canvas_take_damage(&canvas,NULL);
	check(gui_canvas_fill_rect(&canvas,&fill,GUI_COLOR(200,20,10,255))==0&&
		gui_canvas_get_pixel(&canvas,3,3,&pixel)==0&&color_equal(pixel,GUI_COLOR(200,20,10,255)),
		"clipped fill writes its visible region");
	check(gui_canvas_get_pixel(&canvas,4,4,&pixel)==0&&color_equal(pixel,GUI_COLOR_TRANSPARENT),
		"clipped fill does not escape its visible region");
	check(gui_canvas_put_pixel(&canvas,3,3,GUI_COLOR(0,220,0,128))==0&&
		gui_canvas_get_pixel(&canvas,3,3,&pixel)==0&&pixel.green>100&&pixel.red<200,
		"alpha pixels blend with destination content");
	check(gui_canvas_take_damage(&canvas,&dirty)&&dirty.x==0&&dirty.y==0&&
		dirty.width==4&&dirty.height==4&&!gui_canvas_take_damage(&canvas,NULL),
		"canvas coalesces and consumes damage");
	gui_canvas_clear(&canvas,GUI_COLOR_TRANSPARENT);
	gui_canvas_take_damage(&canvas,NULL);
	check(gui_canvas_set_clip(&canvas,&(gui_rect){1,0,2,2})==0&&
		gui_canvas_blend_mask(
			&canvas,(gui_point){0,0},mask,sizeof(mask),3,3,2,GUI_COLOR_WHITE
		)==0&&
		gui_canvas_get_pixel(&canvas,0,1,&pixel)==0&&color_equal(pixel,GUI_COLOR_TRANSPARENT)&&
		gui_canvas_get_pixel(&canvas,1,0,&pixel)==0&&color_equal(pixel,GUI_COLOR_WHITE)&&
		gui_canvas_get_pixel(&canvas,2,0,&pixel)==0&&pixel.alpha==128&&
		gui_canvas_take_damage(&canvas,&dirty)&&dirty.x==1&&dirty.y==0&&
		dirty.width==2&&dirty.height==2,
		"alpha mask blending clips once and coalesces its damage");
	gui_canvas_set_clip(&canvas,NULL);
	check(gui_canvas_set_clip(&canvas,&clip)==0&&
		gui_canvas_fill_rect(&canvas,&(gui_rect){0,0,16,12},GUI_COLOR_WHITE)==0&&
		gui_canvas_get_pixel(&canvas,8,0,&pixel)==0&&color_equal(pixel,GUI_COLOR_WHITE)&&
		gui_canvas_get_pixel(&canvas,7,0,&pixel)==0&&color_equal(pixel,GUI_COLOR_TRANSPARENT),
		"canvas clip constrains drawing primitives");
	check(gui_canvas_clear(&canvas,GUI_COLOR_TRANSPARENT)==0&&
		gui_canvas_get_pixel(&canvas,8,0,&pixel)==0&&color_equal(pixel,GUI_COLOR_TRANSPARENT),
		"canvas clear replaces pixels and ignores the drawing clip");
	gui_canvas_set_clip(&canvas,NULL);
	gui_canvas_take_damage(&canvas,NULL);
	gui_canvas_clear(&source,GUI_COLOR(10,40,220,255));
	check(gui_canvas_blit(&canvas,(gui_point){14,10},&source,&source_rect)==0&&
		gui_canvas_get_pixel(&canvas,15,11,&pixel)==0&&color_equal(pixel,GUI_COLOR(10,40,220,255)),
		"blit clips at the destination boundary");
	check(gui_canvas_draw_line(&canvas,(gui_point){0,11},(gui_point){15,11},GUI_COLOR_WHITE)==0&&
		gui_canvas_get_pixel(&canvas,8,11,&pixel)==0&&color_equal(pixel,GUI_COLOR_WHITE),
		"line rasterization covers intermediate pixels");
	gui_canvas_clear(&canvas,GUI_COLOR_TRANSPARENT);
	gui_canvas_take_damage(&canvas,NULL);
	check(gui_canvas_fill_round_rect(
		&canvas,&(gui_rect){0,0,10,10},4,GUI_COLOR(255,0,0,255)
	)==0&&
		gui_canvas_get_pixel(&canvas,5,5,&pixel)==0&&color_equal(pixel,GUI_COLOR(255,0,0,255))&&
		gui_canvas_get_pixel(&canvas,4,0,&pixel)==0&&color_equal(pixel,GUI_COLOR(255,0,0,255))&&
		gui_canvas_get_pixel(&canvas,5,0,&pixel)==0&&color_equal(pixel,GUI_COLOR(255,0,0,255))&&
		gui_canvas_get_pixel(&canvas,0,4,&pixel)==0&&color_equal(pixel,GUI_COLOR(255,0,0,255))&&
		gui_canvas_get_pixel(&canvas,9,4,&pixel)==0&&color_equal(pixel,GUI_COLOR(255,0,0,255))&&
		gui_canvas_get_pixel(&canvas,2,1,&pixel)==0&&color_equal(pixel,GUI_COLOR(255,0,0,255))&&
		gui_canvas_get_pixel(&canvas,1,1,&pixel)==0&&color_equal(pixel,GUI_COLOR_TRANSPARENT)&&
		gui_canvas_get_pixel(&canvas,3,0,&pixel)==0&&color_equal(pixel,GUI_COLOR_TRANSPARENT)&&
		gui_canvas_get_pixel(&canvas,0,0,&pixel)==0&&color_equal(pixel,GUI_COLOR_TRANSPARENT),
		"rounded fill covers row spans and skips sharp corners");
	errno=0;
	check(gui_canvas_init(&source,source_buffer,4,4,4,16,GUI_PIXEL_ARGB8888)<0&&errno==ENOSPC,
		"canvas rejects undersized storage");
}

static void test_font(void){
	gui_canvas canvas;
	gui_size size;
	const gui_font*font=gui_font_builtin();
	const char text[]="Ab\nC";
	size_t used=0;
	uint32_t code=0;
	check(font&&font->rasterize&&font->advance==8,
		"builtin font uses the compact FreeType mono raster path");
	memset(font_buffer,0,sizeof(font_buffer));
	gui_canvas_init(&canvas,font_buffer,sizeof(font_buffer),48,40,48*4,GUI_PIXEL_ARGB8888);
	check(gui_font_measure(font,text,sizeof(text)-1,&size)==0&&
		size.width==font->advance*2U&&size.height==font->glyph_height*2U+font->line_gap,
		"font measures multiline text");
	check(gui_font_draw(&canvas,(gui_point){1,1},font,text,sizeof(text)-1,
		GUI_COLOR_WHITE,GUI_COLOR_TRANSPARENT)==0,"font draws UTF-8 text");
	check(canvas_has_alpha(&canvas),"rasterized glyph produces visible pixels");
	check(canvas_has_partial_alpha(&canvas),"FreeType glyph preserves antialiasing coverage");
	check(gui_utf8_decode("\xe2\x82\xac",3,&used,&code)==0&&used==3&&code==0x20ac,
		"UTF-8 decoder accepts a valid scalar");
	{
		const char latin1[]="caf\xc3\xa9 \xc2\xb0""C";
		gui_canvas_clear(&canvas,GUI_COLOR_TRANSPARENT);
		check(gui_font_measure(font,latin1,sizeof(latin1)-1,&size)==0&&size.width>0,
			"font measures Latin-1 Supplement text");
		check(gui_font_draw(
			&canvas,(gui_point){0,0},font,latin1,sizeof(latin1)-1,
			GUI_COLOR_WHITE,GUI_COLOR_TRANSPARENT
		)==0,"font draws Latin-1 Supplement glyphs");
		check(canvas_has_alpha(&canvas),"Latin-1 glyph rasterization is visible");
	}
	errno=0;
	check(gui_utf8_decode("\xc0\x80",2,&used,&code)<0&&errno==EILSEQ,
		"UTF-8 decoder rejects overlong sequences");
}

static void test_layout(void){
	gui_rect container={10,20,100,30};
	gui_layout_item items[3]={
		{.minimum={10,8},.preferred={20,10},.maximum={0,0},.flex=1,.visible=true},
		{.minimum={10,8},.preferred={20,12},.maximum={40,0},.flex=1,.visible=true},
		{.minimum={10,8},.preferred={20,8},.maximum={0,0},.flex=0,.visible=true},
	};
	check(gui_layout_flex(&container,items,3,GUI_LAYOUT_ROW,5,
		GUI_LAYOUT_START,GUI_LAYOUT_ALIGN_CENTER)==0,"row flex layout succeeds");
	check(items[0].frame.x==10&&items[0].frame.width==35&&
		items[1].frame.x==50&&items[1].frame.width==35&&items[2].frame.x==90,
		"flex layout distributes free space and gaps");
	check(items[0].frame.y==30&&items[1].frame.y==29,
		"cross-axis centering uses each preferred height");
	container.width=35;
	check(gui_layout_flex(&container,items,3,GUI_LAYOUT_ROW,5,
		GUI_LAYOUT_START,GUI_LAYOUT_ALIGN_STRETCH)==0&&
		items[0].frame.width>=10&&items[1].frame.width>=10&&items[2].frame.width>=10,
		"constrained layout respects minimum widths");
}

static void test_scroll_axis_input(void){
	gui_scroll_axis_input input={0};
	check(gui_scroll_axis_input_steps(&input,REL_WHEEL_HI_RES,60)==0&&
		input.vertical_remainder==60&&!input.horizontal_remainder,
		"partial high-resolution wheel input remains below one step");
	check(gui_scroll_axis_input_steps(&input,REL_WHEEL_HI_RES,60)==1&&
		!input.vertical_remainder,
		"high-resolution wheel input emits one step at 120 units");
	check(gui_scroll_axis_input_steps(&input,REL_HWHEEL_HI_RES,-240)==-2&&
		!input.horizontal_remainder,
		"horizontal high-resolution input preserves direction and magnitude");
	check(gui_scroll_axis_input_steps(&input,REL_WHEEL_HI_RES,-30)==0&&
		input.vertical_remainder==-30&&
		gui_scroll_axis_input_steps(&input,REL_WHEEL,3)==3&&
		!input.vertical_remainder,
		"legacy wheel input clears the matching high-resolution remainder");
	check(gui_scroll_axis_input_steps(&input,REL_X,100)==0&&
		!input.vertical_remainder&&!input.horizontal_remainder,
		"non-wheel relative axes do not alter scroll accumulation");
	input.vertical_remainder=INT64_MAX-10;
	check(gui_scroll_axis_input_steps(&input,REL_WHEEL_HI_RES,20)==INT_MAX&&
		input.vertical_remainder==INT64_MAX%GUI_SCROLL_WHEEL_HI_RES_UNITS,
		"high-resolution accumulation saturates before result conversion");
	input.horizontal_remainder=45;
	gui_scroll_axis_input_reset(&input);
	check(!input.vertical_remainder&&!input.horizontal_remainder,
		"axis input reset clears both independent remainders");
}

static unsigned activations;

static void activated(gui_control*control,void*opaque){
	(void)control;
	(*(unsigned*)opaque)++;
}

static void test_theme_and_controls(void){
	gui_canvas canvas;
	gui_theme theme;
	gui_control button,checkbox,slider;
	gui_rect clip;
	gui_control_event event={.type=GUI_CONTROL_EVENT_POINTER_DOWN,.position={10,10},.primary=true};
	gui_color dark_text,light_text;
	memset(control_buffer,0,sizeof(control_buffer));
	gui_canvas_init(&canvas,control_buffer,sizeof(control_buffer),160,48,160*4,GUI_PIXEL_ARGB8888);
	gui_theme_default(&theme);
	check(gui_theme_set_density(&theme,GUI_THEME_TOUCH)==0&&
		theme.control_height==44&&theme.padding==12,"touch density enlarges interaction targets");
	gui_theme_set_density(&theme,GUI_THEME_DESKTOP);
	dark_text=gui_theme_text_on(GUI_COLOR(250,250,250,255));
	light_text=gui_theme_text_on(GUI_COLOR(5,5,5,255));
	check(color_equal(dark_text,GUI_COLOR_BLACK)&&color_equal(light_text,GUI_COLOR_WHITE),
		"theme chooses contrasting text");
	gui_theme_high_contrast(&theme,true);
	check(theme.high_contrast&&theme.border_width==2&&color_equal(theme.border,GUI_COLOR_WHITE),
		"high-contrast theme changes visual metrics");
	gui_theme_default(&theme);
	gui_control_init(&button,GUI_CONTROL_BUTTON,"Apply");
	button.frame=(gui_rect){2,2,60,24},button.action=activated,button.opaque=&activations;
	check(gui_control_handle_event(&button,&event)>0&&(button.state&GUI_CONTROL_PRESSED),
		"button captures a primary press");
	event.type=GUI_CONTROL_EVENT_POINTER_UP;
	check(gui_control_handle_event(&button,&event)>0&&activations==1&&
		!(button.state&GUI_CONTROL_PRESSED),"button activates on release inside");
	check(gui_control_draw(&canvas,&button,&theme)==0,"button renders into a software canvas");
	gui_control_init(&checkbox,GUI_CONTROL_CHECKBOX,"Network");
	checkbox.frame=(gui_rect){64,2,90,24};
	event.type=GUI_CONTROL_EVENT_POINTER_DOWN,event.position=(gui_point){70,10};
	gui_control_handle_event(&checkbox,&event);
	event.type=GUI_CONTROL_EVENT_POINTER_UP;
	check(gui_control_handle_event(&checkbox,&event)>0&&
		(checkbox.state&GUI_CONTROL_CHECKED),"checkbox toggles on click");
	check(gui_control_draw(&canvas,&checkbox,&theme)==0,"checkbox renders into a software canvas");
	gui_control_init(&slider,GUI_CONTROL_SLIDER,NULL);
	slider.frame=(gui_rect){2,30,100,16};
	event.type=GUI_CONTROL_EVENT_POINTER_DOWN,event.position=(gui_point){52,36};
	check(gui_control_handle_event(&slider,&event)>0&&slider.value>=49&&slider.value<=51,
		"slider maps pointer position to value");
	check(gui_control_draw(&canvas,&slider,&theme)==0,"slider renders into a software canvas");
	check(gui_canvas_get_clip(&canvas,&clip)==0&&clip.x==0&&clip.y==0&&
		clip.width==canvas.width&&clip.height==canvas.height,"control drawing restores the caller clip");
}

int main(void){
	test_geometry();
	test_canvas();
	test_font();
	test_layout();
	test_scroll_axis_input();
	test_theme_and_controls();
	failures+=gui_advanced_selftest();
	failures+=gui_complex_selftest();
	if(failures){
		printf("GUI selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("GUI selftest: all checks passed\n");
	return 0;
}
