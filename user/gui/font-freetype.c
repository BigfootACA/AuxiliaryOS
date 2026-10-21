/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"font-private.h"
#include<gui/shell-prefs.h>
#include<errno.h>
#include<limits.h>
#include<pthread.h>
#include<stdlib.h>
#include<string.h>
#include<ft2build.h>
#include FT_FREETYPE_H

/* Sizes at SHELL_PREFS_DPI_DEFAULT; gui_font_set_dpi() scales them. */
#define GUI_FREETYPE_PIXEL_SIZE 14U
#define GUI_FREETYPE_CELL_WIDTH 8U
#define GUI_FREETYPE_CELL_HEIGHT 16U
#define GUI_FREETYPE_BASELINE 13
#define GUI_FREETYPE_LINE_GAP 2U
#define GUI_FREETYPE_UI_PIXEL_SIZE 15U
#define GUI_FREETYPE_UI_CELL_HEIGHT 18U
#define GUI_FREETYPE_UI_BASELINE 14
#define GUI_FREETYPE_UI_LINE_GAP 3U
#define GUI_FREETYPE_CACHE_SLOTS 256U

typedef struct gui_freetype_cache_entry{
	uint32_t code;
	size_t size;
	size_t stride;
	uint16_t width;
	uint16_t height;
	uint16_t advance;
	int16_t x;
	int16_t y;
	uint8_t*coverage;
	size_t capacity;
	bool valid;
}gui_freetype_cache_entry;

/*
 * One entry per embedded face. The fixed-width face keeps text aligned in
 * columns; the proportional one is what window chrome should be drawn with.
 * Both are sized for one density, and the font each one backs follows it.
 */
typedef struct gui_freetype_source{
	const uint8_t*data;
	const size_t*size;
	gui_font*font;
	unsigned base_pixel_size;
	unsigned base_cell_width;
	unsigned base_cell_height;
	unsigned base_line_gap;
	int base_baseline;
	unsigned cell_width;
	int baseline;
	uint32_t dpi;
	bool require_fixed;
	FT_Library library;
	FT_Face face;
	pthread_mutex_t lock;
	gui_freetype_cache_entry cache[GUI_FREETYPE_CACHE_SLOTS];
	bool ready;
}gui_freetype_source;

static int gui_freetype_rasterize(
	const gui_font*font,uint32_t code,gui_font_raster*raster,
	uint8_t*storage,size_t storage_size
);
static int gui_freetype_ui_rasterize(
	const gui_font*font,uint32_t code,gui_font_raster*raster,
	uint8_t*storage,size_t storage_size
);
static int gui_freetype_ui_advance(
	const gui_font*font,uint32_t code,uint16_t*advance
);

static gui_font gui_freetype_font={
	.glyph_width=GUI_FREETYPE_CELL_WIDTH,
	.glyph_height=GUI_FREETYPE_CELL_HEIGHT,
	.advance=GUI_FREETYPE_CELL_WIDTH,
	.line_gap=GUI_FREETYPE_LINE_GAP,
	.rasterize=gui_freetype_rasterize,
};

static gui_font gui_freetype_ui_font={
	.glyph_width=GUI_FREETYPE_UI_PIXEL_SIZE,
	.glyph_height=GUI_FREETYPE_UI_CELL_HEIGHT,
	.advance=GUI_FREETYPE_UI_PIXEL_SIZE/2U,
	.line_gap=GUI_FREETYPE_UI_LINE_GAP,
	.proportional=true,
	.rasterize=gui_freetype_ui_rasterize,
	.advance_of=gui_freetype_ui_advance,
};

static gui_freetype_source gui_freetype_mono={
	.data=aux_gui_font_liberation_mono_ttf,
	.size=&aux_gui_font_liberation_mono_ttf_size,
	.font=&gui_freetype_font,
	.base_pixel_size=GUI_FREETYPE_PIXEL_SIZE,
	.base_cell_width=GUI_FREETYPE_CELL_WIDTH,
	.base_cell_height=GUI_FREETYPE_CELL_HEIGHT,
	.base_line_gap=GUI_FREETYPE_LINE_GAP,
	.base_baseline=GUI_FREETYPE_BASELINE,
	.require_fixed=true,
	.lock=PTHREAD_MUTEX_INITIALIZER,
};

static gui_freetype_source gui_freetype_ui={
	.data=aux_gui_font_liberation_sans_ttf,
	.size=&aux_gui_font_liberation_sans_ttf_size,
	.font=&gui_freetype_ui_font,
	.base_pixel_size=GUI_FREETYPE_UI_PIXEL_SIZE,
	.base_cell_width=0,
	.base_cell_height=GUI_FREETYPE_UI_CELL_HEIGHT,
	.base_line_gap=GUI_FREETYPE_UI_LINE_GAP,
	.base_baseline=GUI_FREETYPE_UI_BASELINE,
	.lock=PTHREAD_MUTEX_INITIALIZER,
};

static pthread_once_t gui_freetype_mono_once=PTHREAD_ONCE_INIT;
static pthread_once_t gui_freetype_ui_once=PTHREAD_ONCE_INIT;
static uint32_t gui_freetype_dpi=SHELL_PREFS_DPI_DEFAULT;

