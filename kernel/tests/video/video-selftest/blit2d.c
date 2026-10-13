/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "video-selftest-private.h"

void test_blit2d_engine(void){
	uint8_t buffer[64];
	screen scr;
	area dirty={{1,1},{3,3}};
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
	check(blit2d_engine_available(),"the built-in RGA-style blit2d engine registers at boot");
	engine=blit2d_engine_get(BLIT2D_ENGINE_RGA);
	check(engine&&engine->ops&&engine->ops->compose&&engine->ops->fill,"the RGA engine exposes compose and fill ops");
	memzero(buffer,sizeof(buffer));
	screen_init(&scr,buffer,sizeof(buffer),4,4,16,FORMAT_ARGB8888);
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
}
