
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<value.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/video/color.h>

static int conv_24_to_32(color_convertor_ctx*ctx){
	size_t ao=1,ap=0;
	uint16_t alpha=UINT16_MAX;
	if(unlikely(!ctx||!ctx->conv))RET(EINVAL);
	if(unlikely(color_format_bits(ctx->conv->from)!=24))RET(EINVAL);
	if(unlikely(color_format_bits(ctx->conv->to)!=32))RET(EINVAL);
	uint8_t*src=ctx->src.ptr,*dst=ctx->dest.ptr;
	if(ctx->conv->to==FORMAT_BGRA8888)ao=0,ap=3;
	if(ctx->conv->to==FORMAT_RGBA8888)ao=0,ap=3;
	if(ctx->arg&&ctx->arg->add_alpha)alpha=ctx->arg->alpha;
	for(size_t i=0;i<ctx->width*ctx->height;i++){
		if(alpha<=UINT8_MAX)
			dst[ap]=ctx->arg->alpha;
		memcpy(dst+ao,src,3);
		dst+=4,src+=3;
	}
	RET(0);
}

REGISTER_COLOR_CONVERTOR(rgb888_to_argb8888){
	.from = FORMAT_RGB888,
	.to = FORMAT_ARGB8888,
	.priority = UINT64_MAX,
	.func = conv_24_to_32,
};

REGISTER_COLOR_CONVERTOR(bgr888_to_abgr8888){
	.from = FORMAT_BGR888,
	.to = FORMAT_ABGR8888,
	.priority = UINT64_MAX,
	.func = conv_24_to_32,
};

REGISTER_COLOR_CONVERTOR(rgb888_to_rgba8888){
	.from = FORMAT_RGB888,
	.to = FORMAT_RGBA8888,
	.priority = UINT64_MAX,
	.func = conv_24_to_32,
};

REGISTER_COLOR_CONVERTOR(bgr888_to_bgra8888){
	.from = FORMAT_BGR888,
	.to = FORMAT_BGRA8888,
	.priority = UINT64_MAX,
	.func = conv_24_to_32,
};
