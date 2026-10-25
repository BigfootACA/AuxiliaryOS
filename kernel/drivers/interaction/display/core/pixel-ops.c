/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<string.h>
#include<kernel/video/pixel-ops.h>

#ifdef __aarch64__
#include<platform.h>
#include<reference/current_el.h>
#include<reference/id_aa64pfr0.h>
#include<reference/sctlr.h>
extern void pixel_blend32_neon(void*dest,const void*source,size_t count,
	unsigned alpha_byte,bool has_alpha,uint8_t opacity);
extern void pixel_fill32_neon(void*dest,uint32_t pixel,size_t count);
extern void pixel_fill16_neon(void*dest,uint16_t pixel,size_t count);
extern void pixel_copy_neon(void*dest,const void*source,size_t size);
extern void pixel_scale32_neon(void*dest,const void*source,size_t width,size_t source_width);
#endif

bool pixel_simd_available(void){
#ifdef __aarch64__
	/* Pixel buffers allow SIMD; the global libc policy also covers MMIO. */
	id_aa64pfr0_data caps=arm_read_id_aa64pfr0_el1();
	return caps.AdvSIMD!=ID_AA64PFR0_FP_UNIMPLEMENTED&&!arm_read_sctlr().A;
#else
	return false;
#endif
}

void pixel_scale32(void*dest,const void*source,size_t width,size_t source_width){
	size_t x=0;
#ifdef __aarch64__
	if(((width>=4&&!(width&3)&&source_width==width*2)||
		(width>=8&&!(width&7)&&width==source_width*2))&&pixel_simd_available()){
		pixel_scale32_neon(dest,source,width,source_width);
		return;
	}
#endif
	for(;x<width;x++)memcpy((uint8_t*)dest+x*4,(const uint8_t*)source+x*source_width/width*4,4);
}

void pixel_copy(void*dest,const void*source,size_t size){
#ifdef __aarch64__
	if(size>=16&&pixel_simd_available()){
		size_t n=size&~(size_t)15;
		pixel_copy_neon(dest,source,n);
		dest=(uint8_t*)dest+n,source=(const uint8_t*)source+n,size-=n;
	}
#endif
	memcpy(dest,source,size);
}

void pixel_fill32_c(void*dest,uint32_t pixel,size_t count){
	for(size_t i=0;i<count;i++)memcpy((uint8_t*)dest+i*4,&pixel,4);
}

void pixel_fill32(void*dest,uint32_t pixel,size_t count){
#ifdef __aarch64__
	if(count>=4&&pixel_simd_available()){
		size_t n=count&~(size_t)3;
		pixel_fill32_neon(dest,pixel,n);
		dest=(uint8_t*)dest+n*4,count-=n;
	}
#endif
	pixel_fill32_c(dest,pixel,count);
}

void pixel_fill16_c(void*dest,uint16_t pixel,size_t count){
	for(size_t i=0;i<count;i++)memcpy((uint8_t*)dest+i*2,&pixel,2);
}

void pixel_fill16(void*dest,uint16_t pixel,size_t count){
#ifdef __aarch64__
	if(count>=8&&pixel_simd_available()){
		size_t n=count&~(size_t)7;
		pixel_fill16_neon(dest,pixel,n);
		dest=(uint8_t*)dest+n*2,count-=n;
	}
#endif
	pixel_fill16_c(dest,pixel,count);
}

void pixel_blend32_c(void*dest,const void*source,size_t count,
	unsigned alpha_byte,bool has_alpha,uint8_t opacity){
	uint8_t*d=dest;
	const uint8_t*s=source;
	for(size_t i=0;i<count;i++,d+=4,s+=4){
		unsigned a=((has_alpha?s[alpha_byte]:255U)*opacity+127)/255;
		if(!a)continue;
		for(unsigned c=0;c<4;c++)d[c]=(s[c]*a+d[c]*(255-a)+127)/255;
		d[alpha_byte]=255;
	}
}

void pixel_blend32(void*dest,const void*source,size_t count,
	unsigned alpha_byte,bool has_alpha,uint8_t opacity){
#ifdef __aarch64__
	if(count>=4&&pixel_simd_available()){
		size_t n=count&~(size_t)3;
		pixel_blend32_neon(dest,source,n,alpha_byte,has_alpha,opacity);
		dest=(uint8_t*)dest+n*4,source=(const uint8_t*)source+n*4,count-=n;
	}
#endif
	pixel_blend32_c(dest,source,count,alpha_byte,has_alpha,opacity);
}
