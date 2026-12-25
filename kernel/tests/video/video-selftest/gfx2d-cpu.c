/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"video-selftest-private.h"
#include<kernel/interaction/display/gfx2d.h>
#include<kernel/video/pixel-ops.h>
#include<kernel/video/bootlogo.h>
#include<kernel/time/timer.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/page.h>
#include"../../../video/bootlogo/bootlogo-private.h"

static void test_pixel_rows(void){
	uint8_t source[1056],reference[1056],actual[1056];
	const size_t lengths[]={0,1,3,4,5,63,64,65,257};
	bool same=true;
	for(size_t i=0;i<sizeof(source);i++)source[i]=(i*73+i/4+19)&255;
	for(unsigned byte=0;byte<4&&same;byte++)
	for(unsigned alpha=0;alpha<256&&same;alpha++)
	for(unsigned offset=0;offset<4&&same;offset++)
	for(unsigned has=0;has<2&&same;has++)
	for(size_t n=0;n<ARRAY_SIZE(lengths)&&same;n++){
		for(size_t i=0;i<sizeof(actual);i++)actual[i]=reference[i]=(i*31+11)&255;
		pixel_blend32_c(reference+offset,source+offset,lengths[n],byte,has,alpha);
		pixel_blend32(actual+offset,source+offset,lengths[n],byte,has,alpha);
		same=!memcmp(actual,reference,sizeof(actual));
	}
	check(same,"gfx2d SIMD blend matches C for all opacities, channel orders, tails and unaligned guards");
	for(unsigned offset=0;offset<4&&same;offset++)
	for(size_t n=0;n<ARRAY_SIZE(lengths)&&same;n++){
		memset(actual,0xa5,sizeof(actual));
		memset(reference,0xa5,sizeof(reference));
		pixel_fill32_c(reference+offset,0x5317a9c3,lengths[n]);
		pixel_fill32(actual+offset,0x5317a9c3,lengths[n]);
		same=!memcmp(actual,reference,sizeof(actual));
	}
	check(same,"gfx2d SIMD fill matches C without changing row guards");
	for(unsigned offset=0;offset<4&&same;offset++)
	for(size_t n=0;n<ARRAY_SIZE(lengths)&&same;n++){
		memset(actual,0xa5,sizeof(actual));
		memset(reference,0xa5,sizeof(reference));
		pixel_fill16_c(reference+offset,0xa9c3,lengths[n]);
		pixel_fill16(actual+offset,0xa9c3,lengths[n]);
		same=!memcmp(actual,reference,sizeof(actual));
	}
	check(same,"gfx2d SIMD 16-bit fill matches C without changing row guards");
	for(unsigned offset=0;offset<4&&same;offset++)
	for(size_t n=0;n<ARRAY_SIZE(lengths)&&same;n++){
		memset(actual,0xa5,sizeof(actual));
		memset(reference,0xa5,sizeof(reference));
		memcpy(reference+offset,source+offset,lengths[n]*4);
		pixel_copy(actual+offset,source+offset,lengths[n]*4);
		same=!memcmp(actual,reference,sizeof(actual));
	}
	check(same,"gfx2d SIMD copy matches C with aligned and unaligned row tails");
	log_debug("gfx2d pixel backend: %s",pixel_simd_available()?"NEON":"C");
}

static void test_bootlogo_mask(void){
	bootlogo_masks masks={0};
	bootlogo_art art;
	uint32_t*frame=NULL,*reference=NULL,*mask=NULL;
	bool same=true,covered=false;
	int r;
	if(!(frame=malloc(64U*64U*sizeof(*frame)))||!(reference=malloc(64U*64U*sizeof(*reference)))||
		!(mask=malloc(64U*64U*sizeof(*mask)))){
		free(frame),free(reference),free(mask);
		check(false,"boot logo mask test allocates frames");
		return;
	}
	r=bootlogo_masks_build(&masks,bootlogo_data,bootlogo_data_len,64);
	if(!r){
		art=(bootlogo_art){.masks=&masks,.pose={.x=32<<16,.y=32<<16,.side=64<<16,.alpha=256,.clip_left=BOOTLOGO_NO_CLIP}};
		bootlogo_compose(frame,64,0,0,64,64,&art,1,BOOTLOGO_BACKGROUND);
		bootlogo_compose_c(reference,64,0,0,64,64,&art,1,BOOTLOGO_BACKGROUND);
		r=bootlogo_render_mask(mask,64*4U,0,0,64,64,&art,0);
		for(size_t i=0;i<64U*64U;i++){
			if(mask[i]>>24)covered=true;
			if(frame[i]!=reference[i])same=false;
			if((mask[i]>>24)==255&&frame[i]!=(mask[i]|0xff000000U))same=false;
		}
	}
	bootlogo_masks_free(&masks);
	free(frame),free(reference),free(mask);
	check(!r&&covered&&same,"boot logo alpha masks match opaque composed pixels");
}

