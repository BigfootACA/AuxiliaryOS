//
// Created by bigfoot on 2023/11/1.
//

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<value.h>
#include<kernel/video/color.h>

struct mid_convertor{
	color_convertor conv;
	color_format format;
	color_convertor*from;
	color_convertor*to;
	void*buffer;
	size_t size;
};

static int mid_convertor(color_convertor_ctx*ctx){
	int r=0;
	struct mid_convertor*mid=(struct mid_convertor*)ctx->conv;
	if(unlikely(!mid||!mid->from||!mid->to))RET(EINVAL);
	if(unlikely(mid->from->to!=mid->format))RET(EINVAL);
	if(unlikely(mid->to->from!=mid->format))RET(EINVAL);
	size_t mid_size;
	if(unlikely(!color_image_size(mid->format,ctx->width,ctx->height,&mid_size)))
		RET(EOVERFLOW);
	if(!mid->buffer||unlikely(mid_size>mid->size)){
		if(mid->buffer)free(mid->buffer);
		mid->buffer=malloc(mid_size);
		if(!mid->buffer)RET(ENOMEM);
		mid->size=mid_size;
	}
	if(likely(r==0))r=color_convertor_call(
		mid->from,
		ctx->width,ctx->height,
		ctx->from,ctx->src.ptr,
		mid->format,mid->buffer,
		ctx->arg
	);
	if(likely(r==0))r=color_convertor_call(
		mid->to,
		ctx->width,ctx->height,
		mid->format,mid->buffer,
		ctx->to,ctx->dest.ptr,
		ctx->arg
	);
	RET(r);
}

color_convertor*color_convertor_create_middle(
	color_convertor*from,
	color_convertor*to,
	color_format middle
){
	struct mid_convertor*mid;
	if(unlikely(!from||!to))EPRET(EINVAL);
	if(unlikely(from->to==to->from))EPRET(EINVAL);
	if(unlikely(from->to!=middle||from->from==middle))EPRET(EINVAL);
	if(unlikely(to->from!=middle||to->to==middle))EPRET(EINVAL);
	mid=zalloc(sizeof(struct mid_convertor));
	if(unlikely(!mid))EPRET(ENOMEM);
	mid->format=middle;
	mid->conv.from=from->from,mid->from=from;
	mid->conv.to=to->to,mid->to=to;
	mid->conv.func=mid_convertor;
	mid->conv.priority=UINT64_MAX;
	if(color_convertor_register(&mid->conv)==0)return &mid->conv;
	free(mid);
	return NULL;
}

color_convertor*color_convertor_create_middle_by(
	color_format from,
	color_format to,
	color_format middle
){
	color_convertor*fc,*tc;
	if(unlikely(from==to||from==middle||to==middle))return NULL;
	if(unlikely(!(fc=color_convertor_get(from,middle))))return NULL;
	if(unlikely(!(tc=color_convertor_get(middle,to))))return NULL;
	return color_convertor_create_middle(fc,tc,middle);
}
