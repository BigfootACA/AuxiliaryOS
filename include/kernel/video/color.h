//
// Created by bigfoot on 2023/11/1.
//

#ifndef _VIDEO_COLOR_H
#define _VIDEO_COLOR_H
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<sys/color.h>
#ifdef __cplusplus
extern "C"{
#endif

typedef union color color;
typedef union color pixel;
typedef struct color_convertor color_convertor;
typedef struct color_convertor_ctx color_convertor_ctx;
typedef struct color_convertor_arg color_convertor_arg;
typedef int(*color_convertor_func)(color_convertor_ctx*ctx);

#if defined(HAVE_uint8_t)&&defined(HAVE_uint32_t)
union color{
	struct{
		uint8_t alpha;
		uint8_t red;
		uint8_t green;
		uint8_t blue;
	};
	uint32_t value;
};
#define HAVE_color
#endif

#if defined(HAVE_color_format)&&defined(HAVE_uint64_t)&&defined(HAVE_bool)
typedef bool(*color_convertor_accept)(
	color_convertor*conv,
	color_format from,
	color_format to
);
#define COLOR_CONVERTOR_FLAG_HW (1U << 0)
#define COLOR_CONVERTOR_FLAG_SIMD (1U << 1)
#define COLOR_CONVERTOR_FLAG_SCALAR (1U << 2)
#define COLOR_CONVERTOR_FLAG_DIRECT (1U << 3)
#define COLOR_CONVERTOR_FLAG_BENCH (1U << 4)

#define COLOR_CONVERTOR_PRIO_DIRECT 0x1000ULL
#define COLOR_CONVERTOR_PRIO_SVE2 0x2000ULL
#define COLOR_CONVERTOR_PRIO_AVX2 0x2200ULL
#define COLOR_CONVERTOR_PRIO_SVE 0x2400ULL
#define COLOR_CONVERTOR_PRIO_SSSE3 0x2600ULL
#define COLOR_CONVERTOR_PRIO_NEON 0x2800ULL
#define COLOR_CONVERTOR_PRIO_SSE2 0x2a00ULL
#define COLOR_CONVERTOR_PRIO_GFX2D 0x3000ULL
#define COLOR_CONVERTOR_PRIO_SCALAR 0x8000ULL

struct color_convertor{
	const char *name;
	color_format from;
	color_format to;
	color_convertor_accept is_accept;
	uint64_t priority;
	uint32_t flags;
	color_convertor_func func;
};
#define HAVE_color_convertor
#endif

#if defined(HAVE_value_collection_ptr)&&defined(HAVE_size_t)
struct color_convertor_ctx{
	color_format from;
	color_format to;
	color_convertor*conv;
	size_t width;
	size_t height;
	value_collection_ptr src;
	value_collection_ptr dest;
	color_convertor_arg*arg;
};
#define HAVE_color_convertor_ctx
#endif

#if \
	defined(HAVE_bool)&&\
	defined(HAVE_uint8_t)&&\
	defined(HAVE_color)&&\
	defined(HAVE_size_t)
struct color_convertor_arg{
	bool add_alpha;
	uint8_t alpha;
	bool keep_background;
	color background;
	color foreground;
};
#define HAVE_color_convertor_arg
#endif

extern int color_gen_pixel(color_format fmt,color color,void*buffer);
extern void color_convertor_init(void);
extern void color_convertor_reset(void);
extern int color_convertor_register(color_convertor*conv);
extern int color_convertor_set_priority(const color_convertor *conv,
					uint64_t priority);
extern int color_convertor_get_priority(const color_convertor *conv,
					uint64_t *priority);
extern size_t color_convertor_list(color_convertor **out, uint64_t *priorities,
				   size_t max_count);
extern color_convertor*color_convertor_get(color_format from_fmt,color_format to_fmt);
extern color_convertor*color_convertor_create_middle_by(
	color_format from,
	color_format to,
	color_format middle
);
extern color_convertor*color_convertor_create_middle(color_convertor*from,color_convertor*to,color_format middle);
extern int color_convertor_call_direct(color_convertor *conv, size_t w,
				       size_t h, color_format from_fmt,
				       const void *from_buff,
				       color_format to_fmt, void *to_buff,
				       color_convertor_arg *arg);
extern int color_convertor_call(
	color_convertor*conv,
	size_t w,size_t h,
	color_format from_fmt,
	const void*from_buff,
	color_format to_fmt,
	void*to_buff,
	color_convertor_arg*arg
);
extern int color_convert(
	size_t w,size_t h,
	color_format from_fmt,
	const void*from_buff,
	color_format to_fmt,
	void*to_buff,
	color_convertor_arg*arg
);
extern int color_convert_reference(size_t w, size_t h, color_format from_fmt,
				   const void *from_buff, color_format to_fmt,
				   void *to_buff, color_convertor_arg *arg);
extern void color_convertor_schedule_benchmark(void);
extern int color_convertor_benchmark_now(void);

extern size_t color_format_bits(color_format format);
extern bool color_image_size(
	color_format format,size_t width,size_t height,size_t*size
);
#define color_format_bytes(format) (color_format_bits(format)/8)

#if defined(HAVE_color)&&defined(HAVE_uint8_t)&&defined(header_func)&&defined(force_inline)
header_func force_inline color color_gen_argb(uint8_t a,uint8_t r,uint8_t g,uint8_t b){
	return (color){.alpha=a,.red=r,.green=g,.blue=b};
}
header_func force_inline color color_gen_rgb(uint8_t r,uint8_t g,uint8_t b){
	return color_gen_argb(0,r,g,b);
}
header_func force_inline color color_reverse(color c){
	c.value=~c.value;
	return c;
}
#endif

#define color_white  color_gen_rgb(0xFF,0xFF,0xFF)
#define color_black  color_gen_rgb(0x00,0x00,0x00)
#define color_red    color_gen_rgb(0xFF,0x00,0x00)
#define color_green  color_gen_rgb(0x00,0xFF,0x00)
#define color_blue   color_gen_rgb(0x00,0x00,0xFF)
#define color_yellow color_gen_rgb(0xFF,0xFF,0x00)
#define color_purple color_gen_rgb(0xFF,0x00,0xFF)
#define color_grey   color_gen_rgb(0xA0,0xA0,0xA0)

#if defined(INITDATA)
#define REGISTER_COLOR_CONVERTOR(_key) \
	static const color_convertor color_convertor_##_key;\
	INITDATA(color_convertor_##_key,INITDATA_COLOR_CONVERTOR,&color_convertor_##_key);\
	static const color_convertor color_convertor_##_key=
#endif
#ifdef __cplusplus
}
#endif
#endif
