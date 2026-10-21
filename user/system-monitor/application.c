/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"system-monitor-private.h"
#include<gui/style.h>
#include<gui/i18n.h>
#include<errno.h>
#include<limits.h>
#include<string.h>

static gui_pixel_format system_monitor_canvas_format(uint32_t format){
	switch(format){
	case WINDOW_FORMAT_ARGB8888:return GUI_PIXEL_ARGB8888;
	case WINDOW_FORMAT_RGB565:return GUI_PIXEL_RGB565;
	default:return (gui_pixel_format)-1;
	}
}

static int system_monitor_canvas_init(system_monitor_app*app){
	struct window_ioctl_info info;
	gui_pixel_format format;
	if(gui_window_client_get_info(&app->window,&info)<0)return -1;
	format=system_monitor_canvas_format(info.format);
	if((int)format<0){errno=ENOTSUP;return -1;}
	if(info.width>INT32_MAX||info.height>INT32_MAX||
		info.buffer_size>SIZE_MAX||info.stride>SIZE_MAX){errno=EOVERFLOW;return -1;}
	return gui_canvas_init(
		&app->canvas,gui_window_client_pixels(&app->window),
		(size_t)info.buffer_size,info.width,info.height,(size_t)info.stride,format
	);
}

static int system_monitor_window_open(system_monitor_app*app){
	gui_window_create_options options;
	uint32_t format,width,height;
	if(gui_window_client_open(&app->window,app->output,true)<0)return -1;
	if((app->window.caps.features&(WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|
		WINDOW_FEATURE_EVENTS|WINDOW_FEATURE_INPUT|WINDOW_FEATURE_TITLE))!=
		(WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|WINDOW_FEATURE_EVENTS|
		WINDOW_FEATURE_INPUT|WINDOW_FEATURE_TITLE)){errno=ENOTSUP;return -1;}
	format=app->window.caps.supported_formats&WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888)?
		WINDOW_FORMAT_ARGB8888:WINDOW_FORMAT_RGB565;
	if(!(app->window.caps.supported_formats&WINDOW_FORMAT_BIT(format))){
		errno=ENOTSUP;
		return -1;
	}
	width=app->window.caps.width>gui_style_px(920U)?gui_style_px(920U):app->window.caps.width;
	height=app->window.caps.height>gui_style_px(640U)?gui_style_px(640U):app->window.caps.height;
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
		.border_argb=0xff47515d,
		.opacity=UINT8_MAX,
		.cookie=++app->cookie,
	};
	if(gui_window_client_set_title(&app->window,gui_i18n_tr("System Monitor"))<0||
		!width||!height||gui_window_client_create(
			&app->window,&options,NULL
		)<0||gui_window_client_map(&app->window)<0||
		/* The manager may already have resized this window. */
		gui_window_client_sync_mapping(&app->window)<0||
		system_monitor_canvas_init(app)<0)return -1;
	app->window_alive=true;
	return 0;
}

int system_monitor_app_init(
	system_monitor_app*app,const system_monitor_config*config
){
	const system_monitor_backend_ops*backend;
	if(!app||!config||config->output>WINDOW_OUTPUT_INDEX_MAX){errno=EINVAL;return -1;}
	memset(app,0,sizeof(*app));
	backend=config->backend?:&system_monitor_proc_backend;
	if(system_monitor_model_init(
		&app->model,backend,config->backend_opaque,config->interval_ms
	)<0)return -1;
	gui_window_client_init(&app->window);
	if(config->window_ops&&gui_window_client_set_ops(
		&app->window,config->window_ops,config->window_opaque
	)<0){system_monitor_model_destroy(&app->model);return -1;}
	gui_theme_load(&app->theme);
	app->theme=gui_style_current()->theme;
	if(system_monitor_accessibility_init(&app->accessibility)<0){
		system_monitor_model_destroy(&app->model);
		return -1;
	}
	app->output=config->output;
	app->pressed_hit=SYSTEM_MONITOR_HIT_NONE;
	app->initialized=true;
	return 0;
}

