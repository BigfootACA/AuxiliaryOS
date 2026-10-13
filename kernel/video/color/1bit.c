
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<value.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/video/color.h>
#include "kernel/core/driver.h"

static int conv_1bit_to_rgb(color_convertor_ctx*ctx){
	int r;
	size_t to,ts;
	bool keep_bg=false;
	color fg=color_white,bg=color_black;
	char px_fg[128],px_bg[128];
	if(unlikely(!ctx||!ctx->conv))RET(EINVAL);
	if(unlikely(color_format_bits(ctx->conv->from)!=1))RET(EINVAL);
	to=color_format_bits(ctx->conv->to),ts=to/8;
	if(unlikely(to!=32&&to!=24))RET(EINVAL);
	if(unlikely(ts>sizeof(px_fg)))RET(ENOMEM);
	if(unlikely(ts>sizeof(px_bg)))RET(ENOMEM);
	uint8_t*src=ctx->src.ptr,*dst=ctx->dest.ptr;
	if(ctx->arg){
		keep_bg=ctx->arg->keep_background;
		fg=ctx->arg->foreground;
		bg=ctx->arg->background;
	}
	r=color_gen_pixel(ctx->conv->to,fg,px_fg);
	if(unlikely(r!=0))return r;
	r=color_gen_pixel(ctx->conv->to,bg,px_bg);
	if(unlikely(r!=0))return r;
	for(size_t i=0;i<ctx->width*ctx->height;i++){
		size_t offset=(i%8),shift=7-offset;
		if(i!=0&&offset==0)src++;
		bool pixel=(((*src)>>shift)&1);
		if(pixel||!keep_bg)memcpy(
			dst,pixel?px_fg:px_bg,ts
		);
		dst+=ts;
	}
	RET(0);
}

REGISTER_COLOR_CONVERTOR(1bit_to_rgb888){
	.from = FORMAT_1BIT,
	.to = FORMAT_RGB888,
	.priority = UINT64_MAX,
	.func = conv_1bit_to_rgb,
};

REGISTER_COLOR_CONVERTOR(1bit_to_bgr888){
	.from = FORMAT_1BIT,
	.to = FORMAT_BGR888,
	.priority = UINT64_MAX,
	.func = conv_1bit_to_rgb,
};

REGISTER_COLOR_CONVERTOR(1bit_to_argb8888){
	.from = FORMAT_1BIT,
	.to = FORMAT_ARGB8888,
	.priority = UINT64_MAX,
	.func = conv_1bit_to_rgb,
};

REGISTER_COLOR_CONVERTOR(1bit_to_abgr8888){
	.from = FORMAT_1BIT,
	.to = FORMAT_ABGR8888,
	.priority = UINT64_MAX,
	.func = conv_1bit_to_rgb,
};

REGISTER_COLOR_CONVERTOR(1bit_to_rgba8888){
	.from = FORMAT_1BIT,
	.to = FORMAT_RGBA8888,
	.priority = UINT64_MAX,
	.func = conv_1bit_to_rgb,
};

REGISTER_COLOR_CONVERTOR(1bit_to_bgra8888){
	.from = FORMAT_1BIT,
	.to = FORMAT_BGRA8888,
	.priority = UINT64_MAX,
	.func = conv_1bit_to_rgb,
};
