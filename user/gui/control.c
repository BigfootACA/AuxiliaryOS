/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/control.h>
#include<errno.h>
#include<string.h>

void gui_control_init(
	gui_control*control,gui_control_type type,const char*text
){
	if(!control)return;
	*control=(gui_control){
		.type=type,
		.minimum=0,
		.maximum=100,
		.value=type==GUI_CONTROL_PROGRESS?100:0,
		.text=text,
		.font=gui_font_builtin(),
	};
}

bool gui_control_hit_test(const gui_control*control,gui_point point){
	return control&&!(control->state&GUI_CONTROL_DISABLED)&&
		gui_rect_contains(&control->frame,point);
}

static void gui_control_action_call(gui_control*control){
	if(control->action)control->action(control,control->opaque);
}

static void gui_control_set_value(gui_control*control,gui_point point){
	uint32_t span;
	uint32_t position;
	int64_t offset;
	if(control->maximum<=control->minimum)return;
	if(control->type==GUI_CONTROL_SLIDER){
		if(!control->frame.width)return;
		offset=(int64_t)point.x-control->frame.x;
		position=offset<0?0:(uint32_t)offset;
		span=control->frame.width-1;
	}else{
		if(!control->frame.height)return;
		offset=(int64_t)point.y-control->frame.y;
		position=offset<0?0:(uint32_t)offset;
		span=control->frame.height-1;
	}
	if(!span){control->value=control->minimum;return;}
	if(position>span)position=span;
	control->value=(uint8_t)(control->minimum+
		((uint32_t)(control->maximum-control->minimum)*position)/span);
}

int gui_control_handle_event(
	gui_control*control,const gui_control_event*event
){
	bool hit;
	uint32_t old_state,old_value;
	if(!control||!event){errno=EINVAL;return -1;}
	if(control->state&GUI_CONTROL_DISABLED)return 0;
	old_state=control->state,old_value=control->value;
	hit=gui_rect_contains(&control->frame,event->position);
	switch(event->type){
	case GUI_CONTROL_EVENT_POINTER_MOVE:
		if(hit)control->state|=GUI_CONTROL_HOVER;
		else control->state&=~GUI_CONTROL_HOVER;
		if(control->state&GUI_CONTROL_PRESSED&&control->type==GUI_CONTROL_SLIDER&&hit)
			gui_control_set_value(control,event->position);
		break;
	case GUI_CONTROL_EVENT_POINTER_DOWN:
		if(event->primary&&hit){
			control->state|=GUI_CONTROL_PRESSED|GUI_CONTROL_FOCUSED;
			if(control->type==GUI_CONTROL_SLIDER)gui_control_set_value(control,event->position);
		}
		break;
	case GUI_CONTROL_EVENT_POINTER_UP:
		if(event->primary&&(control->state&GUI_CONTROL_PRESSED)){
			control->state&=~GUI_CONTROL_PRESSED;
			if(hit){
				if(control->type==GUI_CONTROL_CHECKBOX)control->state^=GUI_CONTROL_CHECKED;
				if(control->type==GUI_CONTROL_BUTTON||control->type==GUI_CONTROL_CHECKBOX)
					gui_control_action_call(control);
			}
		}
		break;
	case GUI_CONTROL_EVENT_KEY:
		if(!(control->state&GUI_CONTROL_FOCUSED))break;
		if(event->key==0x20||event->key==0x0d){
			if(control->type==GUI_CONTROL_CHECKBOX)control->state^=GUI_CONTROL_CHECKED;
			if(control->type==GUI_CONTROL_BUTTON||control->type==GUI_CONTROL_CHECKBOX)
				gui_control_action_call(control);
		}
		break;
	default:errno=EINVAL;return -1;
	}
	if(old_value!=control->value)gui_control_action_call(control);
	return old_state!=control->state||old_value!=control->value;
}

static gui_color gui_control_text_color(
	const gui_control*control,const gui_theme*theme,gui_color fill
){
	if(control->state&GUI_CONTROL_DISABLED)return theme->muted;
	if(control->type==GUI_CONTROL_BUTTON&&control->state&GUI_CONTROL_PRESSED)
		return gui_theme_text_on(fill);
	return theme->foreground;
}

static int gui_control_draw_text(
	gui_canvas*canvas,const gui_control*control,const gui_theme*theme,
	gui_rect content,gui_color fill
){
	const gui_font*font=control->font?:gui_font_builtin();
	gui_size text_size;
	gui_point origin;
	size_t length;
	if(!control->text||!control->text[0])return 0;
	length=strlen(control->text);
	if(gui_font_measure(font,control->text,length,&text_size)<0)return -1;
	origin=(gui_point){
		content.x+(int32_t)(content.width>text_size.width?(content.width-text_size.width)/2:0),
		content.y+(int32_t)(content.height>text_size.height?(content.height-text_size.height)/2:0),
	};
	return gui_font_draw(canvas,origin,font,control->text,length,
		gui_control_text_color(control,theme,fill),GUI_COLOR_TRANSPARENT);
}