static bool device_bytes_equal(
	const volatile uint8_t*at,const uint8_t*expected,size_t size
){
	for(size_t i=0;i<size;i++)if(at[i]!=expected[i]){
		log_error(
			"pixel device mismatch at %zu: got %02x expected %02x",
			i,at[i],expected[i]
		);
		return false;
	}
	return true;
}

static void test_pixel_device_mapping(void){
	page*device_page=alloc_page(),*normal_page=alloc_page();
	uint8_t source[512],reference[512];
	memory_map_flags device={.num=MEM_FLAG_RW};
	memory_map_flags framebuffer={.num=MEM_FLAG_RW|MEM_FLAG_UNCACHED};
	uint8_t*mapped=NULL,*normal=NULL;
	bool copied=false,moved=false,filled32=true,filled16=true;
	bool blended=true,normal_ok=false;
	if(!device_page||!normal_page){
		if(device_page)free_page(device_page);
		if(normal_page)free_page(normal_page);
		check(false,"pixel device test allocates its alias pages");
		return;
	}
	for(size_t i=0;i<sizeof(source);i++)source[i]=(uint8_t)(i*37U+11U);
	/* Drop any cacheable lines left by earlier use before the aliases exist. */
	cache_wb_inv_data(page_to_virt(device_page),PAGE_SIZE);
	if((mapped=vmap_phys(page_to_phys(device_page),PAGE_SIZE,MEM_MMIO,device))){
		check(
			!mm_virt_is_normal(mapped,PAGE_SIZE),
			"an MMIO alias is not Normal memory"
		);
		pixel_copy(mapped+1,source+3,257);
		cache_wb_inv_data(mapped,PAGE_SIZE);
		copied=device_bytes_equal(mapped+1,source+3,257);
		memcpy(reference,source,sizeof(reference));
		memmove(reference+101,reference+99,64);
		pixel_copy(mapped+256,source,sizeof(source));
		pixel_move(mapped+357,mapped+355,64);
		cache_wb_inv_data(mapped,PAGE_SIZE);
		moved=device_bytes_equal(mapped+357,reference+101,64);
		memset(reference,0,sizeof(reference));
		pixel_fill32_c(reference,0x5317a9c3,4);
		pixel_fill32(mapped+305,0x5317a9c3,4);
		cache_wb_inv_data(mapped,PAGE_SIZE);
		filled32=device_bytes_equal(mapped+305,reference,16);
		memset(reference,0,sizeof(reference));
		pixel_fill16_c(reference,0xa9c3,8);
		pixel_fill16(mapped+513,0xa9c3,8);
		cache_wb_inv_data(mapped,PAGE_SIZE);
		filled16=device_bytes_equal(mapped+513,reference,16);
		for(size_t i=0;i<sizeof(reference);i++)
			reference[i]=(uint8_t)(i*19U);
		pixel_copy(mapped+600,reference,sizeof(reference));
		pixel_blend32_c(reference+1,source+2,40,2,true,173);
		pixel_blend32(mapped+601,source+2,40,2,true,173);
		cache_wb_inv_data(mapped,PAGE_SIZE);
		blended=device_bytes_equal(mapped+601,reference+1,160);
		vfree(mapped);
	}
	cache_wb_inv_data(page_to_virt(normal_page),PAGE_SIZE);
	if((normal=vmap_phys(
		page_to_phys(normal_page),PAGE_SIZE,MEM_RESERVED,framebuffer
	))){
		memset(reference,0,sizeof(reference));
		pixel_copy(normal+1,source+3,257);
		cache_wb_inv_data(normal,PAGE_SIZE);
		normal_ok=mm_virt_is_normal(normal,PAGE_SIZE)&&
			device_bytes_equal(normal+1,source+3,257);
		vfree(normal);
	}
	free_page(device_page);
	free_page(normal_page);
	check(copied,"unaligned copy through an MMIO alias uses safe accesses");
	check(moved,"overlapping moves through an MMIO alias use safe accesses");
	check(
		filled32&&filled16,
		"pixel fills through an MMIO alias use safe accesses"
	);
	check(blended,"pixel blending through an MMIO alias uses safe accesses");
	check(
		normal_ok,
		"a write-combined firmware framebuffer accepts unaligned copies"
	);
}

