//
// Created by bigfoot on 2023/11/1.
//

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<value.h>
#include<list.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/video/color.h>

static color_format mid_fmts[]={
	FORMAT_ARGB8888,
};

static list_ext*color_convertors=NULL;

void color_convertor_init(void){
	if(color_convertors)return;
	FOREACH_INITDATA(INITDATA_COLOR_CONVERTOR,i)
		color_convertor_register(i.data->value);
}

int color_convertor_register(color_convertor*conv){
	if(unlikely(!conv||!conv->func))RET(EINVAL);
	if(conv->from!=FORMAT_NONE&&color_format_bits(conv->from)==0)RET(EINVAL);
	if(conv->to!=FORMAT_NONE&&color_format_bits(conv->to)==0)RET(EINVAL);
	return list_obj_add_new(&color_convertors,conv);
}

int color_convertor_call(
	color_convertor*conv,
	size_t w,size_t h,
	color_format from_fmt,
	const void*from_buff,
	color_format to_fmt,
	void*to_buff,
	color_convertor_arg*arg
){
	color_convertor_ctx ctx;
	if(unlikely(!conv||!conv->func||w<=0||h<=0))RET(EINVAL);
	if(unlikely(!from_buff||!to_buff))RET(EINVAL);
	const size_t from_size=IMAGE_SIZE_BYTES(from_fmt,w,h);
	const size_t to_size=IMAGE_SIZE_BYTES(to_fmt,w,h);
	if(unlikely(from_size<=0||to_size<=0))RET(EINVAL);
	ctx.conv=conv,ctx.width=w,ctx.height=h;
	ctx.dest.ptr=to_buff,ctx.src.ptr=(void*)from_buff;
	ctx.from=from_fmt,ctx.to=to_fmt,ctx.arg=arg;
	return conv->func(&ctx);
}

color_convertor*color_convertor_get(color_format from_fmt,color_format to_fmt){
	list_ext*l;
	bool found=true;
	color_convertor*conv;
	uint64_t cur_prio,next_prio=0;
	color_convertor_init();
	while(found){
		cur_prio=next_prio,next_prio=UINT64_MAX,found=false;
		if((l=list_first_ext(color_convertors)))do{
			LIST_DATA_DECLARE(v,l,color_convertor*);
			if(unlikely(!v||!v->func))continue;
			if(v->from!=FORMAT_NONE&&from_fmt!=v->from)continue;
			if(v->to!=FORMAT_NONE&&to_fmt!=v->to)continue;
			if(v->is_accept&&!v->is_accept(v,from_fmt,to_fmt))continue;
			found=true;
			if(v->priority==cur_prio)return v;
			else next_prio=MIN(next_prio,v->priority);
		}while((l=list_next_ext(l)));
	}
	for(size_t i=0;i<ARRAYLEN(mid_fmts);i++){
		if(from_fmt==mid_fmts[i]||to_fmt==mid_fmts[i])continue;
		if((conv=color_convertor_create_middle_by(
			from_fmt,to_fmt,mid_fmts[i]
		)))return conv;
	}
	EPRET(ENOENT);
}

int color_convert(
	size_t w,size_t h,
	color_format from_fmt,
	const void*from_buff,
	color_format to_fmt,
	void*to_buff,
	color_convertor_arg*arg
){
	color_convertor*conv;
	if(unlikely(w<=0||h<=0||!from_buff||!to_buff))RET(EINVAL);
	const size_t from_size=IMAGE_SIZE_BYTES(from_fmt,w,h);
	const size_t to_size=IMAGE_SIZE_BYTES(to_fmt,w,h);
	if(unlikely(from_size<=0||to_size<=0))RET(EINVAL);
	conv=color_convertor_get(from_fmt,to_fmt);
	if(unlikely(!conv))XERET(ENOTSUP);
	return color_convertor_call(
		conv,w,h,
		from_fmt,from_buff,
		to_fmt,to_buff,
		arg
	);
}
