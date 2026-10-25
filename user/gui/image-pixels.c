/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"image-pixels.h"
#include<string.h>
#include<time.h>
#if defined(__aarch64__)
#include<sys/auxv.h>
#include<asm/hwcap.h>
#endif

void gui_image_rgba_to_bgra_c(uint32_t*dest,const uint8_t*source,size_t count){
	for(size_t i=0;i<count;i++){
		const uint8_t*s=source+i*4;
		dest[i]=s[3]?(uint32_t)s[3]<<24|s[0]<<16|s[1]<<8|s[2]:0;
	}
}

void gui_image_rgba_to_bgra_neon(uint32_t*dest,const uint8_t*source,size_t count){
#if defined(__aarch64__)
	typedef uint32_t pixels4 __attribute__((vector_size(16)));
	for(;count>=4;count-=4,source+=16,dest+=4){
		pixels4 v;
		__builtin_memcpy(&v,source,sizeof(v));
		pixels4 rgb=((v&0xff)<<16)|((v>>16)&0xff)|(v&0xff00ff00);
		rgb&=(pixels4)((v>>24)!=0);
		__builtin_memcpy(dest,&rgb,sizeof(rgb));
	}
#endif
	gui_image_rgba_to_bgra_c(dest,source,count);
}

#if defined(__aarch64__)
static uint64_t image_now(void){
	struct timespec ts;
	if(clock_gettime(CLOCK_MONOTONIC,&ts))return 0;
	return (uint64_t)ts.tv_sec*1000000000U+ts.tv_nsec;
}

static unsigned image_backend_select(void){
	uint32_t source[256],dest[256];
	uint64_t start,scalar=UINT64_MAX,neon=UINT64_MAX,sve=UINT64_MAX;
	bool has_sve=(getauxval(AT_HWCAP2)&HWCAP2_SVE2)!=0;
	for(unsigned i=0;i<256;i++)source[i]=i*0x01037913U;
	for(unsigned round=0;round<3;round++){
		start=image_now();
		for(unsigned i=0;i<32;i++){
			gui_image_rgba_to_bgra_c(dest,(uint8_t*)source,256);
			asm volatile("":::"memory");
		}
		scalar=MIN(scalar,image_now()-start);
		start=image_now();
		for(unsigned i=0;i<32;i++){
			gui_image_rgba_to_bgra_neon(dest,(uint8_t*)source,256);
			asm volatile("":::"memory");
		}
		neon=MIN(neon,image_now()-start);
		if(has_sve){
			start=image_now();
			for(unsigned i=0;i<32;i++){
				gui_image_rgba_to_bgra_sve2(dest,(uint8_t*)source,256);
				asm volatile("":::"memory");
			}
			sve=MIN(sve,image_now()-start);
		}
	}
	if(sve&&sve<scalar&&sve<neon)return 2;
	if(neon<scalar)return 1;
	return 0;
}
#endif

void gui_image_rgba_to_bgra(uint32_t*dest,const uint8_t*source,size_t count){
#if defined(__aarch64__)
	static int selected=-1;
	int backend=__atomic_load_n(&selected,__ATOMIC_RELAXED);
	if(backend<0){
		backend=(int)image_backend_select();
		__atomic_store_n(&selected,backend,__ATOMIC_RELAXED);
	}
	if(backend==2&&count>=64){
		gui_image_rgba_to_bgra_sve2(dest,source,count);
		return;
	}
	if(backend==1&&count>=4){
		gui_image_rgba_to_bgra_neon(dest,source,count);
		return;
	}
#endif
	gui_image_rgba_to_bgra_c(dest,source,count);
}
