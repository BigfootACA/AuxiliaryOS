/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/dialog.h>
#include<errno.h>
#include<limits.h>
#include<linux/input-event-codes.h>

static int gui_dialog_validate_text(const char*text,size_t length){
	if(!text&&length){errno=EINVAL;return -1;}
	return 0;
}

static int gui_dialog_validate_buttons(
	const gui_dialog_button*buttons,size_t count
){
	if(!buttons&&count){errno=EINVAL;return -1;}
	for(size_t index=0;index<count;index++)
		if(gui_dialog_validate_text(buttons[index].label,buttons[index].label_length)<0)return -1;
	return 0;
}

static bool gui_dialog_button_available(const gui_dialog_button*button){
	return button&&!(button->flags&GUI_DIALOG_BUTTON_DISABLED);
}

static int gui_dialog_find_forward(
	const gui_dialog*dialog,size_t start,size_t step,size_t*result
){
	size_t index=start;
	if(!step)step=1;
	while(index<dialog->button_count){
		if(gui_dialog_button_available(&dialog->buttons[index])&&!--step){*result=index;return 0;}
		index++;
	}
	*result=GUI_DIALOG_NO_ACTION;
	return 0;
}

static int gui_dialog_find_backward(
	const gui_dialog*dialog,size_t start,size_t step,size_t*result
){
	size_t index=start;
	if(!step)step=1;
	while(index){
		index--;
		if(gui_dialog_button_available(&dialog->buttons[index])&&!--step){*result=index;return 0;}
	}
	*result=GUI_DIALOG_NO_ACTION;
	return 0;
}

static int gui_dialog_measure(
	const gui_dialog*dialog,const gui_font*font,const gui_theme*theme,
	uint32_t*width,uint32_t*height
){
	gui_size title={0},message={0};
	uint64_t content_width=0,button_width=0,total_height;
	uint64_t padding=(uint64_t)theme->padding*2;
	if(dialog->title_length&&gui_font_measure(font,dialog->title,dialog->title_length,&title)<0)return -1;
	if(dialog->message_length&&gui_font_measure(font,dialog->message,dialog->message_length,&message)<0)return -1;
	content_width=title.width>message.width?title.width:message.width;
	for(size_t index=0;index<dialog->button_count;index++){
		gui_size label={0};
		if(dialog->buttons[index].label_length&&gui_font_measure(
			font,dialog->buttons[index].label,dialog->buttons[index].label_length,&label
		)<0)return -1;
		if(label.width+padding>UINT64_MAX-button_width){errno=EOVERFLOW;return -1;}
		button_width+=label.width+padding;
	}
	if(dialog->button_count>1){
		uint64_t gaps=(uint64_t)(dialog->button_count-1)*theme->spacing;
		if(button_width>UINT64_MAX-gaps){errno=EOVERFLOW;return -1;}
		button_width+=gaps;
	}
	if(button_width>content_width)content_width=button_width;
	if(content_width<dialog->minimum_width)content_width=dialog->minimum_width;
	if(content_width>UINT32_MAX-padding){content_width=UINT32_MAX-padding;}
	*width=(uint32_t)(content_width+padding);
	total_height=padding;
	if(dialog->title_length){
		if(total_height>UINT64_MAX-title.height){errno=EOVERFLOW;return -1;}
		total_height+=title.height;
	}
	if(dialog->title_length&&dialog->message_length)total_height+=theme->spacing;
	if(dialog->message_length){
		if(total_height>UINT64_MAX-message.height){errno=EOVERFLOW;return -1;}
		total_height+=message.height;
	}
	if(dialog->button_count){
		if((dialog->title_length||dialog->message_length)&&total_height>UINT64_MAX-theme->spacing){
			errno=EOVERFLOW;
			return -1;
		}
		if(dialog->title_length||dialog->message_length)total_height+=theme->spacing;
		if(total_height>UINT64_MAX-theme->control_height){errno=EOVERFLOW;return -1;}
		total_height+=theme->control_height;
	}
	if(total_height>UINT64_MAX-theme->padding){errno=EOVERFLOW;return -1;}
	total_height+=theme->padding;
	*height=total_height>UINT32_MAX?UINT32_MAX:(uint32_t)total_height;
	return 0;
}

