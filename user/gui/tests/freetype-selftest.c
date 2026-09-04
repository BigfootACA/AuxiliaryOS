/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-fonts.h>
#include<gui/lvgl-window.h>
#include<stdio.h>
#include<string.h>
#include<lvgl.h>

static unsigned failures;
static unsigned flushes;
static uint32_t pixels[160*80];

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void flush_display(lv_display_t*display,const lv_area_t*area,uint8_t*map){
	(void)area;
	(void)map;
	flushes++;
	lv_display_flush_ready(display);
}

static void test_fallback_glyphs(void){
	static const uint32_t glyphs[]={
		0xf11c,0xf55a,0xf8a2,0xf053,0xf054,0xf00c,0x4e2d,
	};
	for(unsigned index=0;index<sizeof(glyphs)/sizeof(glyphs[0]);index++){
		lv_font_glyph_dsc_t glyph={0};
		lv_draw_buf_t*draw_buf;
		const void*bitmap;
		bool found=lv_font_get_glyph_dsc(
			aux_lv_font_normal(),&glyph,glyphs[index],0
		);
		check(found,"FreeType face resolves IME symbols and CJK through its fallback");
		if(!found)continue;
		check(!glyph.is_placeholder,"FreeType fallback resolves a real glyph instead of a placeholder");
		check(glyph.resolved_font&&glyph.resolved_font->get_glyph_bitmap==
			aux_lv_font_normal()->get_glyph_bitmap,
			"fallback glyph is rasterized by the FreeType 2 backend");
		draw_buf=lv_draw_buf_create(
			glyph.box_w,glyph.box_h,LV_COLOR_FORMAT_A8,LV_STRIDE_AUTO
		);
		check(draw_buf!=NULL,"fallback glyph allocates its raster buffer");
		if(!draw_buf){
			lv_font_glyph_release_draw_data(&glyph);
			continue;
		}
		bitmap=lv_font_get_glyph_bitmap(&glyph,draw_buf);
		check(bitmap&&draw_buf->data,"fallback glyph has renderable bitmap data");
		lv_font_glyph_release_draw_data(&glyph);
		lv_draw_buf_destroy(draw_buf);
	}
}

static void test_cpu_blitter_utf8(void){
	static uint32_t blit_pixels[256*48];
	const uint32_t background=0xff101820U;
	bool changed=false;
	for(size_t index=0;index<sizeof(blit_pixels)/sizeof(*blit_pixels);index++)
		blit_pixels[index]=background;
	aux_lv_blit_ttf_text(
		blit_pixels,256,48,8,6,aux_lv_font_normal(),"A\xe4\xb8\xad""B",
		lv_color_hex(0xffffff)
	);
	for(size_t index=0;index<sizeof(blit_pixels)/sizeof(*blit_pixels);index++)
		if(blit_pixels[index]!=background){
			changed=true;
			break;
		}
	check(changed,"CPU FreeType blitter renders mixed UTF-8 text including fallback glyphs");
}

static void test_cpu_blitter_stride(void){
	static uint32_t buffer[40*48];
	const uint32_t background=0xff101820U;
	const size_t width=32,stride=40,height=48;
	bool changed=false,padding_changed=false;
	for(size_t index=0;index<sizeof(buffer)/sizeof(*buffer);index++)
		buffer[index]=background;
	aux_lv_blit_ttf_text_stride(
		buffer,width,height,stride,2,6,aux_lv_font_normal(),"Stride",
		lv_color_hex(0xffffff)
	);
	for(size_t row=0;row<height;row++){
		for(size_t column=0;column<width;column++)
			if(buffer[row*stride+column]!=background)changed=true;
		for(size_t column=width;column<stride;column++)
			if(buffer[row*stride+column]!=background)padding_changed=true;
	}
	check(changed,"stride-aware CPU FreeType blitter renders text");
	check(!padding_changed,"stride-aware CPU FreeType blitter preserves row padding");
}

static void test_widget_rendering(void){
	lv_display_t*display=lv_display_create(160,80);
	lv_obj_t*screen,*label,*textarea,*button,*button_label;
	unsigned placeholder_flushes;
	check(display!=NULL,"FreeType widget test creates a display");
	if(!display)return;
	lv_display_set_color_format(display,LV_COLOR_FORMAT_ARGB8888);
	lv_display_set_buffers(display,pixels,NULL,sizeof(pixels),LV_DISPLAY_RENDER_MODE_DIRECT);
	lv_display_set_flush_cb(display,flush_display);
	aux_lv_fonts_apply(display);
	test_fallback_glyphs();
	test_cpu_blitter_utf8();
	test_cpu_blitter_stride();
	screen=lv_display_get_screen_active(display);
	label=lv_label_create(screen);
	aux_lv_label_setup_ttf(label,aux_lv_font_large(),120,"FreeType 2");
	check(lv_obj_get_style_text_font(label,0)==aux_lv_font_large(),
		"label helper binds the requested FreeType face");
	textarea=lv_textarea_create(screen);
	lv_obj_set_size(textarea,120,32);
	lv_obj_align(textarea,LV_ALIGN_BOTTOM_LEFT,0,0);
	lv_textarea_set_placeholder_text(textarea,"Search applications");
	check(!strcmp(lv_textarea_get_placeholder_text(textarea),"Search applications"),
		"textarea keeps its FreeType placeholder text");
	check(lv_obj_get_style_text_font(textarea,0)==aux_lv_font_normal(),
		"textarea inherits the FreeType theme face");
	check(lv_obj_get_style_text_font(textarea,LV_PART_TEXTAREA_PLACEHOLDER)==aux_lv_font_normal(),
		"textarea placeholder inherits the FreeType theme face");
	button=lv_button_create(screen);
	button_label=lv_label_create(button);
	lv_label_set_text(button_label,"button");
	aux_lv_list_button_use_ttf(button);
	check(lv_obj_get_style_text_font(button_label,0)==aux_lv_font_normal(),
		"list button helper binds the FreeType face");
	lv_refr_now(display);
	placeholder_flushes=flushes;
	check(placeholder_flushes>0,"FreeType label and textarea placeholder render through LVGL");
	lv_textarea_set_text(textarea,"input");
	lv_refr_now(display);
	check(flushes>placeholder_flushes,"FreeType textarea text replaces its placeholder");
	lv_display_delete(display);
}

int main(void){
	const lv_font_t*fonts[3];
	unsigned rendered=0;

	check(aux_lv_init()==0,"LVGL initializes");
	check(aux_lv_fonts_init()==0,"FreeType 2 initializes embedded fonts");
	fonts[0]=aux_lv_font_small();
	fonts[1]=aux_lv_font_normal();
	fonts[2]=aux_lv_font_large();
	for(unsigned face=0;face<sizeof(fonts)/sizeof(fonts[0]);face++)
		for(uint32_t unicode=33;unicode<=126;unicode++){
			lv_font_glyph_dsc_t glyph={0};
			const lv_draw_buf_t*bitmap;
			if(!lv_font_get_glyph_dsc(fonts[face],&glyph,unicode,0))continue;
			bitmap=lv_font_get_glyph_bitmap(&glyph,NULL);
			check(bitmap&&bitmap->data,"FreeType 2 rasterizes a cached glyph");
			lv_font_glyph_release_draw_data(&glyph);
			rendered++;
		}
	check(rendered==282,"FreeType 2 survives glyph cache eviction across three sizes");
	test_widget_rendering();
	if(failures){
		printf("%u FreeType selftest failure(s)\n",failures);
		return 1;
	}
	printf("gui-freetype-selftest passed: %u glyphs\n",rendered);
	return 0;
}