/* Sizes the face and the font it backs for dpi; the caller holds the lock. */
static int gui_freetype_source_size(gui_freetype_source*source,uint32_t dpi){
	gui_font*font=source->font;
	uint32_t pixel=shell_prefs_scale(source->base_pixel_size,dpi);
	uint32_t height=shell_prefs_scale(source->base_cell_height,dpi);
	uint32_t width=0;
	if(FT_Set_Pixel_Sizes(source->face,0,pixel))return -1;
	/* A fixed-width cell is the face's own advance, so columns stay aligned. */
	if(source->base_cell_width){
		width=(uint32_t)((source->face->size->metrics.max_advance+63)>>6);
		if(!width)width=shell_prefs_scale(source->base_cell_width,dpi);
	}
	if(pixel>UINT8_MAX||height>UINT8_MAX||width>UINT8_MAX){errno=ERANGE;return -1;}
	for(unsigned slot=0;slot<GUI_FREETYPE_CACHE_SLOTS;slot++)
		source->cache[slot].valid=false;
	source->cell_width=width;
	source->baseline=(int)shell_prefs_scale((uint32_t)source->base_baseline,dpi);
	source->dpi=dpi;
	font->glyph_width=(uint8_t)(width?width:pixel);
	font->glyph_height=(uint8_t)height;
	font->advance=(uint8_t)(width?width:pixel/2U);
	font->line_gap=(uint8_t)shell_prefs_scale(source->base_line_gap,dpi);
	return 0;
}

static void gui_freetype_source_open(gui_freetype_source*source){
	if(!source->data||!*source->size||*source->size>LONG_MAX)return;
	if(pthread_mutex_lock(&source->lock))return;
	if(FT_Init_FreeType(&source->library))goto out;
	if(FT_New_Memory_Face(
		source->library,source->data,(FT_Long)*source->size,0,&source->face
	))goto fail_library;
	if((source->require_fixed&&!FT_IS_FIXED_WIDTH(source->face))||
		gui_freetype_source_size(source,__atomic_load_n(&gui_freetype_dpi,__ATOMIC_ACQUIRE)))goto fail_face;
	source->ready=true;
	goto out;

fail_face:
	FT_Done_Face(source->face);
	source->face=NULL;
fail_library:
	FT_Done_FreeType(source->library);
	source->library=NULL;
out:
	pthread_mutex_unlock(&source->lock);
}

static void gui_freetype_mono_initialize(void){
	gui_freetype_source_open(&gui_freetype_mono);
}

