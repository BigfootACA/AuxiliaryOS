/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"settings-private.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>

static gui_pixel_format settings_canvas_format(uint32_t format){
	switch(format){
	case WINDOW_FORMAT_ARGB8888:return GUI_PIXEL_ARGB8888;
	case WINDOW_FORMAT_RGB565:return GUI_PIXEL_RGB565;
	default:return (gui_pixel_format)-1;
	}
}

static int settings_canvas_init(settings_app*app){
	struct window_ioctl_info info;
	gui_pixel_format format;
	if(gui_window_client_get_info(&app->window,&info)<0)return -1;
	format=settings_canvas_format(info.format);
	if((int)format<0){errno=ENOTSUP;return -1;}
	if(info.width>INT32_MAX||info.height>INT32_MAX||
		info.buffer_size>SIZE_MAX||info.stride>SIZE_MAX){errno=EOVERFLOW;return -1;}
	if(gui_canvas_init(
		&app->canvas,gui_window_client_pixels(&app->window),
		(size_t)info.buffer_size,info.width,info.height,(size_t)info.stride,format
	)<0)return -1;
	return settings_model_set_display(&app->model,&app->window.caps,&info);
}

static int settings_window_open(settings_app*app){
	gui_window_create_options options;
	uint32_t format,width,height;
	if(gui_window_client_open(&app->window,app->output,true)<0)return -1;
	if((app->window.caps.features&(WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|
		WINDOW_FEATURE_EVENTS|WINDOW_FEATURE_INPUT))!=
		(WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|WINDOW_FEATURE_EVENTS|
		WINDOW_FEATURE_INPUT)){errno=ENOTSUP;return -1;}
	format=app->window.caps.supported_formats&WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888)?
		WINDOW_FORMAT_ARGB8888:WINDOW_FORMAT_RGB565;
	if(!(app->window.caps.supported_formats&WINDOW_FORMAT_BIT(format))){errno=ENOTSUP;return -1;}
	if(app->window.caps.features&WINDOW_FEATURE_TITLE)
		if(gui_window_client_set_title(&app->window,"Settings")<0)return -1;
	width=app->window.caps.width>760?760:app->window.caps.width;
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
		.border_argb=0xff4d5663,
		.opacity=UINT8_MAX,
		.cookie=++app->cookie,
	};
	if(!width||!height||gui_window_client_create(
		&app->window,&options,NULL
	)<0||gui_window_client_map(&app->window)<0||settings_canvas_init(app)<0)return -1;
	app->window_alive=true;
	return 0;
}

int settings_app_init(settings_app*app,const settings_config*config){
	const settings_backend_ops*backend;
	if(!app||!config||config->output>WINDOW_OUTPUT_INDEX_MAX||
		config->theme>=SETTINGS_THEME_COUNT||config->density>=SETTINGS_DENSITY_COUNT){
		errno=EINVAL;
		return -1;
	}
	memset(app,0,sizeof(*app));
	backend=config->backend?:&settings_posix_backend;
	if(settings_model_init(
		&app->model,backend,config->backend_opaque,config->theme,config->density
	)<0)return -1;
	gui_window_client_init(&app->window);
	if(config->window_ops&&gui_window_client_set_ops(
		&app->window,config->window_ops,config->window_opaque
	)<0)return -1;
	app->output=config->output;
	app->hover_hit=SETTINGS_HIT_NONE,app->pressed_hit=SETTINGS_HIT_NONE;
	app->accessibility_focused_hit=SETTINGS_HIT_NONE;
	app->initialized=true;
	return 0;
}

int settings_app_open(settings_app*app){
	if(!app||!app->initialized){errno=EINVAL;return -1;}
	if(app->running){errno=EBUSY;return -1;}
	if(settings_window_open(app)<0)goto fail;
	(void)settings_model_refresh(&app->model,SETTINGS_PAGE_NETWORK);
	(void)settings_model_refresh(&app->model,SETTINGS_PAGE_SYSTEM);
	app->running=true,app->model.dirty=true;
	if(settings_render(app)<0)goto fail;
	return 0;
fail:
	{
		int saved=errno;
		(void)settings_app_destroy(app);
		errno=saved;
	}
	return -1;
}

int settings_app_reconfigure(settings_app*app){
	if(!app||!app->window_alive){errno=EINVAL;return -1;}
	if(gui_window_client_remap(&app->window)<0||settings_canvas_init(app)<0)return -1;
	app->hover_hit=SETTINGS_HIT_NONE,app->pressed_hit=SETTINGS_HIT_NONE;
	app->touch_pressed=false,app->model.dirty=true;
	return 1;
}

int settings_app_step(settings_app*app,int timeout_ms){
	struct window_event event;
	int result;
	if(!app||!app->initialized){errno=EINVAL;return -1;}
	if(!app->running)return 0;
	if(app->window.mapping_stale){
		if(settings_app_reconfigure(app)<0||settings_render(app)<0)return -1;
		if(app->window.mapping_stale)return 1;
	}
	result=gui_window_client_wait_event(&app->window,&event,timeout_ms);
	if(result<0){if(errno==EINTR)return 1;return -1;}
	if(result>0){
		if(settings_handle_event(app,&event)<0)return -1;
		while(app->running&&(result=gui_window_client_next_event(
			&app->window,&event
		))>0)if(settings_handle_event(app,&event)<0)return -1;
		if(result<0)return -1;
	}
	if(app->window_alive&&app->model.dirty&&settings_render(app)<0)return -1;
	return app->running?1:0;
}

int settings_app_destroy(settings_app*app){
	int saved=0;
	if(!app)return 0;
	if(app->window.created&&gui_window_client_destroy(&app->window)<0)saved=errno;
	if(gui_window_client_close(&app->window)<0&&!saved)saved=errno;
	free(app->accessibility_nodes);
	app->accessibility_nodes=NULL,app->accessibility_capacity=0;
	memset(&app->accessibility_tree,0,sizeof(app->accessibility_tree));
	settings_model_destroy(&app->model);
	app->initialized=false,app->running=false,app->window_alive=false;
	if(saved){errno=saved;return -1;}
	return 0;
}
