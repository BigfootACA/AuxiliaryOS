//
// Created by bigfoot on 2023/11/1.
//

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdlib.h>
#include<stdbool.h>
#include<string.h>
#include<limits.h>
#include<list.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/video/color.h>
#include<kernel/video/font.h>

int font_direct_get_size(font*f,uint64_t code,uint16_t*w,uint16_t*h){
	if(w)*w=0;
	if(h)*h=0;
	if(unlikely(!f||!f->font))RET(EINVAL);
	if(unlikely(code>f->font->code_max))RET(ENOENT);
	if(unlikely(code<f->font->code_min))RET(ENOENT);
	if(f->font->get_size)return f->font->get_size(f,code,w,h);
	if(unlikely(f->font->width<=0||f->font->height<=0))RET(ENOTSUP);
	if(w)*w=f->font->width;
	if(h)*h=f->font->height;
	RET(0);
}

int font_direct_get_bitmap(font*f,uint64_t code,void**buffer){
	size_t index;
	if(buffer)*buffer=NULL;
	if(unlikely(!f||!f->font))RET(EINVAL);
	if(unlikely(code>f->font->code_max))RET(ENOENT);
	if(unlikely(code<f->font->code_min))RET(ENOENT);
	if(f->font->get_bitmap)return f->font->get_bitmap(f,code,buffer);
	if(unlikely(!f->font->code_map))RET(ENOTSUP);
	index=code-f->font->code_min;
	if(unlikely(!f->font->code_map[index]))RET(ENOENT);
	if(buffer)*buffer=(void*)f->font->code_map[index];
	RET(0);
}

static font_glyph_cache*lookup_cache(font*f,uint64_t code,color_format fmt){
	list*l;
	if(unlikely(!f||!f->font))EPRET(EINVAL);
	if((l=list_first(f->cache)))do{
		container_val(g,l,font_glyph_cache,head);
		if(unlikely(g->size<=0))continue;
		if(g->width<=0||g->height<=0)continue;
		if(fmt!=g->format||code!=g->code)continue;
		return g;
	}while((l=list_next(l)));
	return NULL;
}

static font_glyph_cache*font_get_bitmap_cache(
	font*f,
	uint64_t code,
	color_format fmt
){
	font_glyph_cache*c;
	if(unlikely(!f))EPRET(EINVAL);
	if(unlikely(!(c=lookup_cache(f,code,fmt))))EPRET(ENOENT);
	size_t s;
	if(unlikely(!color_image_size(c->format,c->width,c->height,&s)||s!=c->size)){
		list_obj_del(&f->cache,&c->head,NULL);
		EPRET(EILSEQ);
	}
	return c;
}

static font_glyph_cache*font_get_bitmap_new(
	font*f,
	uint64_t code,
	color_format fmt
){
	size_t len,gl;
	void*bitmap=NULL;
	uint16_t cw=0,ch=0;
	font_glyph_cache*c;
	if(unlikely(!f||!f->font))EPRET(EINVAL);
	if(unlikely(font_direct_get_size(f,code,&cw,&ch)!=0))return NULL;
	if(unlikely(!color_image_size(fmt,cw,ch,&gl)))EPRET(EOVERFLOW);
	if(unlikely(font_direct_get_bitmap(f,code,&bitmap)!=0))return NULL;
	len=sizeof(font_glyph_cache)+gl;
	if(unlikely(!(c=zalloc(len))))EPRET(ENOMEM);
	if(unlikely(color_convert(
		cw,ch,f->font->format,bitmap,
		fmt,c->bitmap,&f->render
	)!=0))goto done;
	c->width=cw,c->height=ch;
	c->format=fmt,c->size=gl;
	c->code=code;
	if(unlikely(list_obj_add(
		&f->cache,&c->head
	)!=0))goto done;
	return c;
	done:
	free(c);
	EXPRET(EILSEQ);
}

int font_cache_invalidate(font*f){
	if(unlikely(!f))RET(EINVAL);
	list_free_all(f->cache,NULL);
	f->cache=NULL;
	RET(0);
}

int font_get_bitmap(
	font*f,
	uint64_t code,
	uint16_t*w,uint16_t*h,
	color_format fmt,
	void**buffer
){
	font_glyph_cache*c=NULL;
	if(unlikely(!f))RET(EINVAL);
	if(!c)c=font_get_bitmap_cache(f,code,fmt);
	if(!c)c=font_get_bitmap_new(f,code,fmt);
	if(unlikely(!c))EXRET(EILSEQ);
	if(buffer)*buffer=c->bitmap;
	if(h)*h=c->height;
	if(w)*w=c->width;
	RET(0);
}

int font_load_bitmap(
	font*f,
	uint64_t code,
	uint16_t*w,uint16_t*h,
	color_format fmt,
	void*buffer
){
	int r;
	size_t len;
	void*bitmap=NULL;
	uint16_t cw=0,ch=0;
	if(unlikely(!f||!buffer))RET(EINVAL);
	r=font_get_bitmap(f,code,&cw,&ch,fmt,&bitmap);
	if(unlikely(r!=0))return r;
	if(unlikely(!color_image_size(fmt,cw,ch,&len)))RET(EOVERFLOW);
	if((w&&cw>*w)||(h&&ch>*h))RET(ENOSPC);
	memcpy(buffer,bitmap,len);
	if(w)*w=cw;
	if(h)*h=ch;
	RET(0);
}

font*font_new(const font_desc*base){
	font*f;
	if(unlikely(!base))EPRET(EINVAL);
	f=zalloc(sizeof(font));
	if(unlikely(!f))EPRET(ENOMEM);
	f->render.foreground=color_white;
	f->render.background=color_black;
	f->font=base;
	return f;
}

font*font_new_by_id(const char*id){
	const font_desc*desc=font_desc_lookup_by_id(id);
	if(unlikely(!desc))EXPRET(ENOENT);
	return font_new(desc);
}

const font_desc*font_desc_lookup_by_id(const char*id){
	if(unlikely(!id||!*id))EPRET(EINVAL);
	FOREACH_INITDATA(INITDATA_FONT_DESC,i){
		const font_desc*desc=i.data->value;
		if(unlikely(!desc||!desc->id))continue;
		if(strcmp(id,desc->id)==0)return desc;
	}
	EPRET(ENOENT);
}
