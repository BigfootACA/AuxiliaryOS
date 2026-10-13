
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

static int conv_32_to_24(color_convertor_ctx*ctx){
	size_t ao=1;
	if(unlikely(!ctx||!ctx->conv))RET(EINVAL);
	if(unlikely(color_format_bits(ctx->conv->from)!=32))RET(EINVAL);
	if(unlikely(color_format_bits(ctx->conv->to)!=24))RET(EINVAL);
	uint8_t*src=ctx->src.ptr,*dst=ctx->dest.ptr;
	if(ctx->conv->from==FORMAT_BGRA8888)ao=0;
	if(ctx->conv->from==FORMAT_RGBA8888)ao=0;
	for(size_t i=0;i<ctx->width*ctx->height;i++){
		memcpy(dst,src+ao,3);
		dst+=3,src+=4;
	}
	RET(0);
}

REGISTER_COLOR_CONVERTOR(argb8888_to_rgb888){
	.from = FORMAT_ARGB8888,
	.to = FORMAT_RGB888,
	.priority = UINT64_MAX,
	.func = conv_32_to_24,
};

REGISTER_COLOR_CONVERTOR(abgr8888_to_bgr888){
	.from = FORMAT_ABGR8888,
	.to = FORMAT_BGR888,
	.priority = UINT64_MAX,
	.func = conv_32_to_24,
};

REGISTER_COLOR_CONVERTOR(rgba8888_to_rgb888){
	.from = FORMAT_RGBA8888,
	.to = FORMAT_RGB888,
	.priority = UINT64_MAX,
	.func = conv_32_to_24,
};

REGISTER_COLOR_CONVERTOR(bgra8888_to_bgr888){
	.from = FORMAT_BGRA8888,
	.to = FORMAT_BGR888,
	.priority = UINT64_MAX,
	.func = conv_32_to_24,
};
