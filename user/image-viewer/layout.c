/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-viewer-private.h"
#include<errno.h>

int image_viewer_layout_compute(
	image_viewer_layout*layout,uint32_t width,uint32_t height
){
	uint32_t gaps=IMAGE_VIEWER_BUTTON_GAP*(IMAGE_VIEWER_BUTTON_COUNT-1U);
	uint32_t available,button_width,remainder;
	int32_t x;
	if(!layout||width<200U||height<IMAGE_VIEWER_TOOLBAR_HEIGHT+
		IMAGE_VIEWER_STATUS_HEIGHT+48U){errno=EINVAL;return -1;}
	*layout=(image_viewer_layout){0};
	layout->compact=width<IMAGE_VIEWER_COMPACT_WIDTH;
	layout->status=(gui_rect){0,(int32_t)(height-IMAGE_VIEWER_STATUS_HEIGHT),
		width,IMAGE_VIEWER_STATUS_HEIGHT};
	if(layout->compact){
		layout->toolbar=(gui_rect){0,
			(int32_t)(height-IMAGE_VIEWER_STATUS_HEIGHT-IMAGE_VIEWER_TOOLBAR_HEIGHT),
			width,IMAGE_VIEWER_TOOLBAR_HEIGHT};
		layout->content=(gui_rect){0,0,width,
			height-IMAGE_VIEWER_STATUS_HEIGHT-IMAGE_VIEWER_TOOLBAR_HEIGHT};
	}else{
		layout->toolbar=(gui_rect){0,0,width,IMAGE_VIEWER_TOOLBAR_HEIGHT};
		layout->content=(gui_rect){0,(int32_t)IMAGE_VIEWER_TOOLBAR_HEIGHT,width,
			height-IMAGE_VIEWER_STATUS_HEIGHT-IMAGE_VIEWER_TOOLBAR_HEIGHT};
	}
	available=width-IMAGE_VIEWER_LAYOUT_PADDING*2U-gaps;
	button_width=available/IMAGE_VIEWER_BUTTON_COUNT;
	remainder=available%IMAGE_VIEWER_BUTTON_COUNT;
	x=IMAGE_VIEWER_LAYOUT_PADDING;
	for(size_t index=0;index<IMAGE_VIEWER_BUTTON_COUNT;index++){
		uint32_t current=button_width+(index<remainder?1U:0U);
		layout->buttons[index]=(gui_rect){
			x,layout->toolbar.y+4,current,layout->toolbar.height-8U
		};
		x+=(int32_t)(current+IMAGE_VIEWER_BUTTON_GAP);
	}
	return 0;
}

gui_image_viewer_action image_viewer_layout_hit(
	const image_viewer_layout*layout,int64_t x,int64_t y
){
	static const gui_image_viewer_action actions[IMAGE_VIEWER_BUTTON_COUNT]={
		GUI_IMAGE_VIEWER_ACTION_PREVIOUS,
		GUI_IMAGE_VIEWER_ACTION_NEXT,
		GUI_IMAGE_VIEWER_ACTION_ZOOM_OUT,
		GUI_IMAGE_VIEWER_ACTION_ZOOM_IN,
		GUI_IMAGE_VIEWER_ACTION_FIT,
		GUI_IMAGE_VIEWER_ACTION_ACTUAL,
		GUI_IMAGE_VIEWER_ACTION_ROTATE_CLOCKWISE,
	};
	if(!layout||x<INT32_MIN||x>INT32_MAX||y<INT32_MIN||y>INT32_MAX)
		return (gui_image_viewer_action)-1;
	for(size_t index=0;index<IMAGE_VIEWER_BUTTON_COUNT;index++)
		if(gui_rect_contains(&layout->buttons[index],(gui_point){(int32_t)x,(int32_t)y}))
			return actions[index];
	return (gui_image_viewer_action)-1;
}