static int gui_dialog_set_focus_default(gui_dialog*dialog){
	size_t index;
	for(index=0;index<dialog->button_count;index++)
		if(gui_dialog_button_available(&dialog->buttons[index])&&
			(dialog->buttons[index].flags&GUI_DIALOG_BUTTON_DEFAULT)){
			dialog->focused=index;
			return 0;
		}
	return gui_dialog_find_forward(dialog,0,1,&dialog->focused);
}

static int gui_dialog_compute_frames(gui_dialog*dialog,const gui_font*font,const gui_theme*theme){
	gui_size title={0},message={0};
	gui_rect inner;
	uint32_t width,height;
	int64_t x,y,body_bottom,message_y,buttons_y;
	uint32_t available;
	if(gui_dialog_measure(dialog,font,theme,&width,&height)<0)return -1;
	if(width>dialog->bounds.width)width=dialog->bounds.width;
	if(height>dialog->bounds.height)height=dialog->bounds.height;
	x=(int64_t)dialog->bounds.x+(dialog->bounds.width-width)/2;
	y=(int64_t)dialog->bounds.y+(dialog->bounds.height-height)/2;
	if(x<INT32_MIN||x>INT32_MAX||y<INT32_MIN||y>INT32_MAX){errno=EOVERFLOW;return -1;}
	dialog->frame=(gui_rect){(int32_t)x,(int32_t)y,width,height};
	inner=gui_rect_inset(&dialog->frame,theme->padding);
	dialog->title_frame=(gui_rect){inner.x,inner.y,inner.width,0};
	dialog->message_frame=dialog->title_frame;
	dialog->buttons_frame=(gui_rect){0};
	body_bottom=(int64_t)inner.y+inner.height;
	if(dialog->button_count&&!gui_rect_empty(&inner)){
		dialog->button_height=inner.height<theme->control_height?inner.height:theme->control_height;
		buttons_y=body_bottom-dialog->button_height;
		if(buttons_y<INT32_MIN||buttons_y>INT32_MAX){errno=EOVERFLOW;return -1;}
		dialog->buttons_frame=(gui_rect){
			inner.x,(int32_t)buttons_y,inner.width,dialog->button_height
		};
		dialog->button_gap=dialog->button_count>1?theme->spacing:0;
		body_bottom=buttons_y-theme->spacing;
	}else dialog->button_gap=dialog->button_height=0;
	if(dialog->title_length){
		if(gui_font_measure(font,dialog->title,dialog->title_length,&title)<0)return -1;
		available=body_bottom>inner.y?(uint32_t)(body_bottom-inner.y):0;
		dialog->title_frame.height=title.height>available?available:title.height;
	}
	if(dialog->message_length){
		if(gui_font_measure(font,dialog->message,dialog->message_length,&message)<0)return -1;
		message_y=(int64_t)dialog->title_frame.y+dialog->title_frame.height+
			(dialog->title_length?theme->spacing:0);
		if(message_y<INT32_MIN||message_y>INT32_MAX){errno=EOVERFLOW;return -1;}
		dialog->message_frame.y=(int32_t)message_y;
		available=body_bottom>message_y?(uint32_t)(body_bottom-message_y):0;
		dialog->message_frame.height=message.height>available?available:message.height;
	}
	return gui_dialog_set_focus_default(dialog);
}

int gui_dialog_init(
	gui_dialog*dialog,const char*title,size_t title_length,
	const char*message,size_t message_length,
	const gui_dialog_button*buttons,size_t button_count
){
	if(!dialog||gui_dialog_validate_text(title,title_length)<0||
		gui_dialog_validate_text(message,message_length)<0||
		gui_dialog_validate_buttons(buttons,button_count)<0)return -1;
	*dialog=(gui_dialog){
		.title=title,.title_length=title_length,
		.message=message,.message_length=message_length,
		.buttons=buttons,.button_count=button_count,
		.focused=GUI_DIALOG_NO_ACTION,.hovered=GUI_DIALOG_NO_ACTION,
		.pressed=GUI_DIALOG_NO_ACTION,.minimum_width=240,
		.dismiss_on_outside=false,
	};
	return 0;
}

int gui_dialog_set_content(
	gui_dialog*dialog,const char*title,size_t title_length,
	const char*message,size_t message_length
){
	if(!dialog||gui_dialog_validate_text(title,title_length)<0||
		gui_dialog_validate_text(message,message_length)<0)return -1;
	dialog->title=title,dialog->title_length=title_length;
	dialog->message=message,dialog->message_length=message_length;
	return 0;
}

