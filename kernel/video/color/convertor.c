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
#include <kernel/core/spinlock.h>
#include<kernel/video/color.h>

#define COLOR_CONVERTOR_MAX 128U

struct color_convertor_slot {
	color_convertor *conv;
	uint64_t priority;
};

static color_format mid_fmts[]={
	FORMAT_ARGB8888,
};

static struct color_convertor_slot color_slots[COLOR_CONVERTOR_MAX];
static size_t color_slot_count;
static bool color_initialized;
static spinlock color_lock = spinlock_initiator;

void color_convertor_reset(void){
	color_slot_count = 0;
	color_initialized = false;
	spinlock_init(&color_lock);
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

static color_convertor packed_convertor = {
	.name = "packed",
	.from = FORMAT_NONE,
	.to = FORMAT_NONE,
	.priority = UINT64_MAX,
	.flags = COLOR_CONVERTOR_FLAG_SCALAR,
	.func = packed_convert,
};

static void color_slots_sort_locked(void)
{
	for (size_t i = 1; i < color_slot_count; i++) {
		struct color_convertor_slot key = color_slots[i];
		size_t j = i;
		while (j > 0 && color_slots[j - 1].priority > key.priority) {
			color_slots[j] = color_slots[j - 1];
			j--;
		}
		color_slots[j] = key;
	}
}

static int color_convertor_register_locked(color_convertor *conv)
{
	if (unlikely(!conv || !conv->func))
		RET(EINVAL);
	if (conv->from != FORMAT_NONE && color_format_bits(conv->from) == 0)
		RET(EINVAL);
	if (conv->to != FORMAT_NONE && color_format_bits(conv->to) == 0)
		RET(EINVAL);
	for (size_t i = 0; i < color_slot_count; i++)
		if (color_slots[i].conv == conv)
			return 0;
	if (unlikely(color_slot_count >= COLOR_CONVERTOR_MAX))
		RET(ENOSPC);
	color_slots[color_slot_count++] = (struct color_convertor_slot){
		.conv = conv,
		.priority = conv->priority,
	};
	color_slots_sort_locked();
	return 0;
}

static void color_convertor_init_locked(void)
{
	if (color_initialized)
		return;
	color_initialized = true;
	FOREACH_INITDATA(INITDATA_COLOR_CONVERTOR,i)
	(void)color_convertor_register_locked(i.data->value);
}

void color_convertor_init(void)
{
	uintn_t flags = spinlock_lock_irqsave(&color_lock);
	color_convertor_init_locked();
	spinlock_unlock_irqrestore(&color_lock, flags);
}

int color_convertor_register(color_convertor*conv){
	uintn_t flags;
	int r;
	if(unlikely(!conv||!conv->func))RET(EINVAL);
	if(conv->from!=FORMAT_NONE&&color_format_bits(conv->from)==0)RET(EINVAL);
	if(conv->to!=FORMAT_NONE&&color_format_bits(conv->to)==0)RET(EINVAL);
	flags = spinlock_lock_irqsave(&color_lock);
	color_convertor_init_locked();
	r = color_convertor_register_locked(conv);
	spinlock_unlock_irqrestore(&color_lock, flags);
	return r;
}

int color_convertor_set_priority(const color_convertor *conv, uint64_t priority)
{
	uintn_t flags;
	int r = ENOENT;
	if (unlikely(!conv))
		RET(EINVAL);
	flags = spinlock_lock_irqsave(&color_lock);
	color_convertor_init_locked();
	for (size_t i = 0; i < color_slot_count; i++) {
		if (color_slots[i].conv != conv)
			continue;
		color_slots[i].priority = priority;
		color_slots_sort_locked();
		r = 0;
		break;
	}
	spinlock_unlock_irqrestore(&color_lock, flags);
	return r;
}

int color_convertor_get_priority(const color_convertor *conv,
				 uint64_t *priority)
{
	uintn_t flags;
	int r = ENOENT;
	if (unlikely(!conv || !priority))
		RET(EINVAL);
	flags = spinlock_lock_irqsave(&color_lock);
	color_convertor_init_locked();
	for (size_t i = 0; i < color_slot_count; i++) {
		if (color_slots[i].conv != conv)
			continue;
		*priority = color_slots[i].priority;
		r = 0;
		break;
	}
	spinlock_unlock_irqrestore(&color_lock, flags);
	return r;
}

size_t color_convertor_list(color_convertor **out, uint64_t *priorities,
			    size_t max_count)
{
	uintn_t flags;
	size_t n;
	flags = spinlock_lock_irqsave(&color_lock);
	color_convertor_init_locked();
	n = color_slot_count;
	if (out || priorities) {
		size_t copy = MIN(n, max_count);
		for (size_t i = 0; i < copy; i++) {
			if (out)
				out[i] = color_slots[i].conv;
			if (priorities)
				priorities[i] = color_slots[i].priority;
		}
	}
	spinlock_unlock_irqrestore(&color_lock, flags);
	return n;
}

static bool color_convertor_match(color_convertor *v, color_format from_fmt,
				  color_format to_fmt)
{
	if (unlikely(!v || !v->func))
		return false;
	if (v->from != FORMAT_NONE && from_fmt != v->from)
		return false;
	if (v->to != FORMAT_NONE && to_fmt != v->to)
		return false;
	if (v->is_accept && !v->is_accept(v, from_fmt, to_fmt))
		return false;
	return true;
}

static size_t color_convertor_collect(color_format from_fmt,
				      color_format to_fmt,
				      color_convertor **out, size_t max_count,
				      const color_convertor *skip)
{
	uintn_t flags;
	size_t count = 0;
	flags = spinlock_lock_irqsave(&color_lock);
	color_convertor_init_locked();
	for (size_t i = 0; i < color_slot_count && count < max_count; i++) {
		color_convertor *v = color_slots[i].conv;
		if (v == skip || !color_convertor_match(v, from_fmt, to_fmt))
			continue;
		out[count++] = v;
	}
	spinlock_unlock_irqrestore(&color_lock, flags);
	return count;
}

int color_convertor_call_direct(color_convertor *conv, size_t w, size_t h,
				color_format from_fmt, const void *from_buff,
				color_format to_fmt, void *to_buff,
				color_convertor_arg *arg)
{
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

static int color_convert_fallback(size_t w, size_t h, color_format from_fmt,
				  const void *from_buff, color_format to_fmt,
				  void *to_buff, color_convertor_arg *arg,
				  const color_convertor *skip)
{
	color_convertor *candidates[32];
	size_t count = color_convertor_collect(from_fmt, to_fmt, candidates,
					       ARRAYLEN(candidates), skip);
	int r = ENOTSUP;
	for (size_t i = 0; i < count; i++) {
		r = color_convertor_call_direct(candidates[i], w, h, from_fmt,
						from_buff, to_fmt, to_buff,
						arg);
		if (r != ENOTSUP && r != EBUSY)
			return r;
	}
	if (skip != &packed_convertor &&
	    packed_convert_accept(from_fmt, to_fmt)) {
		return color_convertor_call_direct(&packed_convertor, w, h,
						   from_fmt, from_buff, to_fmt,
						   to_buff, arg);
	}
	for (size_t i = 0; i < ARRAYLEN(mid_fmts); i++) {
		color_convertor *conv;
		if (from_fmt == mid_fmts[i] || to_fmt == mid_fmts[i])
			continue;
		conv = color_convertor_create_middle_by(from_fmt, to_fmt,
							mid_fmts[i]);
		if (conv) {
			if (conv == skip)
				continue;
			return color_convertor_call_direct(conv, w, h, from_fmt,
							   from_buff, to_fmt,
							   to_buff, arg);
		}
	}
	XERET(ENOTSUP);
}

int color_convertor_call(color_convertor *conv, size_t w, size_t h,
			 color_format from_fmt, const void *from_buff,
			 color_format to_fmt, void *to_buff,
			 color_convertor_arg *arg)
{
	int r = color_convertor_call_direct(conv, w, h, from_fmt, from_buff,
					    to_fmt, to_buff, arg);
	if ((r == ENOTSUP || r == EBUSY) && conv != &packed_convertor) {
		return color_convert_fallback(w, h, from_fmt, from_buff, to_fmt,
					      to_buff, arg, conv);
	}
	return r;
}

color_convertor*color_convertor_get(color_format from_fmt,color_format to_fmt){
	color_convertor *conv = NULL;
	uintn_t flags = spinlock_lock_irqsave(&color_lock);
	color_convertor_init_locked();
	for (size_t i = 0; i < color_slot_count; i++) {
		if (color_convertor_match(color_slots[i].conv, from_fmt,
					  to_fmt)) {
			conv = color_slots[i].conv;
			break;
		}
	}
	spinlock_unlock_irqrestore(&color_lock, flags);
	if (conv)
		return conv;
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
	bool invalid_size;
	if(unlikely(w<=0||h<=0||!from_buff||!to_buff))RET(EINVAL);
	size_t from_size,to_size;
	invalid_size=!color_image_size(from_fmt,w,h,&from_size);
	invalid_size|=!color_image_size(to_fmt,w,h,&to_size);
	if(unlikely(invalid_size))RET(EOVERFLOW);
	return color_convert_fallback(w, h, from_fmt, from_buff, to_fmt,
				      to_buff, arg, NULL);
}

int color_convert_reference(size_t w, size_t h, color_format from_fmt,
			    const void *from_buff, color_format to_fmt,
			    void *to_buff, color_convertor_arg *arg)
{
	size_t size;
	if (unlikely(w <= 0 || h <= 0 || !from_buff || !to_buff))
		RET(EINVAL);
	if (from_fmt == to_fmt) {
		if (unlikely(!color_image_size(from_fmt, w, h, &size)))
			RET(EOVERFLOW);
		memmove(to_buff, from_buff, size);
		return 0;
	}
	return color_convertor_call_direct(&packed_convertor, w, h, from_fmt,
					   from_buff, to_fmt, to_buff, arg);
}
