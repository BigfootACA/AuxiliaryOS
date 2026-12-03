/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "display-safe-area-selftest"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/interaction/display/display.h>
#include<kernel/tests/selftest.h>
#include<kernel/video/color.h>

static unsigned failed;

static void check(bool good,const char*what){
	if(good)log_debug("PASS: %s",what);
	else log_error("FAIL: %s",what),failed++;
}

typedef struct display_safe_area_layer_fixture{
	display_device display;
	display_mode mode;
	device dev;
	uint8_t output[32U*32U*4U];
	uint8_t ordinary[16U*16U*4U];
	uint8_t trusted[32U*32U*4U];
	unsigned flushes;
}display_safe_area_layer_fixture;

static int display_safe_area_layer_flush(device*dev,const area*dirty){
	display_safe_area_layer_fixture*fixture=dev?dev->data:NULL;
	if(!fixture||!dirty)return EINVAL;
	fixture->flushes++;
	return 0;
}

static int display_safe_area_layer_set_mode(device*dev,const display_mode*mode){
	(void)dev;
	(void)mode;
	return 0;
}

static const display_ops display_safe_area_layer_ops={
	.set_mode=display_safe_area_layer_set_mode,
	.flush=display_safe_area_layer_flush,
};

static display_driver display_safe_area_layer_driver={
	.driver={
		.id="display-safe-area-layer-selftest",
		.name="Display safe-area layer self test",
		.type=DRIVER_DISPLAY,
	},
	.ops=&display_safe_area_layer_ops,
};

static void display_safe_area_layer_test(void){
	static display_safe_area_layer_fixture fixture;
	display_layer*ordinary=NULL,*trusted=NULL;
	display_layer_state ordinary_state={
		.x=8,.y=8,.z=1,.opacity=255,.visible=true,.opaque=true,
	};
	display_layer_state trusted_state={
		.z=INT32_MIN+1,.opacity=255,.visible=true,.opaque=true,
	};
	display_safe_area safe={0};
	uint8_t red[4];
	int r;
	memzero(&fixture,sizeof(fixture));
	fixture.mode=(display_mode){
		.id=0,.width=32,.height=32,.stride=32U*4U,
		.buffer_length=sizeof(fixture.output),.format=FORMAT_RGBA8888,
	};
	fixture.dev=(device){.driver=&display_safe_area_layer_driver.driver};
	safe.corner_radius[0]=8,safe.corner_radius[1]=8;
	safe.corner_radius[2]=8,safe.corner_radius[3]=8;
	fixture.display.safe_area=safe;
	fixture.dev.data=&fixture;
	memset(fixture.ordinary,0xff,sizeof(fixture.ordinary));
	if(color_gen_pixel(FORMAT_RGBA8888,color_gen_argb(255,255,0,0),red)!=0)return;
	memset(fixture.trusted,0,sizeof(fixture.trusted));
	for(size_t index=0;index<sizeof(fixture.trusted);index+=sizeof(red))
		memcpy(fixture.trusted+index,red,sizeof(red));
	r=display_device_init_private(
		&fixture.display,&fixture.dev,fixture.output,sizeof(fixture.output),
		&fixture.mode,1,0
	);
	check(!r,"initialize a rounded output for layer enforcement");
	if(!r)r=display_layer_create_owned_with_state(
		&fixture.dev,&ordinary,1,fixture.ordinary,sizeof(fixture.ordinary),
		16,16,16U*4U,FORMAT_RGBA8888,&ordinary_state,&fixture
	);
	check(!r,"an ordinary surface fits the conservative rounded safe rectangle");
	if(!r)check(display_layer_set_owned_surface(
		ordinary,fixture.trusted,sizeof(fixture.trusted),32,32,32U*4U,
		FORMAT_RGBA8888,false,&fixture
	)==EACCES,"surface replacement cannot grow outside the safe rectangle");
	if(!r)check(display_layer_set_owned_position(ordinary,0,0,&fixture)==EACCES,
		"moving an ordinary surface into a rounded corner is rejected");
	if(ordinary){
		(void)display_layer_destroy_owned(ordinary,&fixture);
		ordinary=NULL;
	}
	r=display_layer_create_owned_with_state(
		&fixture.dev,&trusted,2,fixture.trusted,sizeof(fixture.trusted),
		32,32,32U*4U,FORMAT_RGBA8888,&trusted_state,&fixture
	);
	check(r==EACCES,
		"a reserved face layer without a committed grant stays inside the safe area");
	if(trusted)(void)display_layer_destroy_owned(trusted,&fixture);
	if(fixture.display.registered)(void)display_device_unregister(&fixture.display);
}

