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
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/video/color.h>

static color_format mid_fmts[]={
	FORMAT_ARGB8888,
};

static list_ext*color_convertors=NULL;

void color_convertor_reset(void){
	color_convertors=NULL;
}

struct packed_layout{
	uint8_t bytes;
	uint8_t a_shift;
	uint8_t a_bits;
	uint8_t r_shift;
	uint8_t r_bits;
	uint8_t g_shift;
	uint8_t g_bits;
	uint8_t b_shift;
	uint8_t b_bits;
};

#define PACKED_LAYOUT(_bytes,_as,_ab,_rs,_rb,_gs,_gb,_bs,_bb) \
	(struct packed_layout){ \
		.bytes=(_bytes), \
		.a_shift=(_as), \
		.a_bits=(_ab), \
		.r_shift=(_rs), \
		.r_bits=(_rb), \
		.g_shift=(_gs), \
		.g_bits=(_gb), \
		.b_shift=(_bs), \
		.b_bits=(_bb), \
	}

static bool packed_layout_get(color_format format,struct packed_layout*layout){
	if(unlikely(!layout))return false;
	switch(format){
		case FORMAT_RGB565:
		 *layout=PACKED_LAYOUT(2,0,0,0,5,5,6,11,5);break;
		case FORMAT_BGR565:
		 *layout=PACKED_LAYOUT(2,0,0,11,5,5,6,0,5);break;
		case FORMAT_RGBA5551:
		 *layout=PACKED_LAYOUT(2,15,1,0,5,5,5,10,5);break;
		case FORMAT_BGRA5551:
		 *layout=PACKED_LAYOUT(2,15,1,10,5,5,5,0,5);break;
		case FORMAT_ARGB1555:
		 *layout=PACKED_LAYOUT(2,0,1,1,5,6,5,11,5);break;
		case FORMAT_ABGR1555:
		 *layout=PACKED_LAYOUT(2,0,1,11,5,6,5,1,5);break;
		case FORMAT_RGBA5658:
		 *layout=PACKED_LAYOUT(3,16,8,0,5,5,6,11,5);break;
		case FORMAT_BGRA5658:
		 *layout=PACKED_LAYOUT(3,16,8,11,5,5,6,0,5);break;
		case FORMAT_ARGB8565:
		 *layout=PACKED_LAYOUT(3,0,8,8,5,13,6,19,5);break;
		case FORMAT_ABGR8565:
		 *layout=PACKED_LAYOUT(3,0,8,19,5,13,6,8,5);break;
		case FORMAT_RGB888:
		 *layout=PACKED_LAYOUT(3,0,0,0,8,8,8,16,8);break;
		case FORMAT_BGR888:
		 *layout=PACKED_LAYOUT(3,0,0,16,8,8,8,0,8);break;
		case FORMAT_ARGB8888:
		 *layout=PACKED_LAYOUT(4,0,8,8,8,16,8,24,8);break;
		case FORMAT_ABGR8888:
		 *layout=PACKED_LAYOUT(4,0,8,24,8,16,8,8,8);break;
		case FORMAT_BGRA8888:
		 *layout=PACKED_LAYOUT(4,24,8,16,8,8,8,0,8);break;
		case FORMAT_RGBA8888:
		 *layout=PACKED_LAYOUT(4,24,8,0,8,8,8,16,8);break;
		case FORMAT_ARGB2101010:
		 *layout=PACKED_LAYOUT(4,0,2,2,10,12,10,22,10);break;
		case FORMAT_ABGR2101010:
		 *layout=PACKED_LAYOUT(4,0,2,22,10,12,10,2,10);break;
		case FORMAT_RGBA1010102:
		 *layout=PACKED_LAYOUT(4,30,2,0,10,10,10,20,10);break;
		case FORMAT_BGRA1010102:
		 *layout=PACKED_LAYOUT(4,30,2,20,10,10,10,0,10);break;
		default:return false;
	}
	return true;
}

static uint32_t packed_load(const uint8_t*buffer,size_t bytes){
	uint32_t value=0;
	for(size_t i=0;i<bytes;i++)value|=(uint32_t)buffer[i]<<(i*8);
	return value;
}

static void packed_store(uint8_t*buffer,size_t bytes,uint32_t value){
	for(size_t i=0;i<bytes;i++)buffer[i]=(uint8_t)(value>>(i*8));
}

static uint8_t component_unpack(uint32_t value,uint8_t shift,uint8_t bits){
	uint32_t max;
	if(!bits)return 0;
	max=(U(1)<<bits)-1;
	value=(value>>shift)&max;
	return (uint8_t)((value*255+max/2)/max);
}

static uint32_t component_pack(uint8_t value,uint8_t shift,uint8_t bits){
	uint32_t max;
	if(!bits)return 0;
	max=(U(1)<<bits)-1;
	return ((value*max+127)/255)<<shift;
}