int gui_dialog_set_buttons(
	gui_dialog*dialog,const gui_dialog_button*buttons,size_t button_count
){
	if(!dialog||gui_dialog_validate_buttons(buttons,button_count)<0)return -1;
	dialog->buttons=buttons,dialog->button_count=button_count;
	dialog->focused=GUI_DIALOG_NO_ACTION,dialog->hovered=GUI_DIALOG_NO_ACTION;
	dialog->pressed=GUI_DIALOG_NO_ACTION;
	return 0;
}

int gui_dialog_layout(
	gui_dialog*dialog,const gui_rect*bounds,
	const gui_font*font,const gui_theme*theme
){
	if(!dialog||!bounds||!theme||gui_rect_empty(bounds)){errno=EINVAL;return -1;}
	font=font?:gui_font_builtin();
	if(gui_dialog_validate_text(dialog->title,dialog->title_length)<0||
		gui_dialog_validate_text(dialog->message,dialog->message_length)<0||
		gui_dialog_validate_buttons(dialog->buttons,dialog->button_count)<0)return -1;
	dialog->bounds=*bounds;
	if(gui_dialog_compute_frames(dialog,font,theme)<0)return -1;
	dialog->pointer_pressed=false,dialog->touch_active=false;
	dialog->pressed=GUI_DIALOG_NO_ACTION;
	return 0;
}

int gui_dialog_open(
	gui_dialog*dialog,const gui_rect*bounds,
	const gui_font*font,const gui_theme*theme
){
	if(!dialog){errno=EINVAL;return -1;}
	if(gui_dialog_layout(dialog,bounds,font?:gui_font_builtin(),theme)<0)return -1;
	dialog->open=true,dialog->pointer_pressed=false,dialog->touch_active=false;
	dialog->pressed=GUI_DIALOG_NO_ACTION,dialog->hovered=GUI_DIALOG_NO_ACTION;
	return 0;
}

int gui_dialog_close(gui_dialog*dialog){
	if(!dialog){errno=EINVAL;return -1;}
	if(!dialog->open)return 0;
	dialog->open=false,dialog->pointer_pressed=false,dialog->touch_active=false;
	dialog->pressed=GUI_DIALOG_NO_ACTION;
	return 1;
}

int gui_dialog_dismiss(gui_dialog*dialog,gui_dialog_result result){
	if(!dialog||result<GUI_DIALOG_CANCELLED||result>GUI_DIALOG_DISMISSED){errno=EINVAL;return -1;}
	if(!dialog->open)return 0;
	gui_dialog_close(dialog);
	if(dialog->callback)dialog->callback(dialog,result,GUI_DIALOG_NO_ACTION,NULL,dialog->opaque);
	return 1;
}

bool gui_dialog_is_open(const gui_dialog*dialog){
	return dialog&&dialog->open;
}

int gui_dialog_move_focus(gui_dialog*dialog,int direction){
	size_t target=GUI_DIALOG_NO_ACTION;
	if(!dialog||direction==0){errno=EINVAL;return -1;}
	if(!dialog->button_count)return 0;
	if(dialog->focused>=dialog->button_count)dialog->focused=GUI_DIALOG_NO_ACTION;
	if(direction>0){
		size_t start;
		if(dialog->focused==GUI_DIALOG_NO_ACTION)start=0;
		else if(dialog->focused==SIZE_MAX-1)start=dialog->button_count;
		else start=dialog->focused+1;
		if(gui_dialog_find_forward(dialog,start,1,&target)<0)return -1;
		if(target==GUI_DIALOG_NO_ACTION)gui_dialog_find_forward(dialog,0,1,&target);
	}else{
		size_t start=dialog->focused==GUI_DIALOG_NO_ACTION?dialog->button_count:dialog->focused;
		if(gui_dialog_find_backward(dialog,start,1,&target)<0)return -1;
		if(target==GUI_DIALOG_NO_ACTION)gui_dialog_find_backward(dialog,dialog->button_count,1,&target);
	}
	if(target==GUI_DIALOG_NO_ACTION||target==dialog->focused)return 0;
	dialog->focused=target;
	return 1;
}