static void gui_freetype_ui_initialize(void){
	gui_freetype_source_open(&gui_freetype_ui);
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

static gui_freetype_cache_entry*gui_freetype_slot(
	gui_freetype_source*source,uint32_t code
){
	return &source->cache[code%GUI_FREETYPE_CACHE_SLOTS];
}

static int gui_freetype_cache_copy(
	gui_freetype_source*source,uint32_t code,gui_font_raster*raster,
	uint8_t*storage,size_t storage_size
){
	gui_freetype_cache_entry*entry=gui_freetype_slot(source,code);
	if(!entry->valid||entry->code!=code)return 0;
	if(entry->size>storage_size){errno=ENOSPC;return -1;}
	if(entry->size)memcpy(storage,entry->coverage,entry->size);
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
	gui_freetype_source*source,uint32_t code,const gui_font_raster*raster,
	const uint8_t*storage,size_t size,uint16_t advance
){
	gui_freetype_cache_entry*entry=gui_freetype_slot(source,code);
	entry->valid=false;
	if(size>entry->capacity){
		uint8_t*coverage=realloc(entry->coverage,size);
		if(!coverage)return;
		entry->coverage=coverage,entry->capacity=size;
	}
	entry->code=code,entry->size=size,entry->stride=raster->stride;
	entry->width=raster->width,entry->height=raster->height;
	entry->x=raster->x,entry->y=raster->y,entry->advance=advance;
	if(size)memcpy(entry->coverage,storage,size);
	entry->valid=true;
}

static int gui_freetype_render(
	gui_freetype_source*source,uint32_t code,gui_font_raster*raster,
	uint8_t*storage,size_t storage_size
){
	FT_GlyphSlot slot;
	FT_Bitmap*bitmap;
	size_t required;
	uint16_t advance;
	int cache_result,lock_result;
	if(!source->ready){errno=ENODEV;return -1;}
	if((lock_result=pthread_mutex_lock(&source->lock))){errno=lock_result;return -1;}
	cache_result=gui_freetype_cache_copy(source,code,raster,storage,storage_size);
	if(cache_result){
		pthread_mutex_unlock(&source->lock);
		return cache_result<0?-1:0;
	}
	if(FT_Load_Glyph(
		source->face,FT_Get_Char_Index(source->face,code),
		FT_LOAD_RENDER|FT_LOAD_TARGET_NORMAL
	)){
		pthread_mutex_unlock(&source->lock);
		errno=EIO;
		return -1;
	}
	slot=source->face->glyph;
	bitmap=&slot->bitmap;
	if(bitmap->pixel_mode!=FT_PIXEL_MODE_GRAY&&bitmap->pixel_mode!=FT_PIXEL_MODE_MONO){
		pthread_mutex_unlock(&source->lock);
		errno=ENOTSUP;
		return -1;
	}
	required=(size_t)bitmap->width*bitmap->rows;
	if(required>storage_size){
		pthread_mutex_unlock(&source->lock);
		errno=ENOSPC;
		return -1;
	}
	for(unsigned y=0;y<bitmap->rows;y++){
		unsigned pitch=bitmap->pitch<0?(unsigned)-bitmap->pitch:(unsigned)bitmap->pitch;
		const uint8_t*origin=bitmap->buffer+
			(size_t)(bitmap->pitch<0?bitmap->rows-1U-y:y)*pitch;
		for(unsigned x=0;x<bitmap->width;x++)
			storage[(size_t)y*bitmap->width+x]=gui_freetype_gray(bitmap,origin,x);
	}
	advance=(uint16_t)((slot->advance.x+63)>>6);
	*raster=(gui_font_raster){
		.coverage=storage,
		.stride=bitmap->width,
		.width=(uint16_t)bitmap->width,
		.height=(uint16_t)bitmap->rows,
		.x=(int16_t)(source->cell_width?
			((int)source->cell_width-(int)(slot->advance.x>>6))/2+slot->bitmap_left:
			slot->bitmap_left),
		.y=(int16_t)(source->baseline-slot->bitmap_top),
	};
	gui_freetype_cache_store(source,code,raster,storage,required,advance);
	pthread_mutex_unlock(&source->lock);
	return 0;
}

static int gui_freetype_source_advance(
	gui_freetype_source*source,uint32_t code,uint16_t*advance
){
	uint8_t*storage;
	gui_font_raster raster;
	gui_freetype_cache_entry*entry;
	int lock_result,render_result;
	if(!source->ready||!advance){errno=source->ready?EINVAL:ENODEV;return -1;}
	if((lock_result=pthread_mutex_lock(&source->lock))){errno=lock_result;return -1;}
	entry=gui_freetype_slot(source,code);
	if(entry->valid&&entry->code==code){
		*advance=entry->advance;
		pthread_mutex_unlock(&source->lock);
		return 0;
	}
	pthread_mutex_unlock(&source->lock);
	/* Rendering populates the cache; read the advance back from it. */
	if(!(storage=malloc(GUI_FONT_RASTER_CAPACITY)))return -1;
	render_result=gui_freetype_render(source,code,&raster,storage,GUI_FONT_RASTER_CAPACITY);
	free(storage);
	if(render_result<0)return -1;
	if((lock_result=pthread_mutex_lock(&source->lock))){errno=lock_result;return -1;}
	entry=gui_freetype_slot(source,code);
	*advance=entry->valid&&entry->code==code?entry->advance:0;
	pthread_mutex_unlock(&source->lock);
	return 0;
}

static int gui_freetype_rasterize(
	const gui_font*font,uint32_t code,gui_font_raster*raster,
	uint8_t*storage,size_t storage_size
){
	(void)font;
	return gui_freetype_render(&gui_freetype_mono,code,raster,storage,storage_size);
}

static int gui_freetype_ui_rasterize(
	const gui_font*font,uint32_t code,gui_font_raster*raster,
	uint8_t*storage,size_t storage_size
){
	(void)font;
	return gui_freetype_render(&gui_freetype_ui,code,raster,storage,storage_size);
}

static int gui_freetype_ui_advance(
	const gui_font*font,uint32_t code,uint16_t*advance
){
	(void)font;
	return gui_freetype_source_advance(&gui_freetype_ui,code,advance);
}

const gui_font*gui_font_freetype(void){
	int result=pthread_once(&gui_freetype_mono_once,gui_freetype_mono_initialize);
	if(result){errno=result;return NULL;}
	return gui_freetype_mono.ready?&gui_freetype_font:NULL;
}

const gui_font*gui_font_ui(void){
	int result=pthread_once(&gui_freetype_ui_once,gui_freetype_ui_initialize);
	if(result){errno=result;return gui_font_builtin();}
	return gui_freetype_ui.ready?&gui_freetype_ui_font:gui_font_builtin();
}

void gui_font_set_dpi(uint32_t dpi){
	gui_freetype_source*sources[]={&gui_freetype_mono,&gui_freetype_ui};
	if(!dpi)dpi=SHELL_PREFS_DPI_DEFAULT;
	__atomic_store_n(&gui_freetype_dpi,dpi,__ATOMIC_RELEASE);
	/* A face not opened yet picks the density up when it opens. */
	for(size_t index=0;index<sizeof(sources)/sizeof(sources[0]);index++){
		gui_freetype_source*source=sources[index];
		if(pthread_mutex_lock(&source->lock))continue;
		if(source->ready&&source->dpi!=dpi)(void)gui_freetype_source_size(source,dpi);
		pthread_mutex_unlock(&source->lock);
	}
}
