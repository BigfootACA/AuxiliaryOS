/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-viewer-private.h"
#include<errno.h>

static uint32_t image_viewer_subtract(uint32_t value,uint32_t amount){
	return value>amount?value-amount:0;
}

static bool image_viewer_rect_contains(const gui_rect*rect,int64_t x,int64_t y){
	return rect&&x>=rect->x&&y>=rect->y&&
		x<(int64_t)rect->x+rect->width&&y<(int64_t)rect->y+rect->height;
}

static void image_viewer_layout_dialog(
	image_viewer_layout*layout,uint32_t width,uint32_t height
){
	uint32_t dialog_width=image_viewer_subtract(width,IMAGE_VIEWER_DIALOG_MARGIN*2U);
	uint32_t dialog_height=image_viewer_subtract(height,IMAGE_VIEWER_DIALOG_MARGIN*2U);
	uint32_t available,button_width,field_bottom;
	if(dialog_width>520U)dialog_width=520U;
	if(dialog_height>IMAGE_VIEWER_DIALOG_HEIGHT)dialog_height=IMAGE_VIEWER_DIALOG_HEIGHT;
	layout->dialog=(gui_rect){
		(int32_t)((width-dialog_width)/2U),(int32_t)((height-dialog_height)/2U),
		dialog_width,dialog_height,
	};
	available=image_viewer_subtract(
		dialog_width,24U+IMAGE_VIEWER_DIALOG_BUTTON_GAP
	);
	button_width=available/2U;
	if(button_width>96U)button_width=96U;
	layout->dialog_open=(gui_rect){
		layout->dialog.x+(int32_t)dialog_width-12-(int32_t)button_width,
		layout->dialog.y+(int32_t)image_viewer_subtract(
			dialog_height,12U+IMAGE_VIEWER_DIALOG_BUTTON_HEIGHT
		),
		button_width,IMAGE_VIEWER_DIALOG_BUTTON_HEIGHT,
	};
	layout->dialog_cancel=layout->dialog_open;
	layout->dialog_cancel.x-=(int32_t)(button_width+IMAGE_VIEWER_DIALOG_BUTTON_GAP);
	field_bottom=layout->dialog_open.y>layout->dialog.y+42?
		(uint32_t)(layout->dialog_open.y-layout->dialog.y-8):34U;
	layout->dialog_field=(gui_rect){
		layout->dialog.x+12,layout->dialog.y+34,
		image_viewer_subtract(dialog_width,24U),image_viewer_subtract(field_bottom,34U),
	};
}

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
	image_viewer_layout_dialog(layout,width,height);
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
		GUI_IMAGE_VIEWER_ACTION_OPEN,
	};
	if(!layout||x<INT32_MIN||x>INT32_MAX||y<INT32_MIN||y>INT32_MAX)
		return (gui_image_viewer_action)-1;
	for(size_t index=0;index<IMAGE_VIEWER_BUTTON_COUNT;index++)
		if(gui_rect_contains(&layout->buttons[index],(gui_point){(int32_t)x,(int32_t)y}))
			return actions[index];
	return (gui_image_viewer_action)-1;
}

image_viewer_pointer_target image_viewer_dialog_hit(
	const image_viewer_layout*layout,int64_t x,int64_t y
){
	if(!layout)return IMAGE_VIEWER_POINTER_NONE;
	if(image_viewer_rect_contains(&layout->dialog_field,x,y))
		return IMAGE_VIEWER_POINTER_DIALOG_FIELD;
	if(image_viewer_rect_contains(&layout->dialog_open,x,y))
		return IMAGE_VIEWER_POINTER_DIALOG_OPEN;
	if(image_viewer_rect_contains(&layout->dialog_cancel,x,y))
		return IMAGE_VIEWER_POINTER_DIALOG_CANCEL;
	return IMAGE_VIEWER_POINTER_NONE;
}
