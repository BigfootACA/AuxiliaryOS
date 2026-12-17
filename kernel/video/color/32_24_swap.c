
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

static int conv_24_swap(color_convertor_ctx*ctx){
	if(unlikely(!ctx||!ctx->conv))RET(EINVAL);
	if(unlikely(color_format_bits(ctx->conv->from)!=24))RET(EINVAL);
	if(unlikely(color_format_bits(ctx->conv->to)!=24))RET(EINVAL);
	uint8_t*src=ctx->src.ptr,*dst=ctx->dest.ptr;
	for(size_t i=0;i<ctx->width*ctx->height;i++){
		dst[0]=src[2];
		dst[1]=src[1];
		dst[2]=src[0];
		dst+=3,src+=3;
	}
	RET(0);
}

REGISTER_COLOR_CONVERTOR(rgb888_to_bgr888){
	.from = FORMAT_RGB888,
	.to = FORMAT_BGR888,
	.priority = UINT64_MAX,
	.func = conv_24_swap,
};

REGISTER_COLOR_CONVERTOR(bgr888_to_rgb888){
	.from = FORMAT_BGR888,
	.to = FORMAT_RGB888,
	.priority = UINT64_MAX,
	.func = conv_24_swap,
};

static int conv_32_swap(color_convertor_ctx*ctx){
	size_t ta=1,tp=0,fa=1,fp=0;
	bool set_alpha = false;
	uint8_t alpha = 0;
	if(unlikely(!ctx||!ctx->conv))RET(EINVAL);
	if(unlikely(color_format_bits(ctx->conv->from)!=32))RET(EINVAL);
	if(unlikely(color_format_bits(ctx->conv->to)!=32))RET(EINVAL);
	uint8_t*src=ctx->src.ptr,*dst=ctx->dest.ptr;
	if(ctx->conv->to==FORMAT_BGRA8888)ta=0,tp=3;
	if(ctx->conv->to==FORMAT_RGBA8888)ta=0,tp=3;
	if(ctx->conv->from==FORMAT_BGRA8888)fa=0,fp=3;
	if(ctx->conv->from==FORMAT_RGBA8888)fa=0,fp=3;
	if (ctx->arg && ctx->arg->add_alpha)
		set_alpha = true, alpha = ctx->arg->alpha;
	for(size_t i=0;i<ctx->width*ctx->height;i++){
		uint8_t c0 = src[fa + 2], c1 = src[fa + 1], c2 = src[fa + 0];
		uint8_t ca = set_alpha ? alpha : src[fp];
		dst[ta + 0] = c0;
		dst[ta + 1] = c1;
		dst[ta + 2] = c2;
		dst[tp] = ca;
		dst+=4,src+=4;
	}
	RET(0);
}

REGISTER_COLOR_CONVERTOR(argb8888_to_abgr8888){
	.from = FORMAT_ARGB8888,
	.to = FORMAT_ABGR8888,
	.priority = UINT64_MAX,
	.func = conv_32_swap,
};

REGISTER_COLOR_CONVERTOR(abgr8888_to_argb8888){
	.from = FORMAT_ABGR8888,
	.to = FORMAT_ARGB8888,
	.priority = UINT64_MAX,
	.func = conv_32_swap,
};

REGISTER_COLOR_CONVERTOR(rgba8888_to_bgra8888){
	.from = FORMAT_RGBA8888,
	.to = FORMAT_BGRA8888,
	.priority = UINT64_MAX,
	.func = conv_32_swap,
};

REGISTER_COLOR_CONVERTOR(bgra8888_to_rgba8888){
	.from = FORMAT_BGRA8888,
	.to = FORMAT_RGBA8888,
	.priority = UINT64_MAX,
	.func = conv_32_swap,
};

REGISTER_COLOR_CONVERTOR(argb8888_to_bgra8888){
	.from = FORMAT_ARGB8888,
	.to = FORMAT_BGRA8888,
	.priority = UINT64_MAX,
	.func = conv_32_swap,
};

REGISTER_COLOR_CONVERTOR(rgba8888_to_abgr8888){
	.from = FORMAT_RGBA8888,
	.to = FORMAT_ABGR8888,
	.priority = UINT64_MAX,
	.func = conv_32_swap,
};
