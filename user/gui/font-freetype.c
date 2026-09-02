/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"font-private.h"
#include<errno.h>
#include<limits.h>
#include<pthread.h>
#include<string.h>
#include<ft2build.h>
#include FT_FREETYPE_H

#define GUI_FREETYPE_PIXEL_SIZE 14U
#define GUI_FREETYPE_CELL_WIDTH 8U
#define GUI_FREETYPE_CELL_HEIGHT 16U
#define GUI_FREETYPE_BASELINE 13
#define GUI_FREETYPE_CACHE_SLOTS 256U

typedef struct gui_freetype_cache_entry{
	uint32_t code;
	size_t size;
	size_t stride;
	uint16_t width;
	uint16_t height;
	int16_t x;
	int16_t y;
	uint8_t coverage[GUI_FONT_RASTER_CAPACITY];
	bool valid;
}gui_freetype_cache_entry;

static FT_Library gui_freetype_library;
static FT_Face gui_freetype_face;
static pthread_once_t gui_freetype_once=PTHREAD_ONCE_INIT;
static pthread_mutex_t gui_freetype_lock=PTHREAD_MUTEX_INITIALIZER;
static gui_freetype_cache_entry gui_freetype_cache[GUI_FREETYPE_CACHE_SLOTS];
static bool gui_freetype_ready;

static void gui_freetype_initialize(void){
	if(!aux_gui_font_liberation_mono_ttf_size||
		aux_gui_font_liberation_mono_ttf_size>LONG_MAX)return;
	if(FT_Init_FreeType(&gui_freetype_library))return;
	if(FT_New_Memory_Face(
		gui_freetype_library,aux_gui_font_liberation_mono_ttf,
		(FT_Long)aux_gui_font_liberation_mono_ttf_size,0,&gui_freetype_face
	))goto fail_library;
	if(!FT_IS_FIXED_WIDTH(gui_freetype_face)||
		FT_Set_Pixel_Sizes(gui_freetype_face,0,GUI_FREETYPE_PIXEL_SIZE))goto fail_face;
	gui_freetype_ready=true;
	return;

fail_face:
	FT_Done_Face(gui_freetype_face);
	gui_freetype_face=NULL;
fail_library:
	FT_Done_FreeType(gui_freetype_library);
	gui_freetype_library=NULL;
}

static uint8_t gui_freetype_gray(const FT_Bitmap*bitmap,const uint8_t*row,unsigned x){
	if(bitmap->pixel_mode==FT_PIXEL_MODE_MONO)
		return(row[x/8U]&(0x80U>>(x&7U)))?255:0;
	if(bitmap->pixel_mode==FT_PIXEL_MODE_GRAY){
		unsigned levels=bitmap->num_grays;
		if(levels<=1)return row[x]?255:0;
		return(uint8_t)(((unsigned)row[x]*255U+(levels-1U)/2U)/(levels-1U));
	}
	return 0;
}

static int gui_freetype_cache_copy(
	uint32_t code,gui_font_raster*raster,uint8_t*storage,size_t storage_size
){
	gui_freetype_cache_entry*entry=
		&gui_freetype_cache[code%GUI_FREETYPE_CACHE_SLOTS];
	if(!entry->valid||entry->code!=code)return 0;
	if(entry->size>storage_size){errno=ENOSPC;return -1;}
	memcpy(storage,entry->coverage,entry->size);
	*raster=(gui_font_raster){
		.coverage=storage,
		.stride=entry->stride,
		.width=entry->width,
		.height=entry->height,
		.x=entry->x,
		.y=entry->y,
	};
	return 1;
}

static void gui_freetype_cache_store(
	uint32_t code,const gui_font_raster*raster,const uint8_t*storage,size_t size
){
	gui_freetype_cache_entry*entry=
		&gui_freetype_cache[code%GUI_FREETYPE_CACHE_SLOTS];
	if(size>sizeof(entry->coverage))return;
	entry->valid=false;
	entry->code=code,entry->size=size,entry->stride=raster->stride;
	entry->width=raster->width,entry->height=raster->height;
	entry->x=raster->x,entry->y=raster->y;
	memcpy(entry->coverage,storage,size);
	entry->valid=true;
}

static int gui_freetype_rasterize(
	const gui_font*font,uint32_t code,gui_font_raster*raster,
	uint8_t*storage,size_t storage_size
){
	FT_GlyphSlot slot;
	FT_Bitmap*bitmap;
	size_t required;
	int cache_result,lock_result;
	(void)font;
	if(!gui_freetype_ready){errno=ENODEV;return -1;}
	if((lock_result=pthread_mutex_lock(&gui_freetype_lock))){errno=lock_result;return -1;}
	cache_result=gui_freetype_cache_copy(code,raster,storage,storage_size);
	if(cache_result){
		pthread_mutex_unlock(&gui_freetype_lock);
		return cache_result<0?-1:0;
	}
	if(FT_Load_Glyph(
		gui_freetype_face,FT_Get_Char_Index(gui_freetype_face,code),
		FT_LOAD_RENDER|FT_LOAD_TARGET_NORMAL
	)){
		pthread_mutex_unlock(&gui_freetype_lock);
		errno=EIO;
		return -1;
	}
	slot=gui_freetype_face->glyph;
	bitmap=&slot->bitmap;
	if(bitmap->pixel_mode!=FT_PIXEL_MODE_GRAY&&bitmap->pixel_mode!=FT_PIXEL_MODE_MONO){
		pthread_mutex_unlock(&gui_freetype_lock);
		errno=ENOTSUP;
		return -1;
	}
	required=(size_t)bitmap->width*bitmap->rows;
	if(required>storage_size){
		pthread_mutex_unlock(&gui_freetype_lock);
		errno=ENOSPC;
		return -1;
	}
	for(unsigned y=0;y<bitmap->rows;y++){
		unsigned pitch=bitmap->pitch<0?(unsigned)-bitmap->pitch:(unsigned)bitmap->pitch;
		const uint8_t*source=bitmap->buffer+
			(size_t)(bitmap->pitch<0?bitmap->rows-1U-y:y)*pitch;
		for(unsigned x=0;x<bitmap->width;x++)
			storage[(size_t)y*bitmap->width+x]=gui_freetype_gray(bitmap,source,x);
	}
	*raster=(gui_font_raster){
		.coverage=storage,
		.stride=bitmap->width,
		.width=(uint16_t)bitmap->width,
		.height=(uint16_t)bitmap->rows,
		.x=(int16_t)(((int)GUI_FREETYPE_CELL_WIDTH-(int)(slot->advance.x>>6))/2+slot->bitmap_left),
		.y=(int16_t)(GUI_FREETYPE_BASELINE-slot->bitmap_top),
	};
	gui_freetype_cache_store(code,raster,storage,required);
	pthread_mutex_unlock(&gui_freetype_lock);
	return 0;
}

static const gui_font gui_freetype_font={
	.glyph_width=GUI_FREETYPE_CELL_WIDTH,
	.glyph_height=GUI_FREETYPE_CELL_HEIGHT,
	.advance=GUI_FREETYPE_CELL_WIDTH,
	.line_gap=2,
	.rasterize=gui_freetype_rasterize,
};

const gui_font*gui_font_freetype(void){
	int result=pthread_once(&gui_freetype_once,gui_freetype_initialize);
	if(result){errno=result;return NULL;}
	return gui_freetype_ready?&gui_freetype_font:NULL;
}
