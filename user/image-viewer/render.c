/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-viewer-private.h"
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<string.h>

static int image_viewer_draw_text(
	gui_canvas*canvas,const gui_font*font,const gui_rect*clip,
	gui_point origin,const char*text,gui_color color
){
	gui_rect saved,intersection;
	size_t length;
	int result=0;
	if(!text)return 0;
	length=strlen(text);
	if(!length)return 0;
	if(gui_canvas_get_clip(canvas,&saved)<0)return -1;
	if(gui_rect_intersect(&saved,clip,&intersection)){
		if(gui_canvas_set_clip(canvas,&intersection)<0)return -1;
		if(gui_font_draw(
			canvas,origin,font,text,length,color,GUI_COLOR_TRANSPARENT
		)<0)result=-1;
	}
	if(gui_canvas_set_clip(canvas,&saved)<0&&result==0)result=-1;
	return result;
}

static int image_viewer_draw_button(
	gui_canvas*canvas,const gui_font*font,const gui_theme*theme,
	const gui_rect*rect,const char*label,bool active
){
	(void)font,(void)theme;
	return gui_style_button(
		canvas,gui_style_current(),rect,label,
		active?GUI_STYLE_ACTIVE:GUI_STYLE_NORMAL
	);
}

static int image_viewer_draw_toolbar(
	gui_image_viewer*viewer,gui_canvas*canvas,const image_viewer_layout*layout,
	const gui_font*font,const gui_theme*theme
){
	const gui_style*style=gui_style_current();
	if(gui_style_fill_surface(
		canvas,style,&layout->toolbar,GUI_STYLE_SURFACE_RAISED
	)<0||gui_style_separator(
		canvas,style,&layout->toolbar,!layout->compact
	)<0)return -1;
	for(size_t index=0;index<IMAGE_VIEWER_BUTTON_COUNT;index++){
		bool active=(index==4&&viewer->zoom_mode==GUI_IMAGE_VIEWER_ZOOM_FIT)||
			(index==5&&viewer->zoom_mode==GUI_IMAGE_VIEWER_ZOOM_ACTUAL)||
			(index==7&&viewer->open_dialog);
		if(image_viewer_draw_button(
			canvas,font,theme,&layout->buttons[index],
			image_viewer_button_label(index,layout->compact),active
		)<0)return -1;
	}
	return 0;
}

/* The header names the visible file the way every other app titles its window. */
static int image_viewer_draw_header(
	const gui_image_viewer*viewer,gui_canvas*canvas,const image_viewer_layout*layout
){
	const gui_style*style=gui_style_current();
	const char*path=viewer->path[0]?viewer->path:"Image Viewer";
	const char*name=strrchr(path,'/');
	name=name&&name[1]?name+1:path;
	return gui_style_app_bar(canvas,style,&layout->header,name,path);
}

static int image_viewer_source_pixel(
	const gui_image_viewer*viewer,uint32_t x,uint32_t y,gui_color*color
){
	uint32_t source_x,source_y,width=viewer->image.width,height=viewer->image.height;
	if(!color){errno=EINVAL;return -1;}
	switch(viewer->rotation){
	case 0:source_x=x,source_y=y;break;
	case 90:source_x=y,source_y=height-1U-x;break;
	case 180:source_x=width-1U-x,source_y=height-1U-y;break;
	case 270:source_x=width-1U-y,source_y=x;break;
	default:errno=EINVAL;return -1;
	}
	if(source_x>=width||source_y>=height){errno=EINVAL;return -1;}
	*color=viewer->image.pixels[(size_t)source_y*width+source_x];
	return 0;
}

