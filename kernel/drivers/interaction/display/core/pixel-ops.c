/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<string.h>
#include<kernel/video/pixel-ops.h>
#include<kernel/mm/memory.h>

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

/*
 * Device memory rejects unaligned and wide accesses. Use byte and aligned
 * word accesses only, even when a caller still hands us an MMIO mapping.
 */
static void pixel_copy_bytes(void*dest,const void*source,size_t size){
	volatile uint8_t*d=dest;
	const volatile uint8_t*s=source;
	while(size&&((uintptr_t)d&3)){
		*d++=*s++;
		size--;
	}
	while(size>=4){
		uint32_t value=(uint32_t)s[0]|(uint32_t)s[1]<<8|
			(uint32_t)s[2]<<16|(uint32_t)s[3]<<24;
		*(volatile uint32_t*)d=value;
		d+=4,s+=4,size-=4;
	}
	while(size--)*d++=*s++;
}

static void pixel_fill_bytes(
	void*dest,const uint8_t*value,size_t width,size_t count
){
	volatile uint8_t*bytes=dest;
	while(count--){
		for(size_t i=0;i<width;i++)bytes[i]=((volatile const uint8_t*)value)[i];
		bytes+=width;
	}
}

static void pixel_blend32_bytes(void*dest,const void*source,size_t count,
	unsigned alpha_byte,bool has_alpha,uint8_t opacity
){
	volatile uint8_t*d=dest;
	const volatile uint8_t*s=source;
	for(size_t i=0;i<count;i++,d+=4,s+=4){
		unsigned a=((has_alpha?s[alpha_byte]:255U)*opacity+127)/255;
		if(!a)continue;
		for(unsigned c=0;c<4;c++)d[c]=(s[c]*a+d[c]*(255-a)+127)/255;
		d[alpha_byte]=255;
	}
}

static bool pixel_range_normal(const void*address,size_t size){
	return !size||mm_virt_is_normal(address,size);
}

void pixel_scale32(void*dest,const void*source,size_t width,size_t source_width){
	size_t x=0;
	if(!pixel_range_normal(dest,(size_t)width*4)||
		!pixel_range_normal(source,(size_t)source_width*4)){
		for(;x<width;x++)pixel_copy_bytes(
			(uint8_t*)dest+x*4,
			(const uint8_t*)source+x*source_width/width*4,4
		);
		return;
	}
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
	if(!pixel_range_normal(dest,size)||!pixel_range_normal(source,size)){
		pixel_copy_bytes(dest,source,size);
		return;
	}
#ifdef __aarch64__
	if(size>=16&&pixel_simd_available()){
		size_t n=size&~(size_t)15;
		pixel_copy_neon(dest,source,n);
		dest=(uint8_t*)dest+n,source=(const uint8_t*)source+n,size-=n;
	}
#endif
	memcpy(dest,source,size);
}

void pixel_move(void*dest,const void*source,size_t size){
	volatile uint8_t*d=dest;
	const volatile uint8_t*s=source;
	if(pixel_range_normal(dest,size)&&pixel_range_normal(source,size)){
		memmove(dest,source,size);
		return;
	}
	if((uintptr_t)d<=(uintptr_t)s)for(size_t i=0;i<size;i++)d[i]=s[i];
	else for(size_t i=size;i;i--)d[i-1]=s[i-1];
}

void pixel_fill32_c(void*dest,uint32_t pixel,size_t count){
	for(size_t i=0;i<count;i++)memcpy((uint8_t*)dest+i*4,&pixel,4);
}

void pixel_fill32(void*dest,uint32_t pixel,size_t count){
	if(count&&!pixel_range_normal(dest,count*4U)){
		pixel_fill_bytes(dest,(const uint8_t*)&pixel,4,count);
		return;
	}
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
	if(count&&!pixel_range_normal(dest,count*2U)){
		pixel_fill_bytes(dest,(const uint8_t*)&pixel,2,count);
		return;
	}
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
	if(count&&(!pixel_range_normal(dest,count*4U)||
		!pixel_range_normal(source,count*4U))){
		pixel_blend32_bytes(dest,source,count,alpha_byte,has_alpha,opacity);
		return;
	}
#ifdef __aarch64__
	if(count>=4&&pixel_simd_available()){
		size_t n=count&~(size_t)3;
		pixel_blend32_neon(dest,source,n,alpha_byte,has_alpha,opacity);
		dest=(uint8_t*)dest+n*4,source=(const uint8_t*)source+n*4,count-=n;
	}
#endif
	pixel_blend32_c(dest,source,count,alpha_byte,has_alpha,opacity);
}
