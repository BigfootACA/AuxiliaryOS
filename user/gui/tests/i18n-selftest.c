/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/font.h>
#include<gui/i18n.h>
#include<stdbool.h>
#include<stdio.h>
#include<string.h>

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

int main(void){
	const gui_font*font;
	static uint8_t storage[GUI_FONT_RASTER_CAPACITY];
	gui_font_raster raster;
	int raster_result;
	bool pixels=false;
	(void)gui_i18n_set_locale("en");
	check(!strcmp(gui_i18n_get_locale(),"en"),"English locale is selected");
	check(gui_font_i18n()==gui_font_builtin()&&!strcmp(gui_i18n_tr("Files"),"Files"),
		"English uses the compact builtin font and catalog text");
	check(gui_i18n_set_locale("zh-CN")&&!strcmp(gui_i18n_get_locale(),"zh-CN"),
		"Chinese locale change is reported");
	font=gui_font_i18n();
	check(font!=gui_font_builtin()&&!strcmp(gui_i18n_tr("Files"),"文件"),
		"Chinese selects the CJK canvas font and translated catalog text");
	raster_result=gui_font_rasterize(font,0x6587,&raster,storage,sizeof(storage));
	check(raster_result==0,
		"CJK canvas font resolves a catalog glyph");
	if(raster_result==0)for(size_t index=0;index<raster.stride*raster.height;index++)
		if(raster.coverage[index])pixels=true;
	check(pixels,"resolved CJK canvas glyph contains visible pixels");
	check(!gui_i18n_set_locale("zh-CN"),"selecting the current locale is stable");
	return failures?1:0;
}
