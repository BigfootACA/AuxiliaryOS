/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "video-selftest-private.h"

void test_blit2d_engine(void){
	uint8_t buffer[64];
	uint8_t expected[64];
	uint8_t source[64];
	screen scr;
	screen reference;
	area dirty={{1,1},{3,3}};
	area crop_dirty={{0,0},{4,4}};
	display_layer_view layers[1];
	display_layer_state state={
		.x=0,
		.y=0,
		.z=0,
		.opacity=255,
		.visible=true,
		.opaque=true,
	};
	blit2d_engine*engine;
	uint32_t background;
	check(blit2d_engine_available(),"the built-in RGA-style blit2d engine registers at boot");
	engine=blit2d_engine_get(BLIT2D_ENGINE_RGA);
	check(engine&&engine->ops&&engine->ops->compose&&engine->ops->fill,"the RGA engine exposes compose and fill ops");
	memzero(buffer,sizeof(buffer));
	screen_init(&scr,buffer,sizeof(buffer),4,4,16,FORMAT_ARGB8888);
	int background_result=color_gen_pixel(
		scr.format,color_gen_argb(255,0,0,0),&background
	);
	check(
		blit2d_fill(&scr,&dirty,color_gen_argb(255,255,0,0))==0&&
			buffer[20]==0xff&&buffer[21]==0xff&&buffer[22]==0&&buffer[23]==0,
		"blit2d fill writes ARGB8888 pixels into the target buffer"
	);
	memzero(buffer,sizeof(buffer));
	layers[0]=(display_layer_view){
		.info={
			.state=state,
			.width=2,
			.height=2,
			.stride=8,
			.format=FORMAT_ARGB8888,
			.buffer_size=16,
		},
		.buffer=(uint8_t[]){0,0,255,255,0,0,255,255,0,0,255,255,0,0,255,255},
	};
	check(
		blit2d_compose(&scr,layers,1,&dirty)==0&&
			buffer[20]==0&&buffer[21]==0&&buffer[22]==0xff&&buffer[23]==0xff,
		"blit2d compose performs fast opaque same-format blits"
	);
	for(size_t y=0;y<4;y++)for(size_t x=0;x<4;x++){
		uint32_t pixel=x<2&&y<2?0xffff0000U:0xff00ff00U;
		memcpy(source+y*16+x*4,&pixel,sizeof(pixel));
	}
	layers[0].info.width=4;
	layers[0].info.height=4;
	layers[0].info.stride=16;
	layers[0].info.buffer_size=64;
	layers[0].info.state.x=0;
	layers[0].info.state.y=0;
	layers[0].info.geometry=(display_layer_geometry){
		.source_width=2,.source_height=2,
		.destination_width=2,.destination_height=2,
	};
	layers[0].buffer=source;
	const char*names[]={BLIT2D_ENGINE_QCOM_ROT,BLIT2D_ENGINE_RGA};
	for(size_t i=0;i<ARRAY_SIZE(names);i++){
		uint32_t first,middle,last;
		engine=blit2d_engine_get(names[i]);
		memzero(buffer,sizeof(buffer));
		int r=engine&&engine->ops&&engine->ops->compose?
			engine->ops->compose(engine,&scr,layers,1,&crop_dirty):ENODEV;
		memcpy(&first,buffer,sizeof(first));
		memcpy(&middle,buffer+20,sizeof(middle));
		memcpy(&last,buffer+60,sizeof(last));
		check(!background_result&&!r&&first==0xffff0000U&&middle==0xffff0000U&&
			last==background,
			i?"the RGA compose copies only a zero-origin source crop":
			  "the rotator compose copies only a zero-origin source crop");
	}
	for(size_t y=0;y<4;y++)for(size_t x=0;x<4;x++){
		uint32_t pixel=y==3&&(x==0||x==3)?0:0xffff0000U;
		memcpy(source+y*16+x*4,&pixel,sizeof(pixel));
	}
	layers[0].info.state.corner_radius=1;
	layers[0].info.geometry=(display_layer_geometry){0};
	for(size_t i=0;i<ARRAY_SIZE(names);i++){
		engine=blit2d_engine_get(names[i]);
		int r=engine&&engine->ops&&engine->ops->compose?
			engine->ops->compose(engine,&scr,layers,1,&crop_dirty):ENODEV;
		check(r==ENOTSUP,
			i?"the RGA engine declines rounded fallback composition":
			  "the rotator engine declines rounded fallback composition");
	}
	memset(buffer,0xa5,sizeof(buffer));
	memset(expected,0xa5,sizeof(expected));
	screen_init(&reference,expected,sizeof(expected),4,4,16,FORMAT_ARGB8888);
	int reference_result=display_software_compose(&reference,layers,1,&crop_dirty);
	int compose_result=blit2d_compose(&scr,layers,1,&crop_dirty);
	check(!reference_result&&!compose_result&&
		!memcmp(buffer,expected,sizeof(buffer)),
		"blit2d rounded fallback matches the software compositor");
}
