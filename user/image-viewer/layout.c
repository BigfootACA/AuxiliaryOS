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

const char*image_viewer_button_label(size_t index,bool compact){
	static const char*labels[IMAGE_VIEWER_BUTTON_COUNT]={
		"Prev","Next","-","+","Fit","1:1","Rotate","Open",
	};
	static const char*narrow[IMAGE_VIEWER_BUTTON_COUNT]={
		"<",">","-","+","Fit","1:1","Rot","Open",
	};
	if(index>=IMAGE_VIEWER_BUTTON_COUNT)return "";
	return compact?narrow[index]:labels[index];
}

static void image_viewer_layout_dialog(
	image_viewer_layout*layout,uint32_t width,uint32_t height
){
	const gui_style*style=gui_style_current();
	uint32_t pad=style->pad,title=style->ui->glyph_height+style->pad;
	uint32_t dialog_width=image_viewer_subtract(width,pad*4U);
	uint32_t dialog_height=title+(uint32_t)style->control*2U+style->gap+pad*2U;
	uint32_t available,button_width;
	if(dialog_width>(uint32_t)style->unit*130U)dialog_width=(uint32_t)style->unit*130U;
	if(dialog_height+pad*2U>height)dialog_height=image_viewer_subtract(height,pad*2U);
	layout->dialog=(gui_rect){
		(int32_t)((width-dialog_width)/2U),(int32_t)((height-dialog_height)/2U),
		dialog_width,dialog_height,
	};
	available=image_viewer_subtract(dialog_width,pad*2U+style->gap);
	button_width=available/2U;
	if(button_width>(uint32_t)style->unit*24U)button_width=(uint32_t)style->unit*24U;
	layout->dialog_open=(gui_rect){
		layout->dialog.x+(int32_t)dialog_width-(int32_t)(pad+button_width),
		layout->dialog.y+(int32_t)image_viewer_subtract(
			dialog_height,pad+style->control
		),
		button_width,style->control,
	};
	layout->dialog_cancel=layout->dialog_open;
	layout->dialog_cancel.x-=(int32_t)(button_width+style->gap);
	layout->dialog_field=(gui_rect){
		layout->dialog.x+(int32_t)pad,layout->dialog.y+(int32_t)title,
		image_viewer_subtract(dialog_width,pad*2U),style->control,
	};
}

int image_viewer_layout_compute(
	image_viewer_layout*layout,uint32_t width,uint32_t height
){
	const gui_style*style=gui_style_current();
	uint32_t header=IMAGE_VIEWER_HEADER_HEIGHT,bar=IMAGE_VIEWER_TOOLBAR_HEIGHT;
	uint32_t status=IMAGE_VIEWER_STATUS_HEIGHT,content;
	uint32_t gaps=(uint32_t)style->gap*(IMAGE_VIEWER_BUTTON_COUNT-1U);
	uint32_t available,button_width,remainder;
	int32_t x,button_y;
	if(!layout||width<IMAGE_VIEWER_MIN_WIDTH||height<IMAGE_VIEWER_CHROME_HEIGHT+IMAGE_VIEWER_MIN_CONTENT){
		errno=EINVAL;
		return -1;
	}
	*layout=(image_viewer_layout){0};
	layout->compact=width<IMAGE_VIEWER_COMPACT_WIDTH;
	content=height-header-bar-status;
	/* The title bar stays on top; touch moves the actions within thumb reach. */
	layout->header=(gui_rect){0,0,width,header};
	layout->status=(gui_rect){0,(int32_t)(height-status),width,status};
	layout->content=(gui_rect){0,(int32_t)header,width,content};
	if(layout->compact)layout->toolbar=(gui_rect){
		0,(int32_t)(height-status-bar),width,bar
	};
	else{
		layout->toolbar=(gui_rect){0,(int32_t)header,width,bar};
		layout->content.y+=(int32_t)bar;
	}
	button_y=layout->toolbar.y+(int32_t)(bar>style->control?
		(bar-style->control)/2U:0U);
	x=(int32_t)style->pad;
	if(!layout->compact){
		/* A pointer reads a row of labelled buttons, not a stretched strip. */
		for(size_t index=0;index<IMAGE_VIEWER_BUTTON_COUNT;index++){
			uint32_t current=gui_style_button_width(
				style,image_viewer_button_label(index,false)
			);
			layout->buttons[index]=(gui_rect){x,button_y,current,style->control};
			x+=(int32_t)(current+style->gap);
		}
		image_viewer_layout_dialog(layout,width,height);
		return 0;
	}
	available=width>(uint32_t)style->pad*2U+gaps?
		width-(uint32_t)style->pad*2U-gaps:0;
	button_width=available/IMAGE_VIEWER_BUTTON_COUNT;
	remainder=available%IMAGE_VIEWER_BUTTON_COUNT;
	for(size_t index=0;index<IMAGE_VIEWER_BUTTON_COUNT;index++){
		uint32_t current=button_width+(index<remainder?1U:0U);
		layout->buttons[index]=(gui_rect){x,button_y,current,style->control};
		x+=(int32_t)(current+style->gap);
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