static void display_safe_area_mode_test(void){
	static const display_mode modes[]={
		{.id=0,.width=24,.height=24,.stride=24U*4U,
			.buffer_length=24U*24U*4U,.format=FORMAT_RGBA8888},
		{.id=1,.width=32,.height=32,.stride=32U*4U,
			.buffer_length=32U*32U*4U,.format=FORMAT_RGBA8888},
	};
	static display_safe_area_layer_fixture fixture;
	display_safe_area safe={0};
	display_layer*layer=NULL;
	display_layer_state state={
		.x=4,.y=4,.z=1,.opacity=255,.visible=true,.opaque=true,
	};
	int r;
	memzero(&fixture,sizeof(fixture));
	memzero(&fixture,sizeof(fixture));
	fixture.dev=(device){.driver=&display_safe_area_layer_driver.driver};
	fixture.dev.data=&fixture;
	r=display_device_init_private(
		&fixture.display,&fixture.dev,fixture.output,sizeof(fixture.output),
		modes,ARRAY_SIZE(modes),0
	);
	check(!r,"initialize a two-mode output for geometry fencing");
	if(r)return;
	safe.clip=(struct display_clip){
		.kind=DISPLAY_CLIP_CIRCLE,.cx=12,.cy=12,.radius=12,
	};
	display_device_set_safe_area(&fixture.display,&safe);
	r=display_mode_set(&fixture.dev,1);
	check(!r&&fixture.display.safe_area.invalid,
		"mode changes invalidate geometry without a transform");
	if(!r)check(display_layer_create_owned_with_state(
		&fixture.dev,&layer,3,fixture.ordinary,sizeof(fixture.ordinary),
		16,16,16U*4U,FORMAT_RGBA8888,&state,&fixture
	)==ENOSPC,
		"a layer allocation rejects stale safe geometry after a mode change");
	if(layer)(void)display_layer_destroy_owned(layer,&fixture);
	(void)display_device_unregister(&fixture.display);
	memzero(&fixture,sizeof(fixture));
	fixture.dev=(device){.driver=&display_safe_area_layer_driver.driver};
	fixture.dev.data=&fixture;
	r=display_device_init_private(
		&fixture.display,&fixture.dev,fixture.output,sizeof(fixture.output),
		modes,ARRAY_SIZE(modes),0
	);
	check(!r,"initialize an unrestricted two-mode output");
	if(r)return;
	r=display_mode_set(&fixture.dev,1);
	check(!r&&display_safe_area_empty(&fixture.display.safe_area),
		"empty safe geometry remains unrestricted across a mode size change");
	if(!r){
		r=display_layer_create_owned_with_state(
			&fixture.dev,&layer,4,fixture.ordinary,sizeof(fixture.ordinary),
			16,16,16U*4U,FORMAT_RGBA8888,&state,&fixture
		);
		check(!r,"an empty safe area permits a layer after a mode size change");
	}
	if(layer)(void)display_layer_destroy_owned(layer,&fixture);
	(void)display_device_unregister(&fixture.display);
}

