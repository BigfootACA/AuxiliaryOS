/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<gui/gfx2d-client.h>
#include<lvgl.h>
#include<draw/sw/blend/lv_draw_sw_blend_private.h>
#include<draw/sw/blend/lv_draw_sw_blend_to_argb8888.h>
#include<stdio.h>
#include<stdlib.h>
#include<time.h>
#include<string.h>

static uint64_t now(void){
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC,&ts);
	return (uint64_t)ts.tv_sec*1000000000U+ts.tv_nsec;
}

int main(void){
	gui_window_client client;
	gui_gfx_bo bo={0},src={0};
	gui_gfx2d_list list={0};
	uint64_t seq;
	unsigned sizes[]={64,128,181,256,512,1024};
	uint8_t*reference=NULL;
	int r=1;
	gui_window_client_init(&client);
	lv_init();
	if(gui_window_client_open(&client,0)<0||
		gui_gfx2d_bo_create(&client,1024,1024,0,FORMAT_BGRA8888,&bo)<0||
		gui_gfx2d_bo_create(&client,1024,1024,0,FORMAT_BGRA8888,&src)<0)goto out;
	if(!(reference=malloc(src.stride*src.height)))goto out;
	for(unsigned op=0;op<3;op++)for(unsigned n=0;n<sizeof(sizes)/sizeof(sizes[0]);n++){
		memset(src.cpu,op==2?128:255,src.stride*src.height);
		memcpy(reference,src.cpu,src.stride*src.height);
		memset(bo.cpu,255,bo.stride*bo.height);
		unsigned side=sizes[n];
		const char*name=op==2?"layer":op?"image":"fill";
		struct gfx2d_cmd cmd={.op=op==2?GFX2D_BLEND:op?GFX2D_COPY:GFX2D_FILL,.src=op?src.id:0,
			.dst=bo.id,.to={0,0,side,side},.from={0,0,side,side},.argb=0xff274e95,.alpha=255};
		gui_gfx2d_reset(&list);
		if(gui_gfx2d_record(&list,&cmd)<0)goto out;
		uint64_t start=now();
		for(unsigned i=0;i<50;i++)
			if(gui_gfx2d_submit(&client,&list,NULL,0,&seq)<0||gui_gfx2d_wait(&client,seq,-1)<0)goto out;
		uint64_t gfx=now()-start;
		start=now();
		for(unsigned i=0;i<50;i++){
			if(op){
				lv_draw_sw_blend_image_dsc_t d={.dest_buf=bo.cpu,.dest_w=side,.dest_h=side,
					.dest_stride=bo.stride,.src_buf=src.cpu,.src_stride=src.stride,
					.src_color_format=LV_COLOR_FORMAT_ARGB8888,.opa=255,.blend_mode=LV_BLEND_MODE_NORMAL};
				lv_draw_sw_blend_image_to_argb8888(&d);
			}else{
				lv_draw_sw_blend_fill_dsc_t d={.dest_buf=bo.cpu,.dest_w=side,.dest_h=side,
					.dest_stride=bo.stride,.color=lv_color_hex(0x274e95),.opa=255};
				lv_draw_sw_blend_color_to_argb8888(&d);
			}
		}
		printf("gfx2d-bench: %s pixels=%u gfx_ns=%llu sw_ns=%llu\n",name,side*side,
			(unsigned long long)(gfx/50),(unsigned long long)((now()-start)/50));
		if(op){
			start=now();
			for(unsigned i=0;i<50;i++){
				for(unsigned y=0;y<side;y++)
					if(memcmp((uint8_t*)src.cpu+y*src.stride,reference+y*src.stride,side*4))goto out;
				if(gui_gfx2d_submit(&client,&list,NULL,0,&seq)<0||gui_gfx2d_wait(&client,seq,-1)<0)goto out;
			}
			printf("gfx2d-bench: checked %s pixels=%u gfx_ns=%llu\n",name,side*side,
				(unsigned long long)((now()-start)/50));
			start=now();
			for(unsigned i=0;i<20;i++){
				gui_gfx_bo transient={0};
				if(gui_gfx2d_bo_create(&client,side,side,0,FORMAT_BGRA8888,&transient)<0)goto out;
				for(unsigned y=0;y<side;y++)
					memcpy((uint8_t*)transient.cpu+y*transient.stride,
						(uint8_t*)src.cpu+y*src.stride,side*4);
				cmd.src=transient.id;
				gui_gfx2d_reset(&list);
				if(gui_gfx2d_record(&list,&cmd)<0||gui_gfx2d_submit(&client,&list,NULL,0,&seq)<0||
					gui_gfx2d_wait(&client,seq,-1)<0)goto out;
				if(gui_gfx2d_bo_release(&client,&transient)<0)goto out;
			}
			printf("gfx2d-bench: staged %s pixels=%u gfx_ns=%llu\n",name,side*side,
				(unsigned long long)((now()-start)/20));
		}
	}
	r=0;
out:
	if(r)perror("gfx2d-bench");
	free(reference);
	if(src.id)(void)gui_gfx2d_bo_release(&client,&src);
	if(bo.id)(void)gui_gfx2d_bo_release(&client,&bo);
	gui_gfx2d_fini(&list);
	(void)gui_window_client_close(&client);
	lv_deinit();
	return r;
}
