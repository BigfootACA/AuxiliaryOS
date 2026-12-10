/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-fonts.h>
#include<gui/lvgl-window.h>
#include"../lvgl-material-private.h"
#include<gui/shell-prefs.h>
#include<gui/utf8.h>
#include<fcntl.h>
#include<stdlib.h>
#include<unistd.h>
#include<sys/stat.h>
#include<stdio.h>
#include<string.h>
#include<lvgl.h>

static unsigned failures;
static unsigned flushes;
static uint32_t pixels[160*80];
static uint32_t pixels_second[160*80];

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

static void test_glyphs(const uint32_t*glyphs,unsigned count){
	for(unsigned index=0;index<count;index++){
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

static void test_fallback_glyphs(void){
	static const uint32_t glyphs[]={
		0xf11c,0xf55a,0xf8a2,0xf053,0xf054,0xf00c,0x4e2d,
	};
	test_glyphs(glyphs,sizeof(glyphs)/sizeof(glyphs[0]));
}

/* The test image installs the GB2312 face that liblvgl does not embed. */
static void test_gb2312_glyphs(void){
	/* GB2312 characters no source string uses, as an SSID may. */
	static const uint32_t glyphs[]={0x9f2f,0x9cd7};
	check(!access(AUX_LV_FONT_CJK_EXTRA_PATH,R_OK),
		"the test image installs the GB2312 face");
	test_glyphs(glyphs,sizeof(glyphs)/sizeof(glyphs[0]));
}

static bool real_glyph(const lv_font_t*font,uint32_t letter){
	lv_font_glyph_dsc_t glyph={0};
	bool found=lv_font_get_glyph_dsc(font,&glyph,letter,0);
	bool real=found&&!glyph.is_placeholder;
	if(found)lv_font_glyph_release_draw_data(&glyph);
	return real;
}

/* Copies the first size bytes of the installed face, or all of it when size is 0. */
static bool copy_face(const char*path,size_t size){
	static char data[65536];
	int in=open(AUX_LV_FONT_CJK_EXTRA_PATH,O_RDONLY|O_CLOEXEC);
	int out=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0644);
	size_t total=0;
	bool good=in>=0&&out>=0;
	while(good&&(!size||total<size)){
		size_t want=size&&size-total<sizeof(data)?size-total:sizeof(data);
		ssize_t got=read(in,data,want);
		if(got<=0){good=got==0;break;}
		good=write(out,data,(size_t)got)==got;
		total+=(size_t)got;
	}
	if(in>=0)close(in);
	if(out>=0)close(out);
	return good;
}

/*
 * The GB2312 face path is configurable and every way it can be unusable only
 * costs the characters the embedded subset lacks. Each case makes fresh faces
 * at a size no other case uses.
 */
static void test_gb2312_path(void){
	static const struct{const char*path;size_t size;bool copy;const char*what;}cases[]={
		{"/nonexistent/cjk-gb2312.ttf",0,false,"a missing GB2312 face"},
		{"/tmp/cjk-gb2312-short.ttf",512,true,"a truncated GB2312 face"},
		{"/tmp",0,false,"a GB2312 path that is not a readable file"},
	};
	char message[160];
	uint32_t base=31;
	const lv_font_t*font;
	aux_lv_font_set_cjk_extra_path("/tmp/cjk-gb2312-copy.ttf");
	check(copy_face("/tmp/cjk-gb2312-copy.ttf",0),"copy the GB2312 face to a configured path");
	font=aux_lv_font_px(base++);
	check(real_glyph(font,0x9f2f),"a configured GB2312 path supplies characters the subset lacks");
	for(unsigned index=0;index<sizeof(cases)/sizeof(cases[0]);index++){
		if(cases[index].copy)
			check(copy_face(cases[index].path,cases[index].size),"write a truncated GB2312 face");
		aux_lv_font_set_cjk_extra_path(cases[index].path);
		font=aux_lv_font_px(base++);
		snprintf(message,sizeof(message),"%s leaves the subset working",cases[index].what);
		check(font&&real_glyph(font,0x4e2d),message);
		snprintf(message,sizeof(message),"%s gives no glyph outside the subset",cases[index].what);
		check(!real_glyph(font,0x9f2f),message);
	}
	/* Replaced under an open face: later glyphs fail, nothing else does. */
	aux_lv_font_set_cjk_extra_path("/tmp/cjk-gb2312-copy.ttf");
	font=aux_lv_font_px(base++);
	check(real_glyph(font,0x9f2f),"an open GB2312 face resolves before its file changes");
	check(copy_face("/tmp/cjk-gb2312-copy.ttf",512),"truncate the GB2312 face under an open font");
	check(!real_glyph(font,0x9cd6)&&real_glyph(font,0x4e2d),
		"a GB2312 face truncated after opening only loses its own glyphs");
	aux_lv_font_set_cjk_extra_path(NULL);
	unlink("/tmp/cjk-gb2312-copy.ttf");
	unlink("/tmp/cjk-gb2312-short.ttf");
}

#define CATALOG_DIR "/usr/share/locale/zh_CN/LC_MESSAGES"

struct catalog_dirent64{
	uint64_t inode;
	int64_t offset;
	uint16_t record_length;
	uint8_t type;
	char name[];
};

static uint32_t catalog_word(const uint8_t*data,size_t at){
	uint32_t value;
	memcpy(&value,data+at,4);
	return value;
}

/* Each character a translation in one .mo file holds that the normal face cannot draw. */
static void catalog_glyphs(const uint8_t*data,size_t size,const char*name,unsigned*checked,unsigned*missing){
	uint32_t count,table;
	if(size<28||catalog_word(data,0)!=0x950412deU){
		check(false,"installed catalogs are little-endian .mo files");
		return;
	}
	count=catalog_word(data,8),table=catalog_word(data,16);
	for(uint32_t entry=0;entry<count&&(size_t)table+entry*8+8<=size;entry++){
		uint32_t length=catalog_word(data,table+entry*8),offset=catalog_word(data,table+entry*8+4);
		const char*text=(const char*)data+offset;
		size_t used;
		uint32_t code;
		if(offset>=size||length>=size-offset)break;
		for(size_t at=0;at<length;at+=used){
			lv_font_glyph_dsc_t glyph={0};
			if(gui_utf8_decode(text+at,length-at,&used,&code)<0){
				used=1;
				continue;
			}
			if(code<0x80)continue;
			(*checked)++;
			if(lv_font_get_glyph_dsc(aux_lv_font_normal(),&glyph,code,0)&&!glyph.is_placeholder)continue;
			if((*missing)++<8)printf("FAIL: U+%04X in %s has no glyph\n",(unsigned)code,name);
		}
	}
}

/* Every character of every installed Chinese translation is in the embedded CJK subset, so none draws as a box. */
static void test_catalog_glyphs(void){
	static uint8_t buffer[4096];
	unsigned missing=0,checked=0,catalogs=0;
	ssize_t length;
	int dir=open(CATALOG_DIR,O_RDONLY|O_DIRECTORY);
	check(dir>=0,"the Chinese catalogs are installed");
	if(dir<0)return;
	while((length=getdents64(dir,buffer,sizeof(buffer)))>0)
		for(size_t offset=0;offset<(size_t)length;){
			struct catalog_dirent64*entry=(struct catalog_dirent64*)(buffer+offset);
			char path[256];
			struct stat st;
			uint8_t*data;
			int fd;
			if(!entry->record_length)break;
			offset+=entry->record_length;
			if(!strstr(entry->name,".mo"))continue;
			snprintf(path,sizeof(path),"%s/%s",CATALOG_DIR,entry->name);
			if((fd=open(path,O_RDONLY))<0||fstat(fd,&st)<0||!(data=malloc((size_t)st.st_size))){
				if(fd>=0)close(fd);
				check(false,"an installed catalog can be read");
				continue;
			}
			if(read(fd,data,(size_t)st.st_size)==(ssize_t)st.st_size){
				catalog_glyphs(data,(size_t)st.st_size,entry->name,&checked,&missing);
				catalogs++;
			}
			free(data);
			close(fd);
		}
	close(dir);
	check(catalogs>0&&checked>0&&!missing,"the CJK font covers every installed Chinese translation");
}

/* A label of Latin and CJK text draws ink for each part: the CJK glyph comes through the fallback face. */
static void test_mixed_utf8(lv_display_t*display){
	lv_obj_t*screen=lv_display_get_screen_active(display),*label;
	lv_area_t box;
	uint32_t background;
	unsigned inked_columns=0;
	lv_obj_set_style_bg_color(screen,lv_color_hex(0x101820),0);
	lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
	label=lv_label_create(screen);
	lv_obj_set_style_text_color(label,lv_color_hex(0xffffff),0);
	lv_label_set_text(label,"A\xe4\xb8\xad""B");
	lv_refr_now(display);
	background=pixels[79*160+159];
	lv_obj_get_coords(label,&box);
	for(int32_t x=box.x1;x<=box.x2&&x<160;x++)
		for(int32_t y=box.y1;y<=box.y2&&y<80;y++)
			if(x>=0&&y>=0&&pixels[y*160+x]!=background){inked_columns++;break;}
	check(lv_area_get_width(&box)>0&&inked_columns*2>(unsigned)lv_area_get_width(&box)/2U,
		"LVGL draws mixed UTF-8 text including fallback glyphs");
	lv_obj_delete(label);
	lv_obj_remove_local_style_prop(screen,LV_STYLE_BG_COLOR,0);
	lv_obj_remove_local_style_prop(screen,LV_STYLE_BG_OPA,0);
}

static void test_multi_display_font_rebuild(void){
	uint32_t original_dpi=shell_prefs_ui_dpi();
	lv_display_t*first=lv_display_create(160,80);
	lv_display_t*second=lv_display_create(160,80);
	lv_obj_t*first_label,*second_label,*inactive,*inactive_label,*shared_label;
	const lv_font_t*old_font,*new_font,*old_sized,*new_sized;
	check(first&&second,"FreeType rebuild test creates two displays");
	if(!first||!second)goto done;
	lv_display_set_color_format(first,LV_COLOR_FORMAT_ARGB8888);
	lv_display_set_buffers(
		first,pixels,NULL,sizeof(pixels),LV_DISPLAY_RENDER_MODE_DIRECT
	);
	lv_display_set_flush_cb(first,flush_display);
	lv_display_set_color_format(second,LV_COLOR_FORMAT_ARGB8888);
	lv_display_set_buffers(
		second,pixels_second,NULL,sizeof(pixels_second),
		LV_DISPLAY_RENDER_MODE_DIRECT
	);
	lv_display_set_flush_cb(second,flush_display);
	aux_lv_fonts_apply(first);
	first_label=lv_label_create(lv_display_get_screen_active(first));
	second_label=lv_label_create(lv_display_get_screen_active(second));
	lv_label_set_text(first_label,"first");
	lv_label_set_text(second_label,"second");
	old_font=aux_lv_font_normal();
	old_sized=aux_lv_font_px(24);
	lv_obj_set_style_text_font(first_label,old_font,0);
	lv_obj_set_style_text_font(second_label,old_sized,0);
	lv_display_set_default(second);
	inactive=lv_obj_create(NULL);
	lv_display_set_default(first);
	inactive_label=lv_label_create(inactive);
	shared_label=lv_label_create(inactive);
	lv_label_set_text(inactive_label,"inactive");
	lv_label_set_text(shared_label,"shared");
	lv_obj_set_style_text_font(inactive_label,old_sized,0);
	aux_m3_theme_init(second,SHELL_PREFS_THEME_DARK);
	lv_obj_add_style(
		shared_label,&aux_m3_styles_get()->screen,0
	);
	shell_prefs_set_ui_dpi(SHELL_PREFS_DPI_DEFAULT*2U);
	aux_lv_fonts_apply(first);
	new_font=aux_lv_font_normal();
	new_sized=aux_lv_font_px(24);
	check(lv_obj_get_style_text_font(first_label,0)==new_font,
		"the first display rebinds local fonts after a dpi change");
	check(lv_obj_get_style_text_font(second_label,0)==new_sized,
		"size-specific fonts survive a dpi change");
	check(lv_obj_get_style_text_font(inactive_label,0)==new_sized,
		"inactive screens rebind fonts after a dpi change");
	check(lv_obj_get_style_text_font(shared_label,0)==new_font,
		"shared Material styles rebind fonts after a dpi change");
	check(lv_obj_get_style_text_font(second_label,0)!=old_sized,
		"the second display does not retain a freed FreeType face");
	lv_display_set_default(second);
	lv_screen_load(inactive);
	lv_display_set_default(first);
	lv_refr_now(first);
	lv_refr_now(second);
done:
	shell_prefs_set_ui_dpi(original_dpi);
	if(first)aux_lv_fonts_apply(first);
	if(second)lv_display_delete(second);
	if(first)lv_display_delete(first);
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
	test_gb2312_glyphs();
	test_gb2312_path();
	test_mixed_utf8(display);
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
	test_catalog_glyphs();
	test_multi_display_font_rebuild();
	test_widget_rendering();
	if(failures){
		printf("%u FreeType selftest failure(s)\n",failures);
		return 1;
	}
	printf("gui-freetype-selftest passed: %u glyphs\n",rendered);
	return 0;
}
