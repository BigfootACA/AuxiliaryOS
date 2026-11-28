/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/safe-area.h>
#include<errno.h>
#include<stdio.h>

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static bool insets_are(
	const gui_safe_insets*insets,uint32_t left,uint32_t top,
	uint32_t right,uint32_t bottom
){
	return insets->left==left&&insets->top==top&&
		insets->right==right&&insets->bottom==bottom;
}

static void test_no_cutout(void){
	gui_safe_area area;
	gui_safe_insets insets;
	gui_rect rect;
	gui_safe_area_clear(&area);
	check(gui_safe_area_empty(&area),"an empty panel has no safe area");
	check(gui_safe_area_insets(&area,0,480,800,&insets)==0&&
		insets_are(&insets,0,0,0,0),"no cutout leaves the full surface safe");
	check(gui_safe_area_content_rect(&area,90,800,480,&rect)==0&&
		rect.x==0&&rect.y==0&&rect.width==800&&rect.height==480,
		"no cutout keeps every rotation full size");
}

static void test_notch_rotations(void){
	gui_safe_area area;
	gui_safe_insets insets;
	gui_rect rect;
	gui_safe_area_clear(&area);
	check(gui_safe_area_add_cutout(&area,100,0,80,30)==0,
		"a top-edge notch is accepted");
	check(gui_safe_area_insets(&area,0,480,800,&insets)==0&&
		insets_are(&insets,0,30,0,0),"rotation 0 puts a top notch in the top inset");
	check(gui_safe_area_insets(&area,90,800,480,&insets)==0&&
		insets_are(&insets,0,0,30,0),"rotation 90 moves the notch to the right inset");
	check(gui_safe_area_insets(&area,180,480,800,&insets)==0&&
		insets_are(&insets,0,0,0,30),"rotation 180 moves the notch to the bottom inset");
	check(gui_safe_area_insets(&area,270,800,480,&insets)==0&&
		insets_are(&insets,30,0,0,0),"rotation 270 moves the notch to the left inset");
	check(gui_safe_area_content_rect(&area,90,800,480,&rect)==0&&
		rect.x==0&&rect.y==0&&rect.width==770&&rect.height==480,
		"content bounds follow the rotated notch");
}

static void test_punch_hole_rotations(void){
	gui_safe_area area;
	gui_safe_insets insets;
	gui_safe_area_clear(&area);
	check(gui_safe_area_add_cutout(&area,200,10,40,40)==0,
		"an interior punch hole is accepted");
	check(gui_safe_area_insets(&area,0,480,800,&insets)==0&&
		insets_are(&insets,0,50,0,0),"rotation 0 projects a punch hole to the nearest edge");
	check(gui_safe_area_insets(&area,90,800,480,&insets)==0&&
		insets_are(&insets,0,0,50,0),"rotation 90 projects the same punch hole to the right");
	check(gui_safe_area_insets(&area,180,480,800,&insets)==0&&
		insets_are(&insets,0,0,0,50),"rotation 180 projects the same punch hole to the bottom");
	check(gui_safe_area_insets(&area,270,800,480,&insets)==0&&
		insets_are(&insets,50,0,0,0),"rotation 270 projects the same punch hole to the left");
}

static void test_rounded_corners(void){
	gui_safe_area area;
	gui_safe_insets insets;
	gui_safe_area_clear(&area);
	area.corner_radius[0]=20;
	area.corner_radius[1]=20;
	area.corner_radius[2]=12;
	area.corner_radius[3]=12;
	check(gui_safe_area_insets(&area,0,480,800,&insets)==0&&
		insets_are(&insets,20,20,20,12),"rounded corners inset their adjacent edges");
	check(gui_safe_area_insets(&area,90,800,480,&insets)==0&&
		insets_are(&insets,12,20,20,20),"rounded corners rotate with the panel");
	check(gui_safe_area_insets(&area,180,480,800,&insets)==0&&
		insets_are(&insets,20,12,20,20),"rotation 180 swaps the rounded-corner edges");
	check(gui_safe_area_insets(&area,270,800,480,&insets)==0&&
		insets_are(&insets,20,20,12,20),"rotation 270 swaps the rounded-corner edges back");
}

static void test_rejections(void){
	gui_safe_area area;
	gui_safe_insets insets;
	gui_safe_area_clear(&area);
	errno=0;
	check(gui_safe_area_add_cutout(&area,10,10,0,20)<0&&errno==EINVAL,
		"zero-width cutouts are rejected");
	errno=0;
	check(gui_safe_area_insets(&area,45,480,800,&insets)<0&&errno==EINVAL,
		"unsupported rotations are rejected");
	check(gui_safe_area_add_cutout(&area,470,10,20,20)==0,
		"an out-of-bounds fixture is accepted before sizing");
	errno=0;
	check(gui_safe_area_insets(&area,0,480,800,&insets)<0&&errno==ERANGE,
		"cutouts outside the physical panel are rejected");
}

static void test_round_clip(void){
	gui_safe_area area;
	gui_safe_insets insets;
	gui_rect rect;
	gui_safe_area_clear(&area);
	area.clip=(gui_clip){.kind=GUI_CLIP_CIRCLE,.cx=120,.cy=120,.radius=120};
	check(!gui_safe_area_empty(&area),"a circle is a non-empty safe area");
	check(gui_safe_area_insets(&area,0,240,240,&insets)==0&&
		insets_are(&insets,36,36,36,36),
		"a 240 pixel circle gets the inscribed square insets");
	check(gui_safe_area_content_rect(&area,90,240,240,&rect)==0&&
		rect.x==36&&rect.y==36&&rect.width==168&&rect.height==168,
		"rotating a centered circle preserves its safe square");
}

int main(void){
	test_no_cutout();
	test_notch_rotations();
	test_punch_hole_rotations();
	test_rounded_corners();
	test_rejections();
	test_round_clip();
	if(failures){
		printf("cutout selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("cutout selftest: all checks passed\n");
	return 0;
}
