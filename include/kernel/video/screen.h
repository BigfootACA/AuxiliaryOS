//
// Created by bigfoot on 2023/11/1.
//

#ifndef _VIDEO_SCREEN_H
#define _VIDEO_SCREEN_H
#ifdef __cplusplus
extern "C"{
#endif
typedef struct screen screen;

#if defined(HAVE_size_t)&&defined(HAVE_color_format)
struct screen{
	void*buffer;
	size_t buffer_size;
	size_t width;
	size_t height;
	size_t stride;
	color_format format;
	runnable_t*flush;
};
#define HAVE_screen
#endif

extern int screen_clear(screen*scr);
extern int screen_flush(screen*scr);
#if defined(HAVE_bool)
extern bool screen_check(screen*scr);
#endif
#if defined(HAVE_color)
extern int screen_fill_screen(screen*scr,color c);
#endif
#if defined(HAVE_area)
#if defined(HAVE_uint64_t)
extern int screen_move_block(screen*scr,area*src,area*dst);
#if defined(HAVE_color)
extern int screen_fill_block(screen*scr,area*a,color c);
#endif
extern int screen_draw_image(
	screen*scr,point*p,
	color_format fmt,void*img,
	uint64_t w,uint64_t h,
	color_convertor_arg*arg
);
#if defined(HAVE_font)
extern int screen_draw_char(screen*scr,point*p,font*f,uint64_t code);
extern int screen_draw_ascii_nstring(screen*scr,point*p,font*f,const char*str,size_t len);
extern int screen_draw_ascii_string(screen*scr,point*p,font*f,const char*str);
#endif
#endif
#endif
#if defined(HAVE_screen)&&defined(color_format_bytes)&&defined(header_func)&&defined(force_inline)
header_func force_inline void screen_set_default_stride(screen*scr){
	size_t bytes=color_format_bytes(scr->format);
	scr->stride=bytes&&scr->width<=(size_t)-1/bytes?scr->width*bytes:0;
}
#endif

#ifdef __cplusplus
}
#endif
#endif