void test_gfx2d_cpu(void){
	const color_format formats[]={FORMAT_ARGB8888,FORMAT_ABGR8888,
		FORMAT_BGRA8888,FORMAT_RGBA8888,FORMAT_RGB565,FORMAT_ARGB2101010};
	bool same=true;
	test_pixel_rows();
	test_bootlogo_mask();
	test_pixel_device_mapping();
	for(size_t f=0;f<ARRAY_SIZE(formats)&&same;f++){
		gfx_bo*src=NULL,*dst=NULL,*ref=NULL;
		size_t bytes=color_format_bytes(formats[f]),stride=67*bytes+7;
		int r=gfx_bo_create(67,9,stride,formats[f],&src);
		if(!r)r=gfx_bo_create(67,9,stride,formats[f],&dst);
		if(!r)r=gfx_bo_create(67,9,stride,formats[f],&ref);
		if(r){same=false;goto out;}
		for(size_t i=0;i<src->size;i++)((uint8_t*)src->cpu)[i]=(i*73+i/4)&255;
		for(unsigned op=GFX2D_FILL;op<=GFX2D_BLEND&&same;op++)
		for(unsigned alpha=0;alpha<256&&same;alpha++){
			gfx2d_op actual={.src=op==GFX2D_FILL?NULL:src,.dst=dst,
				.cmd={.op=op,.from={1,1,65,7},.to={1,1,65,7},
					.argb=0x471bc593,.alpha=alpha}};
			gfx2d_op expected=actual;
			expected.dst=ref;
			memset(dst->cpu,0xff,dst->size);
			memset(ref->cpu,0xff,ref->size);
			same=!gfx2d_cpu_exec_c(&expected)&&!gfx2d_cpu_exec(&actual)&&
				!memcmp(dst->cpu,ref->cpu,dst->size);
		}
out:
		gfx_bo_put(src),gfx_bo_put(dst),gfx_bo_put(ref);
	}
	check(same,"gfx2d CPU fast paths match scalar execution with padded stride and clipped rectangles");
	/* Blending takes a source of another format, of other pixel sizes too. */
	for(size_t f=0;f<ARRAY_SIZE(formats)&&same;f++){
		gfx_bo*src=NULL,*dst=NULL,*ref=NULL;
		size_t stride=67*color_format_bytes(formats[f])+7;
		int r=gfx_bo_create(67,9,stride,formats[f],&src);
		if(!r)r=gfx_bo_create(67,9,67*4+7,FORMAT_ARGB8888,&dst);
		if(!r)r=gfx_bo_create(67,9,67*4+7,FORMAT_ARGB8888,&ref);
		if(!r){
			gfx2d_op actual={.src=src,.dst=dst,
				.cmd={.op=GFX2D_BLEND,.from={1,1,65,7},.to={1,1,65,7},.alpha=255}};
			gfx2d_op expected=actual;
			expected.dst=ref;
			for(size_t i=0;i<src->size;i++)((uint8_t*)src->cpu)[i]=(i*73+i/4)&255;
			memset(dst->cpu,0xff,dst->size);
			memset(ref->cpu,0xff,ref->size);
			r=gfx2d_cpu_exec_c(&expected)?:gfx2d_cpu_exec(&actual);
			same=!r&&!memcmp(dst->cpu,ref->cpu,dst->size);
		}
		if(r)same=false;
		gfx_bo_put(src),gfx_bo_put(dst),gfx_bo_put(ref);
	}
	check(same,"gfx2d blending reads the source in its own format");
	gfx_bo*scale_src=NULL,*scale_ref=NULL,*scale_dst=NULL;
	int r=gfx_bo_create(67,9,67*4,FORMAT_BGRA8888,&scale_src);
	if(!r)r=gfx_bo_create(132,13,132*4+4,FORMAT_BGRA8888,&scale_ref);
	if(!r)r=gfx_bo_create(132,13,132*4+4,FORMAT_BGRA8888,&scale_dst);
	if(!r){
		for(size_t i=0;i<scale_src->size;i++)((uint8_t*)scale_src->cpu)[i]=(i*31+19)&255;
		for(unsigned width=1;width<=132&&same;width++){
			memset(scale_ref->cpu,0xa5,scale_ref->size);
			memset(scale_dst->cpu,0xa5,scale_dst->size);
			gfx2d_op op={.src=scale_src,.dst=scale_ref,
				.cmd={.op=GFX2D_SCALE,.from={1,0,64,9},.to={0,0,width,13}}};
			r=gfx2d_cpu_exec_c(&op);
			op.dst=scale_dst;
			if(!r)r=gfx2d_cpu_exec(&op);
			same=!r&&!memcmp(scale_ref->cpu,scale_dst->cpu,scale_ref->size);
		}
	}
	check(!r&&same,"nearest scaling matches C for every width, decimation, enlargement and padded tails");
	if(!r){
		gfx2d_op op={.src=scale_src,.dst=scale_ref,
			.cmd={.op=GFX2D_SCALE,.from={1,0,64,9},.to={0,0,128,13}}};
		uint64_t start=timer_read_tick();
		for(unsigned i=0;i<100;i++)(void)gfx2d_cpu_exec_c(&op);
		uint64_t scalar=timer_read_tick()-start;
		op.dst=scale_dst;
		start=timer_read_tick();
		for(unsigned i=0;i<100;i++)(void)gfx2d_cpu_exec(&op);
		log_debug("gfx2d scale ticks: C=%llu SIMD=%llu frequency=%llu",
			(unsigned long long)scalar,(unsigned long long)(timer_read_tick()-start),
			(unsigned long long)timer_read_freq());
	}
	gfx_bo_put(scale_src),gfx_bo_put(scale_ref),gfx_bo_put(scale_dst);
}
