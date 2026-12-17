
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

static int conv_direct(color_convertor_ctx*ctx){
	size_t slen,dlen;
	if(unlikely(!ctx||!ctx->conv))RET(EINVAL);
	if(unlikely(!color_image_size(ctx->from,ctx->width,ctx->height,&slen)))RET(EOVERFLOW);
	if(unlikely(!color_image_size(ctx->to,ctx->width,ctx->height,&dlen)))RET(EOVERFLOW);
	if(unlikely(slen!=dlen))RET(ENOTSUP);
	memmove(ctx->dest.ptr,ctx->src.ptr,dlen);
	RET(0);
}

static bool conv_direct_accept(
	color_convertor*conv,
	color_format from,
	color_format to
){
	return conv&&from==to;
}

REGISTER_COLOR_CONVERTOR(direct){
	.name = "direct",
	.from = FORMAT_NONE,
	.to = FORMAT_NONE,
	.is_accept = conv_direct_accept,
	.priority = COLOR_CONVERTOR_PRIO_DIRECT,
	.flags = COLOR_CONVERTOR_FLAG_DIRECT,
	.func = conv_direct,
};
