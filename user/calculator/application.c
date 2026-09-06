/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"calculator-private.h"
#include<errno.h>
#include<limits.h>
#include<string.h>

static gui_pixel_format calculator_canvas_format(uint32_t format){
	switch(format){
	case WINDOW_FORMAT_ARGB8888:return GUI_PIXEL_ARGB8888;
	case WINDOW_FORMAT_RGB565:return GUI_PIXEL_RGB565;
	default:return (gui_pixel_format)-1;
	}
}

static int calculator_canvas_setup(calculator_app*app){
	struct window_ioctl_info info;
	gui_pixel_format format;
	if(gui_window_client_get_info(&app->window,&info)<0)return -1;
	format=calculator_canvas_format(info.format);
	if((int)format<0||info.width>INT32_MAX||info.height>INT32_MAX||
		info.stride>SIZE_MAX||info.buffer_size>SIZE_MAX){errno=ENOTSUP;return -1;}
	return gui_canvas_init(
		&app->canvas,gui_window_client_pixels(&app->window),
		(size_t)info.buffer_size,info.width,info.height,(size_t)info.stride,format
	);
}

static int calculator_window_open(calculator_app*app){
	gui_window_create_options options;
	uint32_t format,width,height;
	if(gui_window_client_open(&app->window,app->output,true)<0)return -1;
	if((app->window.caps.features&(WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|
		WINDOW_FEATURE_EVENTS|WINDOW_FEATURE_INPUT))!=
		(WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|WINDOW_FEATURE_EVENTS|
		WINDOW_FEATURE_INPUT)){errno=ENOTSUP;return -1;}
	if(app->window.caps.features&WINDOW_FEATURE_TITLE)
		if(gui_window_client_set_title(&app->window,"Calculator")<0)return -1;
	format=app->window.caps.supported_formats&WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888)?
		WINDOW_FORMAT_ARGB8888:WINDOW_FORMAT_RGB565;
	if(!(app->window.caps.supported_formats&WINDOW_FORMAT_BIT(format))){errno=ENOTSUP;return -1;}
	width=app->window.caps.width>420?420:app->window.caps.width;
	height=app->window.caps.height>560?560:app->window.caps.height;
	options=(gui_window_create_options){
		.flags=WINDOW_CREATE_VISIBLE,
		.id=WINDOW_UAPI_ID_AUTO,
		.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.x=app->window.caps.width>width?(app->window.caps.width-width)/2:0,
		.y=app->window.caps.height>height?(app->window.caps.height-height)/2:0,
		.width=width,
		.height=height,
		.border_width=1,
		.format=format,
		.border_argb=0xff3f4a5a,
		.opacity=UINT8_MAX,
		.cookie=++app->cookie,
	};
	if(!width||!height||gui_window_client_create(&app->window,&options,NULL)<0||
		gui_window_client_map(&app->window)<0||calculator_canvas_setup(app)<0)return -1;
	app->window_alive=true;
	return 0;
}

int calculator_app_init(calculator_app*app,const calculator_config*config){
	if(!app||!config||config->output>WINDOW_OUTPUT_INDEX_MAX){errno=EINVAL;return -1;}
	memset(app,0,sizeof(*app));
	calculator_model_init(&app->model);
	gui_theme_default(&app->theme);
	gui_window_client_init(&app->window);
	if(config->window_ops&&gui_window_client_set_ops(
		&app->window,config->window_ops,config->window_opaque
	)<0)return -1;
	app->output=config->output;
	app->hover_button=CALCULATOR_BUTTON_NONE;
	app->pressed_button=CALCULATOR_BUTTON_NONE;
	app->accessibility_focused_button=CALCULATOR_BUTTON_NONE;
	for(unsigned index=0;index<CALCULATOR_BUTTON_COUNT;index++)
		gui_control_init(
			&app->controls[index],GUI_CONTROL_BUTTON,
			calculator_buttons[index].label
		);
	app->initialized=true;
	return 0;
}

int calculator_app_open(calculator_app*app){
	if(!app||!app->initialized){errno=EINVAL;return -1;}
	if(app->running){errno=EBUSY;return -1;}
	if(calculator_window_open(app)<0)goto fail;
	app->running=true;
	app->focused=true;
	app->model.dirty=true;
	if(calculator_render(app)<0)goto fail;
	return 0;
fail:
	{
		int saved=errno;
		(void)calculator_app_destroy(app);
		errno=saved;
	}
	return -1;
}

int calculator_app_reconfigure(calculator_app*app){
	if(!app||!app->window_alive){errno=EINVAL;return -1;}
	if(gui_window_client_remap(&app->window)<0||calculator_canvas_setup(app)<0)return -1;
	app->hover_button=CALCULATOR_BUTTON_NONE;
	app->pressed_button=CALCULATOR_BUTTON_NONE;
	app->touch_pressed=false;
	app->model.dirty=true;
	return 1;
}

int calculator_app_step(calculator_app*app,int timeout_ms){
	struct window_event event;
	int result;
	if(!app||!app->initialized){errno=EINVAL;return -1;}
	if(!app->running)return 0;
	if(app->window.mapping_stale){
		if(calculator_app_reconfigure(app)<0||calculator_render(app)<0)return -1;
		if(app->window.mapping_stale)return 1;
	}
	result=gui_window_client_wait_event(&app->window,&event,timeout_ms);
	if(result<0){if(errno==EINTR)return 1;return -1;}
	if(result>0){
		if(calculator_handle_event(app,&event)<0)return -1;
		while(app->running&&(result=gui_window_client_next_event(
			&app->window,&event
		))>0)if(calculator_handle_event(app,&event)<0)return -1;
		if(result<0)return -1;
	}
	if(app->window_alive&&app->model.dirty&&calculator_render(app)<0)return -1;
	return app->running?1:0;
}

int calculator_app_destroy(calculator_app*app){
	int saved=0;
	if(!app)return 0;
	if(app->window.created&&gui_window_client_destroy(&app->window)<0)saved=errno;
	if(gui_window_client_close(&app->window)<0&&!saved)saved=errno;
	calculator_model_destroy(&app->model);
	app->initialized=false;
	app->running=false;
	app->window_alive=false;
	if(saved){errno=saved;return -1;}
	return 0;
}