static int image_viewer_draw_image(
	gui_image_viewer*viewer,gui_canvas*canvas,const gui_rect*content
){
	image_viewer_geometry geometry;
	gui_rect visible,old_clip,draw_clip;
	if(gui_canvas_fill_rect(canvas,content,GUI_COLOR(20,20,24,255))<0)return -1;
	if(!viewer->image.pixels)return 0;
	if(image_viewer_geometry_compute(
		viewer,content->width,content->height,&geometry
	)<0)return -1;
	visible=(gui_rect){
		geometry.x+content->x<INT32_MIN?INT32_MIN:
			(geometry.x+content->x>INT32_MAX?INT32_MAX:(int32_t)(geometry.x+content->x)),
		geometry.y+content->y<INT32_MIN?INT32_MIN:
			(geometry.y+content->y>INT32_MAX?INT32_MAX:(int32_t)(geometry.y+content->y)),
		geometry.width>UINT32_MAX?UINT32_MAX:(uint32_t)geometry.width,
		geometry.height>UINT32_MAX?UINT32_MAX:(uint32_t)geometry.height,
	};
	if(gui_canvas_get_clip(canvas,&old_clip)<0)return -1;
	if(!gui_rect_intersect(&old_clip,content,&draw_clip)||
		!gui_rect_intersect(&draw_clip,&visible,&visible))return 0;
	if(gui_canvas_set_clip(canvas,&draw_clip)<0)return -1;
	for(uint32_t y=0;y<visible.height;y++)for(uint32_t x=0;x<visible.width;x++){
		int64_t destination_x=(int64_t)visible.x+x;
		int64_t destination_y=(int64_t)visible.y+y;
		uint64_t local_x=(uint64_t)(destination_x-content->x-geometry.x);
		uint64_t local_y=(uint64_t)(destination_y-content->y-geometry.y);
		uint32_t source_x=(uint32_t)(local_x*1000U/geometry.zoom_milli);
		uint32_t source_y=(uint32_t)(local_y*1000U/geometry.zoom_milli);
		gui_color color;
		if(source_x>=geometry.source_width)source_x=geometry.source_width-1U;
		if(source_y>=geometry.source_height)source_y=geometry.source_height-1U;
		if(image_viewer_source_pixel(viewer,source_x,source_y,&color)<0){
			(void)gui_canvas_set_clip(canvas,&old_clip);
			return -1;
		}
		if(gui_canvas_put_pixel(canvas,(int32_t)destination_x,(int32_t)destination_y,color)<0){
			(void)gui_canvas_set_clip(canvas,&old_clip);
			return -1;
		}
	}
	return gui_canvas_set_clip(canvas,&old_clip);
}

static int image_viewer_draw_status(
	const gui_image_viewer*viewer,gui_canvas*canvas,const image_viewer_layout*layout,
	const gui_font*font,const gui_theme*theme
){
	char message[GUI_IMAGE_VIEWER_STATUS_MAX+64];
	const gui_rect*status=&layout->status;
	(void)font;
	uint32_t zoom=image_viewer_effective_zoom(
		viewer,layout->content.width,layout->content.height
	);
	if(viewer->image.pixels)snprintf(
		message,sizeof(message),"%zu/%zu  %ux%u  %u.%u%%  %.80s",
		viewer->current+1,viewer->path_count,viewer->image.width,
		viewer->image.height,zoom/10U,zoom%10U,
		viewer->status
	);
	else snprintf(message,sizeof(message),"%zu/%zu  %.120s",
		viewer->path_count?viewer->current+1:0,viewer->path_count,viewer->status);
	{
		const gui_style*style=gui_style_current();
		if(gui_style_fill_surface(
			canvas,style,status,GUI_STYLE_SURFACE_RAISED
		)<0||gui_style_separator(canvas,style,status,false)<0)return -1;
		return gui_style_text(
			canvas,style->ui,status,
			(gui_point){status->x+(int32_t)style->pad,
				gui_style_baseline(style,status)},message,
			viewer->status_code?GUI_COLOR(230,90,90,255):theme->muted
		);
	}
}

static int image_viewer_draw_prompt_selection(
	const gui_image_viewer*viewer,gui_canvas*canvas,const gui_rect*field,
	const gui_font*font,const gui_theme*theme,uint32_t shift
){
	gui_size first={0},last={0};
	gui_rect selection,visible;
	size_t start,end;
	if(gui_text_edit_selection(&viewer->prompt,&start,&end)<0)return -1;
	if(start==end)return 0;
	if(gui_font_measure(font,viewer->prompt.text,start,&first)<0||
		gui_font_measure(font,viewer->prompt.text,end,&last)<0)return -1;
	const uint32_t inset=gui_style_px(4U),edge=gui_style_px(3U);
	selection=(gui_rect){
		.x=field->x+(int32_t)inset+(int32_t)first.width-(int32_t)shift,
		.y=field->y+(int32_t)edge,
		.width=last.width-first.width,
		.height=field->height>edge*2U?field->height-edge*2U:1,
	};
	if(!gui_rect_intersect(field,&selection,&visible))return 0;
	return gui_canvas_fill_rect(
		canvas,&visible,gui_theme_blend(theme->accent,theme->background,160)
	);
}

