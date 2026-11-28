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

static unsigned failed;

static void check(bool good,const char*what){
	if(!good)log_error("FAIL: %s",what);
	if(!good)failed++;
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
		content.s.x==36&&content.s.y==36&&content.d.x==204&&content.d.y==204,
		"an eccentric circle parses, masks corners and supplies its inscribed work area");
	check(!fdt_setprop(tree,offset,"auxiliaryos,visible-circle",short_circle,sizeof(short_circle))&&
		display_safe_area_parse(&node,&area)==EINVAL,
		"a truncated visible-circle property is rejected");
	return failed?EINVAL:0;
}

REGISTER_DRIVER_SELFTEST(
	display_safe_area,"display-safe-area","display panel safe-area DT parsing",
	display_safe_area_selftest,SELFTEST_DEFAULT
);