int gui_dialog_activate(gui_dialog*dialog,size_t index){
	gui_dialog_button button;
	gui_dialog_result result;
	if(!dialog||index>=dialog->button_count){errno=EINVAL;return -1;}
	if(!dialog->open)return 0;
	button=dialog->buttons[index];
	if(!gui_dialog_button_available(&button))return 0;
	result=button.flags&GUI_DIALOG_BUTTON_CANCEL?GUI_DIALOG_CANCELLED:GUI_DIALOG_ACCEPTED;
	gui_dialog_close(dialog);
	if(dialog->callback)dialog->callback(dialog,result,index,&button,dialog->opaque);
	return 1;
}

int gui_dialog_button_frame(
	const gui_dialog*dialog,size_t index,gui_rect*frame
){
	uint64_t total_gap,available,width,remainder,offset;
	int64_t x;
	if(!dialog||!frame||index>=dialog->button_count){errno=EINVAL;return -1;}
	if(!dialog->button_count||!dialog->buttons_frame.width){*frame=(gui_rect){0};return 0;}
	if(dialog->button_gap&&(dialog->button_count-1)>UINT64_MAX/dialog->button_gap){errno=EOVERFLOW;return -1;}
	total_gap=(uint64_t)(dialog->button_count-1)*dialog->button_gap;
	if(total_gap>=dialog->buttons_frame.width){*frame=(gui_rect){0};return 0;}
	available=dialog->buttons_frame.width-total_gap;
	width=available/dialog->button_count,remainder=available%dialog->button_count;
	offset=(uint64_t)index*width+(index<remainder?index:remainder)+(uint64_t)index*dialog->button_gap;
	width+=index<remainder;
	x=(int64_t)dialog->buttons_frame.x+(int64_t)offset;
	if(x<INT32_MIN||x>INT32_MAX){errno=EOVERFLOW;return -1;}
	*frame=(gui_rect){(int32_t)x,(int32_t)dialog->buttons_frame.y,
		(uint32_t)width,dialog->button_height};
	return 0;
}

static int gui_dialog_hit_button(
	const gui_dialog*dialog,gui_point point,size_t*index
){
	if(!dialog||!index){errno=EINVAL;return -1;}
	for(size_t current=0;current<dialog->button_count;current++){
		gui_rect frame;
		if(gui_dialog_button_frame(dialog,current,&frame)<0)return -1;
		if(gui_rect_contains(&frame,point)){*index=current;return 1;}
	}
	*index=GUI_DIALOG_NO_ACTION;
	return 0;
}