int system_monitor_app_open(system_monitor_app*app){
	if(!app||!app->initialized){errno=EINVAL;return -1;}
	if(app->running){errno=EBUSY;return -1;}
	if(system_monitor_window_open(app)<0)goto fail;
	if(system_monitor_model_refresh(&app->model,true)<0&&
		!app->model.valid)goto fail;
	app->running=true,app->model.dirty=true;
	if(system_monitor_render(app)<0)goto fail;
	return 0;
fail:
	{
		int saved=errno;
		(void)system_monitor_app_destroy(app);
		errno=saved;
	}
	return -1;
}

int system_monitor_app_reconfigure(system_monitor_app*app){
	if(!app||!app->window_alive){errno=EINVAL;return -1;}
	if(gui_window_client_remap(&app->window)<0||
		system_monitor_canvas_init(app)<0)return -1;
	system_monitor_render_cache_reset(app);
	system_monitor_input_reset(app),app->model.dirty=true;
	return 1;
}

static int system_monitor_wait_timeout(system_monitor_app*app,int requested){
	uint64_t now,remaining;
	if(app->model.paused)return requested;
	if(system_monitor_model_now(&app->model,&now)<0)return requested;
	if(now>=app->model.next_refresh_ms)return 0;
	remaining=app->model.next_refresh_ms-now;
	if(remaining>INT_MAX)remaining=INT_MAX;
	if(requested<0||(uint64_t)requested>remaining)return (int)remaining;
	return requested;
}

int system_monitor_app_step(system_monitor_app*app,int timeout_ms){
	struct window_event event;
	uint64_t now;
	int result,wait_timeout;
	if(!app||!app->initialized){errno=EINVAL;return -1;}
	if(!app->running)return 0;
	if(app->window.mapping_stale){
		if(system_monitor_app_reconfigure(app)<0||system_monitor_render(app)<0)return -1;
		if(app->window.mapping_stale)return 1;
	}
	if(timeout_ms<0||timeout_ms>GUI_I18N_POLL_INTERVAL_MS)
		timeout_ms=GUI_I18N_POLL_INTERVAL_MS;
	wait_timeout=system_monitor_wait_timeout(app,timeout_ms);
	result=gui_window_client_wait_event(&app->window,&event,wait_timeout);
	if(result<0){if(errno==EINTR)return 1;return -1;}
	if(result>0){
		if(system_monitor_handle_event(app,&event)<0)return -1;
		while(app->running&&(result=gui_window_client_next_event(
			&app->window,&event
		))>0)if(system_monitor_handle_event(app,&event)<0)return -1;
		if(result<0)return -1;
	}
	if(gui_i18n_sync_prefs(NULL)){
		if(gui_window_client_set_title(
			&app->window,gui_i18n_tr("System Monitor")
		)<0)return -1;
		system_monitor_render_cache_reset(app);
		app->model.dirty=true;
	}
	if(gui_style_update(app->canvas.width)){
		app->theme=gui_style_current()->theme;
		system_monitor_render_cache_reset(app);
		app->model.dirty=true;
	}
	if(app->running&&!app->model.paused&&
		system_monitor_model_now(&app->model,&now)==0&&
		now>=app->model.next_refresh_ms)
		(void)system_monitor_model_refresh(&app->model,false);
	if(app->window_alive&&app->model.dirty&&system_monitor_render(app)<0)return -1;
	return app->running?1:0;
}

int system_monitor_app_destroy(system_monitor_app*app){
	int saved=0;
	if(!app)return 0;
	if(app->window.created&&gui_window_client_destroy(&app->window)<0)saved=errno;
	if(gui_window_client_close(&app->window)<0&&!saved)saved=errno;
	app->initialized=false,app->running=false,app->window_alive=false;
	system_monitor_render_cache_destroy(app);
	system_monitor_accessibility_destroy(&app->accessibility);
	system_monitor_model_destroy(&app->model);
	if(saved){errno=saved;return -1;}
	return 0;
}
