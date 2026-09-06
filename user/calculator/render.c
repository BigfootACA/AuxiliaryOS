/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"calculator-private.h"
#include<errno.h>
#include<string.h>

static int calculator_draw_text(
	calculator_app*app,const gui_rect*frame,const char*text,
	gui_color color,bool right_aligned
){
	const gui_font*font=gui_font_builtin();
	gui_rect saved,clip;
	gui_size measured;
	gui_point origin;
	size_t length,maximum;
	int result;
	if(!text||!text[0]||gui_rect_empty(frame))return 0;
	if(!font||!font->advance||gui_canvas_get_clip(&app->canvas,&saved)<0)return -1;
	if(!gui_rect_intersect(&saved,frame,&clip))return 0;
	if(gui_canvas_set_clip(&app->canvas,&clip)<0)return -1;
	length=strlen(text);
	maximum=frame->width/font->advance;
	if(length>maximum)text+=length-maximum,length=maximum;
	if(gui_font_measure(font,text,length,&measured)<0){
		(void)gui_canvas_set_clip(&app->canvas,&saved);
		return -1;
	}
	origin=(gui_point){
		frame->x+(int32_t)(right_aligned&&frame->width>measured.width?
			frame->width-measured.width:0),
		frame->y+(int32_t)(frame->height>measured.height?
			(frame->height-measured.height)/2:0),
	};
	result=gui_font_draw(
		&app->canvas,origin,font,text,length,color,GUI_COLOR_TRANSPARENT
	);
	if(gui_canvas_set_clip(&app->canvas,&saved)<0&&result==0)result=-1;
	return result;
}

static int calculator_draw_readout(calculator_app*app){
	gui_rect history=gui_rect_inset(&app->layout.history,app->theme.padding/2);
	gui_rect display=gui_rect_inset(&app->layout.display,app->theme.padding/2);
	gui_color display_color=app->model.error==CALCULATOR_ERROR_NONE?
		app->theme.foreground:GUI_COLOR(224,92,96,255);
	if(gui_canvas_fill_rect(&app->canvas,&app->layout.readout,app->theme.surface_alt)<0||
		gui_canvas_stroke_rect(
			&app->canvas,&app->layout.readout,app->theme.border_width?:1,
			app->focused?app->theme.focus:app->theme.border
		)<0)return -1;
	if(calculator_draw_text(
		app,&history,calculator_model_history(&app->model),app->theme.muted,true
	)<0)return -1;
	return calculator_draw_text(app,&display,app->model.display,display_color,true);
}

static bool calculator_operator_button(calculator_action action){
	return action>=CALCULATOR_ACTION_ADD&&action<=CALCULATOR_ACTION_DIVIDE;
}

static int calculator_draw_buttons(calculator_app*app){
	for(uint32_t index=0;index<CALCULATOR_BUTTON_COUNT;index++){
		gui_control*control=&app->controls[index];
		gui_theme theme=app->theme;
		calculator_action action=calculator_buttons[index].action;
		control->frame=app->layout.buttons[index];
		control->state=0;
		if(app->hover_button==index)control->state|=GUI_CONTROL_HOVER;
		if(app->pressed_button==index)control->state|=GUI_CONTROL_PRESSED;
		if(app->accessibility_focused_button==index)control->state|=GUI_CONTROL_FOCUSED;
		if(calculator_operator_button(action))theme.surface=theme.surface_alt;
		if(action==CALCULATOR_ACTION_EQUALS)
			theme.surface=theme.accent,theme.foreground=theme.accent_text;
		if(action==CALCULATOR_ACTION_CLEAR||action==CALCULATOR_ACTION_BACKSPACE)
			theme.surface=gui_theme_blend(theme.surface_alt,theme.background,96);
		if(gui_control_draw(&app->canvas,control,&theme)<0)return -1;
	}
	return 0;
}

int calculator_render(calculator_app*app){
	gui_rect title,damage;
	int saved;
	if(!app||!app->window_alive||!gui_canvas_valid(&app->canvas)){
		errno=EINVAL;
		return -1;
	}
	if(!app->model.dirty)return 0;
	if(calculator_layout_compute(
		&app->layout,app->canvas.width,app->canvas.height,&app->theme
	)<0||gui_canvas_clear(&app->canvas,app->theme.background)<0)return -1;
	title=gui_rect_inset(&app->layout.title,app->theme.padding/2);
	if(calculator_draw_text(
		app,&title,"Calculator",app->theme.foreground,false
	)<0||calculator_draw_readout(app)<0||calculator_draw_buttons(app)<0)return -1;
	if(calculator_accessibility_publish(app)<0)return -1;
	if(!gui_canvas_take_damage(&app->canvas,&damage)){
		app->model.dirty=false;
		return 0;
	}
	if(gui_window_client_damage(&app->window,&damage,++app->cookie)<0){
		saved=errno;
		(void)gui_canvas_restore_damage(&app->canvas,&damage);
		if(saved==EAGAIN)return 0;
		errno=saved;
		return -1;
	}
	if(gui_window_client_present(&app->window,false,app->cookie,NULL)<0){
		saved=errno;
		(void)gui_canvas_restore_damage(&app->canvas,&damage);
		if(saved==EAGAIN)return 0;
		errno=saved;
		return -1;
	}
	app->model.dirty=false;
	return 1;
}
