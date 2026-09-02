/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/font.h>
#include<gui/i18n.h>
#include<errno.h>
#include<limits.h>
#include<pthread.h>
#include<ft2build.h>
#include FT_FREETYPE_H

#define GUI_I18N_FONT_WIDTH 12U
#define GUI_I18N_FONT_HEIGHT 16U
#define GUI_I18N_FONT_BASELINE 13

extern const uint8_t aux_lv_font_cjk_ttf[];
extern const uint8_t aux_lv_font_cjk_ttf_end[];

static FT_Library gui_i18n_freetype_library;
static FT_Face gui_i18n_freetype_face;
static pthread_once_t gui_i18n_freetype_once=PTHREAD_ONCE_INIT;
static pthread_mutex_t gui_i18n_freetype_lock=PTHREAD_MUTEX_INITIALIZER;
static bool gui_i18n_freetype_ready;

static void gui_i18n_freetype_initialize(void){
	size_t size=(size_t)(aux_lv_font_cjk_ttf_end-aux_lv_font_cjk_ttf);
	if(!size||size>LONG_MAX)return;
	if(FT_Init_FreeType(&gui_i18n_freetype_library))return;
	if(FT_New_Memory_Face(
		gui_i18n_freetype_library,aux_lv_font_cjk_ttf,
		(FT_Long)size,0,&gui_i18n_freetype_face
	))goto fail_library;
	if(FT_Set_Pixel_Sizes(
		gui_i18n_freetype_face,0,GUI_I18N_FONT_WIDTH
	))goto fail_face;
	gui_i18n_freetype_ready=true;
	return;

fail_face:
	FT_Done_Face(gui_i18n_freetype_face);
	gui_i18n_freetype_face=NULL;
fail_library:
	FT_Done_FreeType(gui_i18n_freetype_library);
	gui_i18n_freetype_library=NULL;
}

static uint8_t gui_i18n_freetype_gray(
	const FT_Bitmap*bitmap,const uint8_t*row,unsigned x
){
	if(bitmap->pixel_mode==FT_PIXEL_MODE_MONO)
		return(row[x/8U]&(0x80U>>(x&7U)))?255:0;
	if(bitmap->pixel_mode==FT_PIXEL_MODE_GRAY){
		unsigned levels=bitmap->num_grays;
		if(levels<=1)return row[x]?255:0;
		return(uint8_t)(((unsigned)row[x]*255U+(levels-1U)/2U)/(levels-1U));
	}
	return 0;
}

static int gui_i18n_font_rasterize(
	const gui_font*font,uint32_t code,gui_font_raster*raster,
	uint8_t*storage,size_t storage_size
){
	FT_GlyphSlot slot;
	FT_Bitmap*bitmap;
	FT_UInt glyph;
	int lock_result,left,top;
	(void)font;
	if(code<0x2e80){
		const gui_font*latin=gui_font_builtin();
		int result=gui_font_rasterize(latin,code,raster,storage,storage_size);
		if(result==0&&latin->advance<GUI_I18N_FONT_WIDTH)
			raster->x+=(int16_t)((GUI_I18N_FONT_WIDTH-latin->advance)/2U);
		return result;
	}
	if(!raster||!storage){errno=EINVAL;return -1;}
	if(storage_size<GUI_I18N_FONT_WIDTH*GUI_I18N_FONT_HEIGHT){errno=ENOSPC;return -1;}
	if(!gui_i18n_freetype_ready){errno=ENODEV;return -1;}
	if((lock_result=pthread_mutex_lock(&gui_i18n_freetype_lock))){errno=lock_result;return -1;}
	if(!(glyph=FT_Get_Char_Index(gui_i18n_freetype_face,code))||
		FT_Load_Glyph(gui_i18n_freetype_face,glyph,FT_LOAD_RENDER|FT_LOAD_TARGET_NORMAL)){
		pthread_mutex_unlock(&gui_i18n_freetype_lock);
		errno=ENOENT;
		return -1;
	}
	slot=gui_i18n_freetype_face->glyph;
	bitmap=&slot->bitmap;
	if(bitmap->pixel_mode!=FT_PIXEL_MODE_GRAY&&bitmap->pixel_mode!=FT_PIXEL_MODE_MONO){
		pthread_mutex_unlock(&gui_i18n_freetype_lock);
		errno=ENOTSUP;
		return -1;
	}
	for(unsigned index=0;index<GUI_I18N_FONT_WIDTH*GUI_I18N_FONT_HEIGHT;index++)storage[index]=0;
	left=((int)GUI_I18N_FONT_WIDTH-(int)(slot->advance.x>>6))/2+slot->bitmap_left;
	top=GUI_I18N_FONT_BASELINE-slot->bitmap_top;
	for(unsigned y=0;y<bitmap->rows;y++){
		unsigned pitch=bitmap->pitch<0?(unsigned)-bitmap->pitch:(unsigned)bitmap->pitch;
		const uint8_t*source=bitmap->buffer+
			(size_t)(bitmap->pitch<0?bitmap->rows-1U-y:y)*pitch;
		for(unsigned x=0;x<bitmap->width;x++){
			int destination_x=left+(int)x,destination_y=top+(int)y;
			if(destination_x<0||destination_y<0||destination_x>=(int)GUI_I18N_FONT_WIDTH||
				destination_y>=(int)GUI_I18N_FONT_HEIGHT)continue;
			storage[(size_t)destination_y*GUI_I18N_FONT_WIDTH+(unsigned)destination_x]=
				gui_i18n_freetype_gray(bitmap,source,x);
		}
	}
	*raster=(gui_font_raster){
		.coverage=storage,
		.stride=GUI_I18N_FONT_WIDTH,
		.width=GUI_I18N_FONT_WIDTH,
		.height=GUI_I18N_FONT_HEIGHT,
	};
	pthread_mutex_unlock(&gui_i18n_freetype_lock);
	return 0;
}

static const gui_font gui_cjk_font={
	.glyph_width=GUI_I18N_FONT_WIDTH,
	.glyph_height=GUI_I18N_FONT_HEIGHT,
	.advance=GUI_I18N_FONT_WIDTH,
	.line_gap=2,
	.rasterize=gui_i18n_font_rasterize,
};

const gui_font*gui_font_i18n(void){
	const char*locale=gui_i18n_get_locale();
	if(locale&&locale[0]=='z'&&locale[1]=='h'){
		int result=pthread_once(&gui_i18n_freetype_once,gui_i18n_freetype_initialize);
		if(result){errno=result;return gui_font_builtin();}
		return gui_i18n_freetype_ready?&gui_cjk_font:gui_font_builtin();
	}
	return gui_font_builtin();
}