static void packed_unpack_pixel(
	const struct packed_layout*layout,const uint8_t*buffer,color*out
){
	uint32_t value=packed_load(buffer,layout->bytes);
	out->alpha=component_unpack(value,layout->a_shift,layout->a_bits);
	out->red=component_unpack(value,layout->r_shift,layout->r_bits);
	out->green=component_unpack(value,layout->g_shift,layout->g_bits);
	out->blue=component_unpack(value,layout->b_shift,layout->b_bits);
}

static void packed_store_pixel(
	const struct packed_layout*layout,uint8_t*buffer,color value
){
	uint32_t packed=0;
	packed|=component_pack(value.alpha,layout->a_shift,layout->a_bits);
	packed|=component_pack(value.red,layout->r_shift,layout->r_bits);
	packed|=component_pack(value.green,layout->g_shift,layout->g_bits);
	packed|=component_pack(value.blue,layout->b_shift,layout->b_bits);
	packed_store(buffer,layout->bytes,packed);
}

static bool packed_convert_accept(color_format from,color_format to){
	struct packed_layout layout;
	if(from==to)return false;
	if(from!=FORMAT_1BIT&&!packed_layout_get(from,&layout))return false;
	if(to!=FORMAT_1BIT&&!packed_layout_get(to,&layout))return false;
	return true;
}

static int packed_convert(color_convertor_ctx*ctx){
	struct packed_layout from_layout={0},to_layout={0};
	size_t pixels,from_size,to_size;
	uint8_t*src,*dest;
	bool invalid_size;
	if(unlikely(!ctx||!ctx->conv))RET(EINVAL);
	if(unlikely(!packed_convert_accept(ctx->from,ctx->to)))RET(ENOTSUP);
	invalid_size=!color_image_size(ctx->from,ctx->width,ctx->height,&from_size);
	invalid_size|=!color_image_size(ctx->to,ctx->width,ctx->height,&to_size);
	if(unlikely(invalid_size))RET(EOVERFLOW);
	if(unlikely(ctx->width>SIZE_MAX/ctx->height))RET(EOVERFLOW);
	pixels=ctx->width*ctx->height;
	src=ctx->src.ptr,dest=ctx->dest.ptr;
	if(ctx->from!=FORMAT_1BIT)packed_layout_get(ctx->from,&from_layout);
	if(ctx->to!=FORMAT_1BIT)packed_layout_get(ctx->to,&to_layout);
	if(ctx->to==FORMAT_1BIT)memset(dest,0,to_size);
	for(size_t i=0;i<pixels;i++){
		color value={.value=0};
		bool source_bit=true;
		if(ctx->from==FORMAT_1BIT){
			source_bit=!!(src[i/8]&BIT(7-(i%8)));
			if(ctx->arg)value=source_bit?ctx->arg->foreground:ctx->arg->background;
			else value=source_bit?color_white:color_black;
			if(!source_bit&&ctx->arg&&ctx->arg->keep_background)continue;
		}else packed_unpack_pixel(&from_layout,src+i*from_layout.bytes,&value);
		if(ctx->arg&&ctx->arg->add_alpha)value.alpha=ctx->arg->alpha;
		if(ctx->to==FORMAT_1BIT){
			uint32_t luminance=value.red*77U+value.green*150U+value.blue*29U;
			if(luminance>=128U*256U)dest[i/8]|=BIT(7-(i%8));
		}else packed_store_pixel(&to_layout,dest+i*to_layout.bytes,value);
	}
	RET(0);
}

static color_convertor packed_convertor={
	.from=FORMAT_NONE,
	.to=FORMAT_NONE,
	.priority=UINT64_MAX,
	.func=packed_convert,
};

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
	bool invalid_size;
	if(unlikely(!conv||!conv->func||w<=0||h<=0))RET(EINVAL);
	if(unlikely(!from_buff||!to_buff))RET(EINVAL);
	size_t from_size,to_size;
	invalid_size=!color_image_size(from_fmt,w,h,&from_size);
	invalid_size|=!color_image_size(to_fmt,w,h,&to_size);
	if(unlikely(invalid_size))RET(EOVERFLOW);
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
	if(packed_convert_accept(from_fmt,to_fmt))return &packed_convertor;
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
	bool invalid_size;
	if(unlikely(w<=0||h<=0||!from_buff||!to_buff))RET(EINVAL);
	size_t from_size,to_size;
	invalid_size=!color_image_size(from_fmt,w,h,&from_size);
	invalid_size|=!color_image_size(to_fmt,w,h,&to_size);
	if(unlikely(invalid_size))RET(EOVERFLOW);
	conv=color_convertor_get(from_fmt,to_fmt);
	if(unlikely(!conv))XERET(ENOTSUP);
	return color_convertor_call(
		conv,w,h,
		from_fmt,from_buff,
		to_fmt,to_buff,
		arg
	);
}