static int gui_control_draw_inner(
	gui_canvas*canvas,const gui_control*control,const gui_theme*theme
){
	gui_rect content,track,fill,box;
	gui_color background;
	uint32_t value;
	if(!gui_canvas_valid(canvas)||!control||!theme){errno=EINVAL;return -1;}
	if(gui_rect_empty(&control->frame))return 0;
	background=theme->surface;
	if(control->state&GUI_CONTROL_DISABLED)background=theme->surface_alt;
	if(control->state&GUI_CONTROL_HOVER)background=gui_theme_blend(theme->surface_alt,background,128);
	if(control->state&GUI_CONTROL_PRESSED)background=theme->accent;
	content=gui_rect_inset(&control->frame,theme->padding/2);
	switch(control->type){
	case GUI_CONTROL_LABEL:
		return gui_control_draw_text(canvas,control,theme,control->frame,theme->background);
	case GUI_CONTROL_BUTTON:
		if(theme->radius){
			if(gui_canvas_fill_round_rect(
				canvas,&control->frame,theme->radius,background
			)<0)return -1;
			if(gui_canvas_stroke_round_rect(
				canvas,&control->frame,theme->radius,theme->border_width,
				control->state&GUI_CONTROL_FOCUSED?theme->focus:theme->border
			)<0)return -1;
		}else{
			if(gui_canvas_fill_rect(canvas,&control->frame,background)<0)return -1;
			if(gui_canvas_stroke_rect(canvas,&control->frame,theme->border_width,
				control->state&GUI_CONTROL_FOCUSED?theme->focus:theme->border)<0)return -1;
		}
		return gui_control_draw_text(canvas,control,theme,content,background);
	case GUI_CONTROL_CHECKBOX:
		value=(uint8_t)(content.height>16?16:content.height);
		if(value>content.width)value=(uint8_t)content.width;
		box=(gui_rect){content.x,content.y+(int32_t)((content.height-value)/2),value,value};
		if(gui_canvas_stroke_rect(canvas,&box,theme->border_width,
			control->state&GUI_CONTROL_FOCUSED?theme->focus:theme->border)<0)return -1;
		if(control->state&GUI_CONTROL_CHECKED){
			fill=gui_rect_inset(&box,theme->border_width+2);
			if(gui_canvas_fill_rect(canvas,&fill,theme->accent)<0)return -1;
		}
		content.x+=(int32_t)box.width+(int32_t)theme->padding;
		content.width=content.width>box.width+theme->padding?
			content.width-box.width-theme->padding:0;
		return gui_control_draw_text(canvas,control,theme,content,theme->background);
	case GUI_CONTROL_SLIDER:
		track=(gui_rect){content.x,content.y+(int32_t)(content.height/2),content.width,2};
		if(gui_canvas_fill_rect(canvas,&track,theme->border)<0)return -1;
		fill=track;
		value=control->value<control->minimum?control->minimum:control->value;
		if(value>control->maximum)value=control->maximum;
		fill.width=control->maximum>control->minimum?
			(uint32_t)(((uint64_t)track.width*(value-control->minimum))/
				(control->maximum-control->minimum)):0;
		if(gui_canvas_fill_rect(canvas,&fill,theme->accent)<0)return -1;
		track=(gui_rect){(int32_t)((int64_t)content.x+(fill.width>=4?fill.width-4:0)),
			content.y+(int32_t)(content.height/2)-4,8,8};
		return gui_canvas_fill_rect(canvas,&track,theme->accent);
	case GUI_CONTROL_PROGRESS:
		if(gui_canvas_fill_rect(canvas,&content,theme->surface_alt)<0)return -1;
		fill=content;
		value=control->value<control->minimum?control->minimum:control->value;
		if(value>control->maximum)value=control->maximum;
		fill.width=control->maximum>control->minimum?
			(uint32_t)(((uint64_t)content.width*(value-control->minimum))/
				(control->maximum-control->minimum)):0;
		if(gui_canvas_fill_rect(canvas,&fill,theme->accent)<0)return -1;
		return gui_canvas_stroke_rect(canvas,&content,theme->border_width,theme->border);
	default:return 0;
	}
}

int gui_control_draw(
	gui_canvas*canvas,const gui_control*control,const gui_theme*theme
){
	gui_rect saved,clip;
	int result;
	if(!gui_canvas_valid(canvas)||!control||!theme){errno=EINVAL;return -1;}
	if(gui_rect_empty(&control->frame))return 0;
	if(gui_canvas_get_clip(canvas,&saved)<0)return -1;
	if(!gui_rect_intersect(&saved,&control->frame,&clip))return 0;
	if(gui_canvas_set_clip(canvas,&clip)<0)return -1;
	result=gui_control_draw_inner(canvas,control,theme);
	if(gui_canvas_set_clip(canvas,&saved)<0&&result==0)result=-1;
	return result;
}
