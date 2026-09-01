/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-fonts.h>
#include<gui/lvgl-window.h>
#include<stdio.h>
#include<lvgl.h>

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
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
	if(failures){
		printf("%u FreeType selftest failure(s)\n",failures);
		return 1;
	}
	printf("gui-freetype-selftest passed: %u glyphs\n",rendered);
	return 0;
}