int gui_dialog_handle_event(
	gui_dialog*dialog,const gui_input_event*event
){
	size_t index=GUI_DIALOG_NO_ACTION;
	int found,result;
	bool outside;
	if(!dialog||!event){errno=EINVAL;return -1;}
	if(!dialog->open)return 0;
	if(event->type==GUI_INPUT_KEY){
		if(!event->pressed)return 0;
		switch(event->key){
		case KEY_ESC:case KEY_BACK:
			for(size_t current=0;current<dialog->button_count;current++)
				if(gui_dialog_button_available(&dialog->buttons[current])&&
					(dialog->buttons[current].flags&GUI_DIALOG_BUTTON_CANCEL))
					return gui_dialog_activate(dialog,current);
			return gui_dialog_dismiss(dialog,GUI_DIALOG_DISMISSED);
		case KEY_TAB:return gui_dialog_move_focus(dialog,
			(event->modifiers&GUI_INPUT_MOD_SHIFT)?-1:1);
		case KEY_LEFT:case KEY_UP:return gui_dialog_move_focus(dialog,-1);
		case KEY_RIGHT:case KEY_DOWN:return gui_dialog_move_focus(dialog,1);
		case KEY_HOME:
			dialog->focused=GUI_DIALOG_NO_ACTION;
			return gui_dialog_move_focus(dialog,1);
		case KEY_END:
			dialog->focused=GUI_DIALOG_NO_ACTION;
			return gui_dialog_move_focus(dialog,-1);
		case KEY_ENTER:case KEY_KPENTER:case KEY_SPACE:
			if(dialog->focused==GUI_DIALOG_NO_ACTION)return 0;
			return gui_dialog_activate(dialog,dialog->focused);
		default:return 0;
		}
	}
	if(event->type==GUI_INPUT_POINTER_MOVE||event->type==GUI_INPUT_POINTER_DOWN||
		event->type==GUI_INPUT_POINTER_UP||event->type==GUI_INPUT_TOUCH_DOWN||
		event->type==GUI_INPUT_TOUCH_MOVE||event->type==GUI_INPUT_TOUCH_UP){
		outside=!gui_rect_contains(&dialog->frame,event->position);
		if((event->type==GUI_INPUT_POINTER_DOWN||event->type==GUI_INPUT_TOUCH_DOWN)&&outside&&
			dialog->dismiss_on_outside)return gui_dialog_dismiss(dialog,GUI_DIALOG_DISMISSED);
	}
	switch(event->type){
	case GUI_INPUT_POINTER_MOVE:
		found=gui_dialog_hit_button(dialog,event->position,&index);
		if(found<0)return -1;
		if(index!=GUI_DIALOG_NO_ACTION&&!gui_dialog_button_available(&dialog->buttons[index]))
			index=GUI_DIALOG_NO_ACTION;
		result=dialog->hovered!=index,dialog->hovered=index;
		return result;
	case GUI_INPUT_POINTER_DOWN:
		if(!event->primary)return 0;
		found=gui_dialog_hit_button(dialog,event->position,&index);
		if(found<0)return -1;
		if(found<=0||!gui_dialog_button_available(&dialog->buttons[index]))return 0;
		dialog->pointer_pressed=true,dialog->pressed=index,dialog->focused=index;
		return 1;
	case GUI_INPUT_POINTER_UP:
		if(!event->primary||!dialog->pointer_pressed)return 0;
		dialog->pointer_pressed=false;
		found=gui_dialog_hit_button(dialog,event->position,&index);
		if(found<0)return -1;
		if(found<=0||index!=dialog->pressed){dialog->pressed=GUI_DIALOG_NO_ACTION;return 1;}
		dialog->pressed=GUI_DIALOG_NO_ACTION;
		return gui_dialog_activate(dialog,index);
	case GUI_INPUT_TOUCH_DOWN:
		if(dialog->touch_active)return 0;
		found=gui_dialog_hit_button(dialog,event->position,&index);
		if(found<0)return -1;
		if(found<=0||!gui_dialog_button_available(&dialog->buttons[index]))return 0;
		dialog->touch_active=true,dialog->touch_slot=event->touch_slot;
		dialog->pressed=index,dialog->focused=index;
		return 1;
	case GUI_INPUT_TOUCH_MOVE:
		if(!dialog->touch_active||event->touch_slot!=dialog->touch_slot)return 0;
		found=gui_dialog_hit_button(dialog,event->position,&index);
		if(found<0)return -1;
		if(index!=GUI_DIALOG_NO_ACTION&&!gui_dialog_button_available(&dialog->buttons[index]))
			index=GUI_DIALOG_NO_ACTION;
		return (dialog->hovered!=index)?(dialog->hovered=index,1):0;
	case GUI_INPUT_TOUCH_UP:
		if(!dialog->touch_active||event->touch_slot!=dialog->touch_slot)return 0;
		dialog->touch_active=false;
		found=gui_dialog_hit_button(dialog,event->position,&index);
		if(found<0)return -1;
		if(found<=0||index!=dialog->pressed){dialog->pressed=GUI_DIALOG_NO_ACTION;return 1;}
		dialog->pressed=GUI_DIALOG_NO_ACTION;
		return gui_dialog_activate(dialog,index);
	case GUI_INPUT_TOUCH_CANCEL:
		if(!dialog->touch_active||event->touch_slot!=dialog->touch_slot)return 0;
		dialog->touch_active=false,dialog->pressed=GUI_DIALOG_NO_ACTION;
		return 1;
	case GUI_INPUT_SCROLL:return 0;
	default:errno=EINVAL;return -1;
	}
}

static int gui_dialog_draw_text(
	gui_canvas*canvas,const gui_rect*frame,const gui_font*font,
	const char*text,size_t length,gui_color color
){
	gui_rect saved,clip;
	gui_point origin;
	if(!length)return 0;
	if(gui_canvas_get_clip(canvas,&saved)<0)return -1;
	if(!gui_rect_intersect(&saved,frame,&clip))return 0;
	if(gui_canvas_set_clip(canvas,&clip)<0)return -1;
	origin=(gui_point){frame->x,frame->y};
	if(gui_font_draw(canvas,origin,font,text,length,color,GUI_COLOR_TRANSPARENT)<0){
		gui_canvas_set_clip(canvas,&saved);
		return -1;
	}
	return gui_canvas_set_clip(canvas,&saved);
}

