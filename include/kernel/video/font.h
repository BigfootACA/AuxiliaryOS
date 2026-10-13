//
// Created by bigfoot on 2023/11/1.
//

#ifndef _VIDEO_FONT_H
#define _VIDEO_FONT_H
#include<stdint.h>
#include<list.h>
#include<kernel/video/color.h>
#ifdef __cplusplus
extern "C"{
#endif
typedef struct font font;
typedef struct font_desc font_desc;
typedef struct font_glyph_cache font_glyph_cache;
typedef enum font_encode font_encode;

enum font_encode{
	ENCODE_UNKNOWN,
	ENCODE_ASCII,
	ENCODE_UTF8,
};

#if defined(HAVE_uint64_t)&&defined(HAVE_size_t)&&defined(HAVE_color_format)
typedef int(*font_get_size_func)(font*font,uint64_t code,uint16_t*w,uint16_t*h);
typedef int(*font_get_bitmap_func)(font*font,uint64_t code,void**bitmap);
struct font_desc{
	const char*id;
	uint8_t width;
	uint8_t height;
	uint16_t encode:16;
	color_format format;
	font_get_size_func get_size;
	uint64_t code_min;
	uint64_t code_max;
	uint64_t code_cnt;
	const void**code_map;
	font_get_bitmap_func get_bitmap;
};
#define HAVE_font_desc
#if defined(HAVE_list)
struct font_glyph_cache{
	list head;
	uint64_t code;
	color_format format;
	uint16_t width;
	uint16_t height;
	size_t size;
	uint8_t bitmap[0];
};
#define HAVE_font_glyph_cache
#endif
struct font{
	const font_desc*font;
	color_convertor_arg render;
	#if defined(HAVE_list)
	list*cache;
	#else
	void*resv0;
	#endif
};
#define HAVE_font
#endif

#if defined(HAVE_uint64_t)&&defined(HAVE_size_t)
extern int font_direct_get_size(font*f,uint64_t code,uint16_t*w,uint16_t*h);
extern int font_direct_get_bitmap(font*f,uint64_t code,void**buffer);
extern int font_cache_invalidate(font*f);
extern int font_load_bitmap(
	font*f,
	uint64_t code,
	uint16_t*w,uint16_t*h,
	color_format fmt,
	void*buffer
);
extern int font_get_bitmap(
	font*f,
	uint64_t code,
	uint16_t*w,uint16_t*h,
	color_format fmt,
	void**buffer
);
extern const font_desc*font_desc_lookup_by_id(const char*id);
extern font*font_new(const font_desc*base);
extern font*font_new_by_id(const char*id);
#endif
#if defined(INITDATA)
#define REGISTER_FONT_DESC(_key) \
	static const font_desc font_desc_##_key;\
	INITDATA(font_desc_##_key,INITDATA_FONT_DESC,&font_desc_##_key);\
	static const font_desc font_desc_##_key=
#endif
#ifdef __cplusplus
}
#endif
#endif
