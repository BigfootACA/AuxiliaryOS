/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<lvgl.h>
#include<draw/sw/blend/lv_draw_sw_blend_private.h>
#include<draw/sw/blend/lv_draw_sw_blend_to_argb8888.h>
#include<stdio.h>
#include<string.h>
#include<time.h>
#include"../image-pixels.h"
#if defined(__aarch64__)
#include<sys/auxv.h>
#include<asm/hwcap.h>
#endif

extern void aux_reference_fill(lv_draw_sw_blend_fill_dsc_t*dsc);
extern void aux_reference_image(lv_draw_sw_blend_image_dsc_t*dsc);

static uint64_t now(void){
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC,&ts);
	return (uint64_t)ts.tv_sec*1000000000U+ts.tv_nsec;
}

static uint8_t image_source[16384];
static uint32_t image_scalar[4096],image_neon[4096],image_vector[4096];

int main(void){
	uint8_t src[1024],mask[256],ref[1024],out[1024];
	unsigned failed=0,checks=0;
	const unsigned lengths[]={1,3,4,5,17,63};
	lv_init();
	for(unsigned i=0;i<sizeof(src);i++)src[i]=(i*79+17)&255;
	for(unsigned i=0;i<sizeof(mask);i++)mask[i]=(i*59+3)&255;
	for(unsigned length=0;length<64;length++){
		memset(ref,0xa5,sizeof(ref));
		memset(out,0xa5,sizeof(out));
		gui_image_rgba_to_bgra_c((uint32_t*)ref,src,length);
		gui_image_rgba_to_bgra((uint32_t*)out,src,length);
		checks++,failed+=memcmp(ref,out,sizeof(ref))!=0;
#if defined(__aarch64__)
		if(getauxval(AT_HWCAP2)&HWCAP2_SVE2){
			memset(out,0xa5,sizeof(out));
			gui_image_rgba_to_bgra_sve2((uint32_t*)out,src,length);
			checks++,failed+=memcmp(ref,out,sizeof(ref))!=0;
		}
#endif
	}
	for(unsigned length=0;length<sizeof(lengths)/sizeof(lengths[0]);length++)
	for(unsigned alpha=0;alpha<256;alpha++)
	for(unsigned masked=0;masked<2;masked++)
	for(unsigned transparent=0;transparent<2;transparent++){
		for(unsigned i=0;i<sizeof(ref);i++)ref[i]=out[i]=(i*31+9)&255;
		if(!transparent)for(unsigned i=3;i<sizeof(ref);i+=4)ref[i]=out[i]=255;
		lv_draw_sw_blend_fill_dsc_t a={.dest_buf=ref,.dest_w=lengths[length],.dest_h=3,
			.dest_stride=272,.mask_buf=masked?mask:NULL,.mask_stride=70,
			.color=lv_color_hex(0x274e95),.opa=alpha},b=a;
		b.dest_buf=out;
		aux_reference_fill(&a);
		lv_draw_sw_blend_color_to_argb8888(&b);
		checks++,failed+=memcmp(ref,out,sizeof(ref))!=0;
		lv_draw_sw_blend_image_dsc_t c={.dest_buf=ref,.dest_w=lengths[length],.dest_h=3,
			.dest_stride=272,.mask_buf=masked?mask:NULL,.mask_stride=70,.opa=alpha,
			.src_buf=src,.src_stride=272,.src_color_format=LV_COLOR_FORMAT_ARGB8888,
			.blend_mode=LV_BLEND_MODE_NORMAL},d=c;
		d.dest_buf=out;
		aux_reference_image(&c);
		lv_draw_sw_blend_image_to_argb8888(&d);
		checks++,failed+=memcmp(ref,out,sizeof(ref))!=0;
	}
	static uint32_t pixels[512*128];
	lv_draw_sw_blend_fill_dsc_t fill={.dest_buf=pixels,.dest_w=512,.dest_h=128,
		.dest_stride=2048,.color=lv_color_hex(0x274e95),.opa=127};
	memset(pixels,255,sizeof(pixels));
	uint64_t start=now();
	for(unsigned i=0;i<100;i++)aux_reference_fill(&fill);
	uint64_t scalar=now()-start;
	start=now();
	for(unsigned i=0;i<100;i++)lv_draw_sw_blend_color_to_argb8888(&fill);
	printf("gui-simd-selftest: fill C=%llu ns NEON=%llu ns\n",
		(unsigned long long)scalar,(unsigned long long)(now()-start));
	for(unsigned i=0;i<sizeof(image_source);i++)image_source[i]=i*17+31;
	start=now();
	for(unsigned i=0;i<100;i++)gui_image_rgba_to_bgra_c(image_scalar,image_source,4096);
	scalar=now()-start;
	start=now();
	for(unsigned i=0;i<100;i++)gui_image_rgba_to_bgra_neon(image_neon,image_source,4096);
	uint64_t neon=now()-start;
	printf("gui-simd-selftest: rgba C=%llu ns NEON=%llu ns equal=%u\n",
		(unsigned long long)(scalar/100),(unsigned long long)(neon/100),
		!memcmp(image_scalar,image_neon,sizeof(image_scalar)));
#if defined(__aarch64__)
	if(getauxval(AT_HWCAP2)&HWCAP2_SVE2){
		start=now();
		for(unsigned i=0;i<100;i++)gui_image_rgba_to_bgra_sve2(image_vector,image_source,4096);
		uint64_t sve=now()-start;
		printf("gui-simd-selftest: rgba SVE2=%llu ns equal=%u\n",
			(unsigned long long)(sve/100),!memcmp(image_scalar,image_vector,sizeof(image_scalar)));
	}
#endif
	printf("gui-simd-selftest: %u checks, %u failed\n",checks,failed);
	lv_deinit();
	return failed?1:0;
}
