//
// Created by bigfoot on 2023/11/1.
//

#ifndef _VIDEO_SCREEN_H
#define _VIDEO_SCREEN_H
#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/spinlock.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#ifdef __cplusplus
extern "C"{
#endif

typedef struct device device;
typedef struct screen screen;
typedef struct screen_info screen_info;
typedef int(*screen_flush_fn)(screen*scr,const area*dirty);
typedef void(*screen_release_fn)(screen*scr);
typedef void(*screen_flush_complete_fn)(screen*scr,int result);
typedef void(*screen_idle_fn)(screen*scr);
typedef int(*screen_prepare_cpu_fn)(screen*scr);

struct screen_info{
	size_t buffer_size;
	size_t width;
	size_t height;
	size_t stride;
	color_format format;
	uint64_t generation;
	uint64_t frame;
};

struct screen{
	/* State below is protected by lock once spinlocks are enabled. */
	spinlock lock;
	void*buffer;
	size_t buffer_size;
	size_t width;
	size_t height;
	size_t stride;
	color_format format;
	area dirty;
	uint64_t generation;
	uint64_t frame;
	device*owner;
	screen_flush_fn flush;
	screen_release_fn release;
	screen_flush_complete_fn flush_complete;
	/* Told whenever changing or flushing ends, so what a refusal waited on is never missed. */
	screen_idle_fn idle;
	screen_prepare_cpu_fn prepare_cpu;
	bool dirty_valid;
	/* Written by screen_set_changing_locked() and screen_set_flushing_locked(), which tell idle when they end. */
	bool changing;
	bool flushing;
	bool flush_nonblocking;
};
#define HAVE_screen

extern int screen_required_size(
	size_t width,size_t height,size_t stride,
	color_format format,size_t*required
);
extern int screen_init(
	screen*scr,void*buffer,size_t buffer_size,
	size_t width,size_t height,size_t stride,color_format format
);
extern int screen_clear(screen*scr);
extern int screen_flush(screen*scr);
extern int screen_try_flush(screen*scr);
extern int screen_refresh(screen*scr,const area*dirty);
extern int screen_refresh_replace(screen*scr,const area*dirty);
extern int screen_mark_dirty(screen*scr,const area*dirty);
extern bool screen_get_dirty(screen*scr,area*dirty);
extern int screen_get_info(screen*scr,screen_info*info);
extern bool screen_check(screen*scr);
extern bool screen_check_locked(const screen*scr);
extern int screen_mark_dirty_locked(screen*scr,const area*dirty);
extern int screen_prepare_cpu_locked(screen*scr);
/* The only writers of changing and flushing; scr->lock held. Ending either tells scr->idle. */
extern void screen_set_changing_locked(screen*scr,bool changing);
extern void screen_set_flushing_locked(screen*scr,bool flushing);

extern int screen_fill_screen(screen*scr,color c);
extern int screen_move_block(screen*scr,area*src,area*dst);
extern int screen_fill_block(screen*scr,area*a,color c);
extern int screen_draw_image(
	screen*scr,point*p,
	color_format fmt,void*img,
	uint64_t w,uint64_t h,
	color_convertor_arg*arg
);
extern int screen_draw_image_locked(
	screen*scr,const point*p,
	color_format fmt,const void*img,
	uint64_t w,uint64_t h,
	color_convertor_arg*arg
);

#if defined(HAVE_font)
extern int screen_draw_char(screen*scr,point*p,font*f,uint64_t code);
extern int screen_draw_ascii_nstring(screen*scr,point*p,font*f,const char*str,size_t len);
extern int screen_draw_ascii_string(screen*scr,point*p,font*f,const char*str);
#endif

#ifdef __cplusplus
}
#endif
#endif