static int display_safe_area_selftest(void){
	static uint32_t storage[1024];
	fdt32_t cutouts[]={
		cpu_to_fdt32(112),cpu_to_fdt32(0),cpu_to_fdt32(56),cpu_to_fdt32(28),
		cpu_to_fdt32(300),cpu_to_fdt32(12),cpu_to_fdt32(36),cpu_to_fdt32(36),
	};
	fdt32_t corners[]={
		cpu_to_fdt32(18),cpu_to_fdt32(18),cpu_to_fdt32(10),cpu_to_fdt32(10),
	};
	fdt32_t one_corner=cpu_to_fdt32(24);
	fdt32_t short_cutout[]={
		cpu_to_fdt32(1),cpu_to_fdt32(2),cpu_to_fdt32(3),
	};
	fdt32_t invalid_cutout[]={
		cpu_to_fdt32(UINT32_MAX-1),cpu_to_fdt32(0),
		cpu_to_fdt32(4),cpu_to_fdt32(20),
	};
	fdt32_t circle[]={cpu_to_fdt32(120),cpu_to_fdt32(120),cpu_to_fdt32(120)};
	fdt32_t short_circle[]={cpu_to_fdt32(120),cpu_to_fdt32(120)};
	fdt tree=storage;
	of_node node;
	display_safe_area area;
	struct area content;
	int offset;
	failed=0;
	if(fdt_create_empty_tree(tree,sizeof(storage)))return EIO;
	if((offset=fdt_add_subnode(tree,0,"panel"))<0)return EIO;
	node=(of_node){.fdt=&tree,.node=offset};
	check(display_safe_area_parse(&node,&area)==0&&display_safe_area_empty(&area),
		"a panel without geometry has no safe area");
	check(!fdt_setprop(tree,offset,"cutouts",cutouts,sizeof(cutouts))&&
		!fdt_setprop(tree,offset,"rounded-corners",corners,sizeof(corners))&&
		display_safe_area_parse(&node,&area)==0&&area.cutout_count==2&&
		area.cutouts[0].x==112&&area.cutouts[0].height==28&&
		area.cutouts[1].width==36&&area.corner_radius[0]==18&&
		area.corner_radius[3]==10,
		"multiple cutouts and four rounded corners parse");
	check(!fdt_delprop(tree,offset,"rounded-corners")&&
		!fdt_setprop(tree,offset,"rounded-corners",&one_corner,sizeof(one_corner))&&
		display_safe_area_parse(&node,&area)==0&&
		area.corner_radius[0]==24&&area.corner_radius[1]==24&&
		area.corner_radius[2]==24&&area.corner_radius[3]==24,
		"one rounded-corner value applies to every corner");
	check(!fdt_setprop(tree,offset,"cutouts",short_cutout,sizeof(short_cutout))&&
		display_safe_area_parse(&node,&area)==EINVAL,
		"a cutout tuple shorter than four cells is rejected");
	check(!fdt_setprop(tree,offset,"cutouts",invalid_cutout,sizeof(invalid_cutout))&&
		display_safe_area_parse(&node,&area)==EINVAL,
		"an overflowing cutout rectangle is rejected");
	check(!fdt_delprop(tree,offset,"cutouts")&&
		!fdt_delprop(tree,offset,"rounded-corners")&&
		!fdt_setprop(tree,offset,"auxiliaryos,visible-circle",circle,sizeof(circle))&&
		display_safe_area_parse(&node,&area)==0&&
		area.clip.kind==DISPLAY_CLIP_CIRCLE&&area.clip.radius==120&&
		display_safe_area_validate(&area,240,240)==0&&
		!display_safe_area_pixel_allowed(&area,240,240,0,0)&&
		display_safe_area_pixel_allowed(&area,240,240,120,120)&&
		display_safe_area_content_rect(&area,240,240,&content)==0&&
		content.s.x==35&&content.s.y==35&&content.d.x==205&&content.d.y==205,
		"an eccentric circle parses, masks corners and supplies its inscribed work area");
	check(!fdt_setprop(tree,offset,"auxiliaryos,visible-circle",short_circle,sizeof(short_circle))&&
		display_safe_area_parse(&node,&area)==EINVAL,
		"a truncated visible-circle property is rejected");
	display_safe_area_clear(&area);
	area.corner_radius[0]=20,area.corner_radius[1]=20;
	area.corner_radius[2]=20,area.corner_radius[3]=20;
	check(!display_safe_area_pixel_allowed(&area,240,240,0,0)&&
		display_safe_area_pixel_allowed(&area,240,240,0,120)&&
		display_safe_area_pixel_allowed(&area,240,240,10,10)&&
		display_safe_area_content_rect(&area,240,240,&content)==0&&
		content.s.x==6&&content.s.y==5&&content.d.x==234&&content.d.y==235,
		"rounded corners reject the outer quarter and keep the largest rectangle");
	display_safe_area_clear(&area);
	area.corner_radius[0]=20,area.corner_radius[1]=0;
	area.corner_radius[2]=0,area.corner_radius[3]=2;
	check(display_safe_area_validate(&area,240,240)==0&&
		display_safe_area_pixel_allowed(&area,240,240,5,239)&&
		!display_safe_area_pixel_allowed(&area,240,240,0,239)&&
		display_safe_area_pixel_allowed(&area,240,240,20,0),
		"asymmetric adjacent corner radii select each pixel's own quadrant");
	display_safe_area_clear(&area);
	area.corner_radius[0]=90,area.corner_radius[1]=20;
	area.corner_radius[2]=2,area.corner_radius[3]=20;
	check(display_safe_area_validate(&area,240,240)==0&&
		display_safe_area_content_rect(&area,240,240,&content)==0&&
		content.s.x==27&&content.s.y==25&&content.d.x==240&&content.d.y==239,
		"asymmetric corners keep the largest per-column safe rectangle");
	display_safe_area_clear(&area);
	area.corner_radius[0]=20,area.corner_radius[1]=90;
	area.corner_radius[2]=20,area.corner_radius[3]=2;
	check(display_safe_area_validate(&area,240,240)==0&&
		display_safe_area_content_rect(&area,240,240,&content)==0&&
		content.s.x==0&&content.s.y==25&&content.d.x==213&&content.d.y==239,
		"four different rounded corners keep their own largest rectangle boundaries");
	display_safe_area_invalidate(&area);
	check(!display_safe_area_pixel_allowed(&area,240,240,120,120)&&
		display_safe_area_content_rect(&area,240,240,&content)==ENOSPC,
		"invalid geometry fails closed instead of becoming a full panel");
	display_safe_area_clear(&area);
	area.corner_radius[0]=200,area.corner_radius[1]=100;
	check(display_safe_area_validate(&area,240,240)==EINVAL&&
		!display_safe_area_pixel_allowed(&area,240,240,120,120)&&
		display_safe_area_content_rect(&area,240,240,&content)==ENOSPC,
		"overlapping corner radii fail closed");
	display_safe_area_clear(&area);
	area.corner_radius[0]=200,area.corner_radius[2]=200;
	check(display_safe_area_validate(&area,240,240)==EINVAL&&
		!display_safe_area_pixel_allowed(&area,240,240,199,199)&&
		display_safe_area_content_rect(&area,240,240,&content)==ENOSPC,
		"diagonally overlapping corner radii fail closed");
	display_safe_area_clear(&area);
	area.corner_radius[0]=20,area.corner_radius[1]=20;
	area.corner_radius[2]=20,area.corner_radius[3]=20;
	check(display_safe_area_content_rect(&area,240,240,&content)==0&&
		content.s.x==6&&content.s.y==5&&content.d.x==234&&content.d.y==235,
		"four radius-20 corners keep the largest 228 pixel rectangle");
	display_safe_area_clear(&area);
	area.corner_radius[0]=90,area.corner_radius[1]=90;
	area.corner_radius[2]=90,area.corner_radius[3]=90;
	check(display_safe_area_content_rect(&area,240,240,&content)==0&&
		content.s.x==26&&content.s.y==26&&content.d.x==214&&content.d.y==214,
		"four radius-90 corners keep the largest 188 pixel rectangle");
	display_safe_area_clear(&area);
	area.corner_radius[0]=120,area.corner_radius[1]=120;
	area.corner_radius[2]=120,area.corner_radius[3]=120;
	check(display_safe_area_content_rect(&area,240,240,&content)==0&&
		content.s.x==35&&content.s.y==35&&content.d.x==205&&content.d.y==205,
		"four radius-120 corners keep the largest 170 pixel rectangle");
	display_safe_area_layer_test();
	display_safe_area_mode_test();
	return failed?EINVAL:0;
}

REGISTER_DRIVER_SELFTEST(
	display_safe_area,"display-safe-area","display panel safe-area DT parsing",
	display_safe_area_selftest,SELFTEST_DEFAULT
);