static int image_viewer_draw_dialog(
	const gui_image_viewer*viewer,gui_canvas*canvas,const image_viewer_layout*layout,
	const gui_font*font,const gui_theme*theme
){
	const gui_rect*field=&layout->dialog_field;
	gui_size prefix={0};
	uint32_t shift=0,text_y;
	const gui_style*style=gui_style_current();
	if(gui_canvas_fill_round_rect(
		canvas,&layout->dialog,style->radius,theme->surface_alt
	)<0||gui_canvas_stroke_round_rect(
		canvas,&layout->dialog,style->radius,theme->border_width?:1,theme->border
	)<0||gui_style_text(
		canvas,style->ui,&layout->dialog,
		(gui_point){layout->dialog.x+(int32_t)style->pad,
			layout->dialog.y+(int32_t)style->pad},
		"Open image",theme->foreground
	)<0||gui_canvas_fill_round_rect(
		canvas,field,style->radius,theme->background
	)<0||gui_canvas_stroke_round_rect(
		canvas,field,style->radius,theme->border_width?:1,theme->border
	)<0||gui_font_measure(
			font,viewer->prompt.text,viewer->prompt.cursor,&prefix
		)<0)return -1;
	const uint32_t inset=gui_style_px(4U),edge=gui_style_px(3U);
	if(prefix.width+inset*2U>field->width)shift=prefix.width+inset*2U-field->width;
	if(image_viewer_draw_prompt_selection(
		viewer,canvas,field,font,theme,shift
	)<0)return -1;
	text_y=field->height>font->glyph_height?
		(field->height-font->glyph_height)/2U:0;
	if(image_viewer_draw_text(
		canvas,font,field,
		(gui_point){field->x+(int32_t)inset-(int32_t)shift,field->y+(int32_t)text_y},
		viewer->prompt.text,theme->foreground
	)<0)return -1;
	if(viewer->focused){
		int64_t x=(int64_t)field->x+inset+prefix.width-shift;
		if(x>=field->x&&x<(int64_t)field->x+field->width){
			gui_rect caret={
				(int32_t)x,field->y+(int32_t)edge,gui_style_px(2U),
				field->height>edge*2U?field->height-edge*2U:1
			};
			if(gui_canvas_fill_rect(canvas,&caret,theme->focus)<0)return -1;
		}
	}
	if(image_viewer_draw_button(
		canvas,font,theme,&layout->dialog_cancel,"Cancel",false
	)<0)return -1;
	return image_viewer_draw_button(
		canvas,font,theme,&layout->dialog_open,"Open",true
	);
}

int gui_image_viewer_render(
	gui_image_viewer*viewer,gui_canvas*canvas,const gui_rect*frame,
	const gui_font*font,const gui_theme*theme
){
	image_viewer_layout layout;
	gui_rect saved,clip;
	int result=0;
	if(!viewer||!gui_canvas_valid(canvas)||!frame||!theme||
		frame->width<IMAGE_VIEWER_MIN_WIDTH||frame->height<IMAGE_VIEWER_CHROME_HEIGHT+IMAGE_VIEWER_MIN_CONTENT){
		errno=EINVAL;
		return -1;
	}
	font=font?:gui_font_builtin();
	if(!font||(!font->glyph&&!font->rasterize)||!font->glyph_width||
		!font->glyph_height||!font->advance){errno=EINVAL;return -1;}
	if(image_viewer_layout_compute(&layout,frame->width,frame->height)<0)return -1;
	layout.header.x+=frame->x,layout.header.y+=frame->y;
	layout.toolbar.x+=frame->x,layout.toolbar.y+=frame->y;
	layout.content.x+=frame->x,layout.content.y+=frame->y;
	layout.status.x+=frame->x,layout.status.y+=frame->y;
	for(size_t index=0;index<IMAGE_VIEWER_BUTTON_COUNT;index++){
		layout.buttons[index].x+=frame->x;
		layout.buttons[index].y+=frame->y;
	}
	layout.dialog.x+=frame->x,layout.dialog.y+=frame->y;
	layout.dialog_field.x+=frame->x,layout.dialog_field.y+=frame->y;
	layout.dialog_open.x+=frame->x,layout.dialog_open.y+=frame->y;
	layout.dialog_cancel.x+=frame->x,layout.dialog_cancel.y+=frame->y;
	if(gui_canvas_get_clip(canvas,&saved)<0)return -1;
	if(!gui_rect_intersect(&saved,frame,&clip))return 0;
	if(gui_canvas_set_clip(canvas,&clip)<0)return -1;
	if(gui_canvas_fill_rect(canvas,frame,theme->background)<0||
		image_viewer_draw_header(viewer,canvas,&layout)<0||
		image_viewer_draw_toolbar(viewer,canvas,&layout,font,theme)<0||
		image_viewer_draw_image(viewer,canvas,&layout.content)<0||
		image_viewer_draw_status(viewer,canvas,&layout,font,theme)<0||
		(viewer->open_dialog&&image_viewer_draw_dialog(
			viewer,canvas,&layout,font,theme
		)<0))result=-1;
	if(gui_canvas_set_clip(canvas,&saved)<0&&result==0)result=-1;
	return result;
}