static int gui_dialog_draw_button_text(
	gui_canvas*canvas,const gui_rect*frame,const gui_font*font,
	const char*text,size_t length,gui_color color
){
	gui_size size;
	gui_rect text_frame=*frame;
	int64_t x,y;
	if(!length||gui_rect_empty(frame))return 0;
	if(gui_font_measure(font,text,length,&size)<0)return -1;
	x=(int64_t)frame->x+(frame->width>size.width?(frame->width-size.width)/2:0);
	y=(int64_t)frame->y+(frame->height>size.height?(frame->height-size.height)/2:0);
	if(x<INT32_MIN||x>INT32_MAX||y<INT32_MIN||y>INT32_MAX){errno=EOVERFLOW;return -1;}
	text_frame.x=(int32_t)x,text_frame.y=(int32_t)y;
	text_frame.width=(uint32_t)((int64_t)frame->x+frame->width-x);
	text_frame.height=(uint32_t)((int64_t)frame->y+frame->height-y);
	return gui_dialog_draw_text(canvas,&text_frame,font,text,length,color);
}

int gui_dialog_draw(
	gui_canvas*canvas,gui_dialog*dialog,const gui_font*font,const gui_theme*theme
){
	gui_rect saved,clip,button;
	gui_color overlay;
	int result=0;
	if(!gui_canvas_valid(canvas)||!dialog||!theme){errno=EINVAL;return -1;}
	if(!dialog->open)return 0;
	font=font?:gui_font_builtin();
	if(gui_canvas_get_clip(canvas,&saved)<0)return -1;
	overlay=theme->background,overlay.alpha=128;
	if(gui_canvas_fill_rect(canvas,&dialog->bounds,overlay)<0){result=-1;goto out;}
	if(gui_rect_intersect(&saved,&dialog->frame,&clip)){
		if(gui_canvas_set_clip(canvas,&clip)<0){result=-1;goto out;}
		if(theme->radius){
			if(gui_canvas_fill_round_rect(
				canvas,&dialog->frame,theme->radius,theme->surface
			)<0||
				gui_canvas_stroke_round_rect(
					canvas,&dialog->frame,theme->radius,theme->border_width,theme->focus
				)<0){
				result=-1;
				goto out;
			}
		}else if(gui_canvas_fill_rect(canvas,&dialog->frame,theme->surface)<0||
			gui_canvas_stroke_rect(canvas,&dialog->frame,theme->border_width,theme->focus)<0){
			result=-1;
			goto out;
		}
		if(gui_dialog_draw_text(canvas,&dialog->title_frame,font,dialog->title,
			dialog->title_length,theme->foreground)<0||
			gui_dialog_draw_text(canvas,&dialog->message_frame,font,dialog->message,
			dialog->message_length,theme->muted)<0){result=-1;goto out;}
		for(size_t index=0;index<dialog->button_count;index++){
			gui_color fill=theme->surface_alt,color=theme->foreground;
			if(gui_dialog_button_frame(dialog,index,&button)<0){result=-1;goto out;}
			if(dialog->buttons[index].flags&GUI_DIALOG_BUTTON_DESTRUCTIVE)
				fill=GUI_COLOR(164,54,68,255),color=GUI_COLOR_WHITE;
			if(index==dialog->focused)fill=theme->accent,color=theme->accent_text;
			else if(index==dialog->hovered)fill=gui_theme_blend(theme->surface_alt,theme->surface,128);
			if(index==dialog->pressed)fill=gui_theme_blend(fill,theme->background,180);
			if(dialog->buttons[index].flags&GUI_DIALOG_BUTTON_DISABLED)color=theme->muted;
			if(theme->radius){
				if(gui_canvas_fill_round_rect(canvas,&button,theme->radius,fill)<0||
					gui_canvas_stroke_round_rect(
						canvas,&button,theme->radius,theme->border_width,
						index==dialog->focused?theme->focus:theme->border
					)<0||
					gui_dialog_draw_button_text(canvas,&button,font,dialog->buttons[index].label,
						dialog->buttons[index].label_length,color)<0){result=-1;goto out;}
			}else if(gui_canvas_fill_rect(canvas,&button,fill)<0||
				gui_canvas_stroke_rect(canvas,&button,theme->border_width,
					index==dialog->focused?theme->focus:theme->border)<0||
				gui_dialog_draw_button_text(canvas,&button,font,dialog->buttons[index].label,
					dialog->buttons[index].label_length,color)<0){result=-1;goto out;}
		}
	}
out:
	if(gui_canvas_set_clip(canvas,&saved)<0&&result==0)result=-1;
	return result;
}
