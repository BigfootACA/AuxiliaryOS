/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "video-selftest-private.h"
#undef TAG
#include "../../../drivers/interaction/display/core/display/display-core.h"
#undef TAG
#define TAG "video-test"

#define ROTATION_WIDTH 4U
#define ROTATION_HEIGHT 2U
#define ROTATION_BYTES 4U

/* A distinct, non-zero first byte for every logical pixel. */
static uint8_t rotation_mark(size_t x,size_t y){
	return (uint8_t)(0x10U*(x+1U)+y+1U);
}

/* The logical pixel a scanout pixel shows, written out per rotation. */
static void rotation_expected_source(uint32_t rotation,size_t sx,size_t sy,size_t*x,size_t*y){
	const size_t width=rotation==90||rotation==270?ROTATION_HEIGHT:ROTATION_WIDTH;
	const size_t height=rotation==90||rotation==270?ROTATION_WIDTH:ROTATION_HEIGHT;
	switch(rotation){
	case 90:*x=sy,*y=height-1U-sx;break;
	case 180:*x=width-1U-sx,*y=height-1U-sy;break;
	case 270:*x=width-1U-sy,*y=sx;break;
	default:*x=sx,*y=sy;break;
	}
}

static bool rotation_scanout_matches(const uint8_t*scanout,uint32_t rotation){
	for(size_t sy=0;sy<ROTATION_HEIGHT;sy++)for(size_t sx=0;sx<ROTATION_WIDTH;sx++){
		size_t x,y;
		rotation_expected_source(rotation,sx,sy,&x,&y);
		if(scanout[(sy*ROTATION_WIDTH+sx)*ROTATION_BYTES]!=rotation_mark(x,y))return false;
	}
	return true;
}

static void rotation_fill_layer(uint8_t*layer,size_t width,size_t height){
	memzero(layer,width*height*ROTATION_BYTES);
	for(size_t y=0;y<height;y++)for(size_t x=0;x<width;x++){
		uint8_t*pixel=layer+(y*width+x)*ROTATION_BYTES;
		pixel[0]=rotation_mark(x,y),pixel[3]=0xff;
	}
}

static void test_display_rotation_case(uint32_t rotation){
	const bool swap=rotation==90||rotation==270;
	const size_t width=swap?ROTATION_HEIGHT:ROTATION_WIDTH,height=swap?ROTATION_WIDTH:ROTATION_HEIGHT;
	uint8_t scanout[ROTATION_WIDTH*ROTATION_HEIGHT*ROTATION_BYTES]={0};
	uint8_t picture[ROTATION_WIDTH*ROTATION_HEIGHT*ROTATION_BYTES];
	size_t logical_width=0,logical_height=0;
	uint32_t reported=UINT32_MAX;
	display_layer*layer=NULL;
	area corner,mapped;
	display_test_state test={
		.modes={{
			.id=0,.width=ROTATION_WIDTH,.height=ROTATION_HEIGHT,
			.stride=ROTATION_WIDTH*ROTATION_BYTES,.buffer_length=sizeof(scanout),
			.format=FORMAT_RGBA8888,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	display_layer_state state={.opacity=255,.visible=true,.opaque=true};
	char name[96];
	rotation_fill_layer(picture,width,height);
	check(display_device_set_rotation(&test.display,rotation)==0&&
		display_device_init(&test.display,&dev,scanout,sizeof(scanout),test.modes,1,0)==0,
		"a test output takes a described rotation before it registers");
	if(!test.display.registered)return;
	snprintf(name,sizeof(name),"rotation %u reports itself and a %zux%zu logical size",
		(unsigned)rotation,width,height);
	check(display_get_rotation(&dev,&reported)==0&&reported==rotation&&
		display_get_logical_size(&dev,&logical_width,&logical_height)==0&&
		logical_width==width&&logical_height==height,name);
	/* The logical top-left pixel lands where the turn takes the picture's corner. */
	corner=(area){{0,0},{1,1}};
	{
		size_t sx=rotation==90?ROTATION_WIDTH-1U:rotation==180?ROTATION_WIDTH-1U:0;
		size_t sy=rotation==180?ROTATION_HEIGHT-1U:rotation==270?ROTATION_HEIGHT-1U:0;
		snprintf(name,sizeof(name),"rotation %u maps the logical origin to scanout %zu,%zu",
			(unsigned)rotation,sx,sy);
		check(display_area_to_scanout(&test.display,&corner,&mapped)&&
			mapped.s.x==sx&&mapped.s.y==sy&&mapped.d.x==sx+1U&&mapped.d.y==sy+1U,name);
	}
	check(display_layer_create_with_state(&dev,&layer,UINT32_MAX,picture,sizeof(picture),
		width,height,width*ROTATION_BYTES,FORMAT_RGBA8888,&state)==0&&display_refresh(&dev)==0,
		"a full-output layer composes on a rotated output");
	snprintf(name,sizeof(name),"rotation %u turns every logical pixel to its scanout position",
		(unsigned)rotation);
	check(rotation_scanout_matches(scanout,rotation),name);
	check(test.flushed.s.x==0&&test.flushed.s.y==0&&
		test.flushed.d.x==ROTATION_WIDTH&&test.flushed.d.y==ROTATION_HEIGHT,
		"the driver flushes the scanout area of the composed picture");
	if(layer)(void)display_layer_destroy(layer);
	display_test_release(&test.display);
}

static void test_display_rotation_override(void){
	uint8_t scanout[ROTATION_WIDTH*ROTATION_HEIGHT*ROTATION_BYTES]={0};
	size_t width=0,height=0;
	uint32_t reported=UINT32_MAX;
	display_test_state test={
		.modes={{
			.id=0,.width=ROTATION_WIDTH,.height=ROTATION_HEIGHT,
			.stride=ROTATION_WIDTH*ROTATION_BYTES,.buffer_length=sizeof(scanout),
			.format=FORMAT_RGBA8888,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	if(display_device_init(&test.display,&dev,scanout,sizeof(scanout),test.modes,1,0)!=0){
		check(false,"a test output registers for the rotation setting");
		return;
	}
	check(display_set_rotation_override(&dev,true,90)==0&&display_get_rotation(&dev,&reported)==0&&
		reported==90&&display_get_logical_size(&dev,&width,&height)==0&&
		width==ROTATION_HEIGHT&&height==ROTATION_WIDTH,
		"a rotation setting replaces the described rotation and swaps the logical size");
	check(display_set_rotation_override(&dev,true,45)==EINVAL&&display_get_rotation(&dev,&reported)==0&&
		reported==90,"a rotation setting other than 0/90/180/270 is refused");
	check(display_device_set_rotation(&test.display,180)==0&&display_get_rotation(&dev,&reported)==0&&
		reported==90,"a new described rotation stays behind an active setting");
	check(display_set_rotation_override(&dev,false,0)==0&&display_get_rotation(&dev,&reported)==0&&
		reported==180&&display_get_logical_size(&dev,&width,&height)==0&&
		width==ROTATION_WIDTH&&height==ROTATION_HEIGHT,
		"clearing the setting restores the described rotation");
	display_test_release(&test.display);
}

void test_display_rotation(void){
	static const uint32_t rotations[]={0,90,180,270};
	for(size_t i=0;i<ARRAY_SIZE(rotations);i++)test_display_rotation_case(rotations[i]);
	test_display_rotation_override();
}
