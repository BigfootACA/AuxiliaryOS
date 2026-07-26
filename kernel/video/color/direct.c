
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

static int conv_direct(color_convertor_ctx*ctx){
	size_t slen,dlen;
	if(unlikely(!ctx||!ctx->conv))RET(EINVAL);
	slen=IMAGE_SIZE_BYTES(ctx->from,ctx->width,ctx->height);
	dlen=IMAGE_SIZE_BYTES(ctx->to,ctx->width,ctx->height);
	if(unlikely(slen<=0||dlen<=0||slen==dlen))RET(ENOTSUP);
	memcpy(ctx->dest.ptr,ctx->src.ptr,dlen);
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
	.from = FORMAT_NONE,
	.to = FORMAT_NONE,
	.is_accept = conv_direct_accept,
	.priority = 0x1000,
	.func = conv_direct,
};
