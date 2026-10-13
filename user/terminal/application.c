/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"terminal-private.h"
#include<gui/style.h>
#include<errno.h>
#include<fcntl.h>
#include<linux/input-event-codes.h>
#include<limits.h>
#include<signal.h>
#include<stdlib.h>
#include<string.h>
#include<sys/ioctl.h>
#include<sys/wait.h>
#include<unistd.h>
#include<gui/i18n.h>

static bool terminal_backend_valid(const terminal_backend_ops*backend){
	return backend&&backend->spawn&&backend->read&&backend->write&&
		backend->resize&&backend->close&&backend->poll&&backend->wait&&
		backend->signal_group;
}

bool terminal_app_wants_ime(const terminal_app*app){
	return app&&app->running&&app->window_alive&&app->focused;
}

static gui_pixel_format terminal_canvas_format(uint32_t format){
	switch(format){
	case WINDOW_FORMAT_ARGB8888:return GUI_PIXEL_ARGB8888;
	case WINDOW_FORMAT_RGB565:return GUI_PIXEL_RGB565;
	default:return (gui_pixel_format)-1;
	}
}

static int terminal_canvas_init(terminal_app*app){
	struct window_ioctl_info info;
	gui_pixel_format format;
	if(gui_window_client_get_info(&app->window,&info)<0)return -1;
	format=terminal_canvas_format(info.format);
	if((int)format<0||info.width>INT32_MAX||info.height>INT32_MAX||
		info.stride>SIZE_MAX||info.buffer_size>SIZE_MAX){errno=ENOTSUP;return -1;}
	if(gui_canvas_init(
		&app->canvas,gui_window_client_pixels(&app->window),
		(size_t)info.buffer_size,info.width,info.height,(size_t)info.stride,format
	)<0)return -1;
	app->terminal_frame=(gui_rect){
		.x=info.width>TERMINAL_PADDING*2?TERMINAL_PADDING:0,
		.y=info.height>TERMINAL_PADDING*2?TERMINAL_PADDING:0,
		.width=info.width>TERMINAL_PADDING*2?
			info.width-TERMINAL_PADDING*2:info.width,
		.height=info.height>TERMINAL_PADDING*2?
			info.height-TERMINAL_PADDING*2:info.height,
	};
	return 0;
}

static void terminal_calculate_geometry(
	const terminal_app*app,size_t*columns,size_t*rows
){
	uint32_t line_height=(uint32_t)app->font->glyph_height+app->font->line_gap;
	uint32_t width=app->terminal_frame.width,height=app->terminal_frame.height;
	*columns=width/app->font->advance,*rows=line_height?height/line_height:0;
	if(!*columns)*columns=1;
	if(!*rows)*rows=1;
	if(*columns>TERMINAL_MAX_COLUMNS)*columns=TERMINAL_MAX_COLUMNS;
	if(*rows>TERMINAL_MAX_ROWS)*rows=TERMINAL_MAX_ROWS;
}

static int terminal_create_screen(terminal_app*app,size_t columns,size_t rows){
	return terminal_app_resize_screen(app,columns,rows);
}

static int terminal_window_setup(terminal_app*app){
	gui_window_create_options options;
	uint64_t requested_width,requested_height;
	uint32_t line_height;
	uint32_t format;
	if(gui_window_client_open(&app->window,app->output,true)<0)return -1;
	if((app->window.caps.features&(WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|
		WINDOW_FEATURE_EVENTS|WINDOW_FEATURE_INPUT))!=
		(WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|WINDOW_FEATURE_EVENTS|
		WINDOW_FEATURE_INPUT)){errno=ENOTSUP;return -1;}
	format=app->window.caps.supported_formats&WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888)?
		WINDOW_FORMAT_ARGB8888:WINDOW_FORMAT_RGB565;
	if(!(app->window.caps.supported_formats&WINDOW_FORMAT_BIT(format))){errno=ENOTSUP;return -1;}
	if((app->window.caps.features&WINDOW_FEATURE_TITLE)&&
		gui_window_client_set_title(&app->window,app->title)<0)return -1;
	line_height=(uint32_t)app->font->glyph_height+app->font->line_gap;
	requested_width=app->requested_columns*app->font->advance+TERMINAL_PADDING*2;
	requested_height=app->requested_rows*line_height+TERMINAL_PADDING*2;
	options=(gui_window_create_options){
		.flags=WINDOW_CREATE_VISIBLE,
		.id=WINDOW_UAPI_ID_AUTO,
		.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.x=requested_width<app->window.caps.width?
			(app->window.caps.width-(int64_t)requested_width)/2:0,
		.y=requested_height<app->window.caps.height?
			(app->window.caps.height-(int64_t)requested_height)/2:0,
		.width=requested_width<app->window.caps.width?
			(uint32_t)requested_width:app->window.caps.width,
		.height=requested_height<app->window.caps.height?
			(uint32_t)requested_height:app->window.caps.height,
		.format=format,
		.border_width=1,
		.border_argb=0xff303030,
		.opacity=UINT8_MAX,
		.cookie=++app->cookie,
	};
	if(!options.width||!options.height||gui_window_client_create(
		&app->window,&options,NULL
	)<0||gui_window_client_map(&app->window)<0||
		/* The manager may already have resized this window. */
		gui_window_client_sync_mapping(&app->window)<0||
		terminal_canvas_init(app)<0)return -1;
	app->window_alive=true;
	return 0;
}

static int terminal_resize_pty(terminal_app*app){
	struct winsize winsize={
		.ws_row=(uint16_t)app->screen.rows,
		.ws_col=(uint16_t)app->screen.columns,
	};
	if(!winsize.ws_row||!winsize.ws_col||app->pty_fd<0)return 0;
	return app->backend->resize(app->backend_opaque,app->pty_fd,&winsize);
}

int terminal_app_configure_window(terminal_app*app,bool remap){
	size_t columns,rows;
	struct window_ioctl_info info;
	if(!app||!app->window_alive){errno=EINVAL;return -1;}
	if(gui_window_client_get_info(&app->window,&info)<0)return -1;
	if(remap&&gui_window_client_remap(&app->window)<0)return -1;
	if(terminal_canvas_init(app)<0)return -1;
	/*
	 * A grown surface arrives with whatever the allocation held, and the cell
	 * renderer only paints its own grid, so clear the new canvas first.
	 */
	if(gui_canvas_clear(&app->canvas,app->theme.background)<0)return -1;
	terminal_calculate_geometry(app,&columns,&rows);
	if(columns!=app->screen.columns||rows!=app->screen.rows){
		if(terminal_app_resize_screen(app,columns,rows)<0)return -1;
		if(terminal_resize_pty(app)<0)return -1;
	}
	app->dirty=true;
	return 0;
}

static int terminal_handle_touch(
	terminal_app*app,const struct window_event*event
){
	const struct window_event_input*input=&event->input;
	switch(event->type){
	case WINDOW_EVENT_TOUCH_DOWN:return terminal_app_selection_begin(
		app,input->local_x,input->local_y,input->slot,true
	);
	case WINDOW_EVENT_TOUCH_MOTION:return terminal_app_selection_update(
		app,input->local_x,input->local_y,input->slot,true
	);
	case WINDOW_EVENT_TOUCH_UP:return terminal_app_selection_end(
		app,input->local_x,input->local_y,input->slot,true
	);
	case WINDOW_EVENT_TOUCH_CANCEL:
		if(!app->selecting||!app->touch_selecting||app->selection_slot!=input->slot)return 0;
		terminal_app_selection_cancel(app);
		return 0;
	default:return 0;
	}
}

int terminal_app_handle_event(
	terminal_app*app,const struct window_event*event
){
	int result;
	if(!app||!event){errno=EINVAL;return -1;}
	if(event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	if(event->type==WINDOW_EVENT_ACCESSIBILITY_ACTION)
		return terminal_accessibility_handle_event(app,event);
	if(event->flags&WINDOW_EVENT_OVERFLOW){
		terminal_app_keyboard_reset(app);
		gui_scroll_axis_input_reset(&app->wheel_input);
		terminal_app_selection_cancel(app);
		app->search_pointer_down=false;
		app->search_pointer_target=TERMINAL_SEARCH_TARGET_NONE;
		app->pointer_buttons=0;
	}
	switch(event->type){
	case WINDOW_EVENT_CONFIGURE:
		/*
		 * Repaint on every configure. A geometry change that keeps the
		 * buffer can still leave the surface holding what was there
		 * before, and the renderer only runs while the screen is dirty.
		 */
		if(!gui_window_client_event_replaces_buffer(&app->window,event)){
			app->dirty=true;
			return 0;
		}
		return terminal_app_configure_window(app,true);
	case WINDOW_EVENT_DESTROYED:
		app->window_alive=false,app->running=false;
		terminal_app_keyboard_reset(app);
		gui_scroll_axis_input_reset(&app->wheel_input);
		return 0;
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:
		app->focused=true,app->dirty=true;
		if(app->screen.focus_reporting)
			return terminal_app_queue_input(app,"\033[I",3);
		return 0;
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
		app->focused=false,terminal_app_keyboard_reset(app),app->dirty=true;
		gui_scroll_axis_input_reset(&app->wheel_input);
		if(app->screen.focus_reporting)
			return terminal_app_queue_input(app,"\033[O",3);
		return 0;
	case WINDOW_EVENT_KEYBOARD_RESET:
		terminal_app_keyboard_reset(app);
		gui_scroll_axis_input_reset(&app->wheel_input);
		return 0;
	case WINDOW_EVENT_KEYBOARD_KEY:
		if(!app->focused||event->input.input_type!=EV_KEY)return 0;
		return terminal_app_key(
			app,event->input.input_code,event->input.input_value
		);
	case WINDOW_EVENT_POINTER_ENTER:return 0;
	case WINDOW_EVENT_POINTER_LEAVE:case WINDOW_EVENT_POINTER_MOTION:
	case WINDOW_EVENT_POINTER_BUTTON:case WINDOW_EVENT_POINTER_AXIS:
	case WINDOW_EVENT_POINTER_CANCEL:
		if(app->search_active&&(result=terminal_app_search_input(app,event)))
			return result<0?-1:0;
		return terminal_app_pointer_event(app,event);
	case WINDOW_EVENT_TOUCH_DOWN:case WINDOW_EVENT_TOUCH_MOTION:
	case WINDOW_EVENT_TOUCH_UP:case WINDOW_EVENT_TOUCH_CANCEL:
		if(app->search_active&&(result=terminal_app_search_input(app,event)))
			return result<0?-1:0;
		return terminal_handle_touch(app,event);
	default:return 0;
	}
}

static int terminal_drain_window(terminal_app*app){
	struct window_event event;
	int result,count=0;
	while((result=gui_window_client_next_event(&app->window,&event))>0){
		if(terminal_app_handle_event(app,&event)<0)return -1;
		count++;
	}
	if(result<0)return -1;
	return count;
}

static int terminal_read_pty(terminal_app*app,bool hung_up){
	uint8_t buffer[2048];
	for(;;){
		ssize_t length=app->backend->read(
			app->backend_opaque,app->pty_fd,buffer,sizeof(buffer)
		);
		if(length<0){
			if(errno==EINTR)continue;
			if(errno==EAGAIN||errno==EWOULDBLOCK){
				if(hung_up)app->pty_eof=true;
				return 0;
			}
			if(errno==EIO||errno==EPIPE){app->pty_eof=true;return 0;}
			return -1;
		}
		if(!length){app->pty_eof=true;return 0;}
		if(terminal_app_feed_output(app,buffer,(size_t)length)<0)return -1;
	}
}

static int terminal_reap_child(terminal_app*app){
	pid_t result;
	if(!app->child_running)return 0;
	result=app->backend->wait(
		app->backend_opaque,app->child,&app->child_status,WNOHANG
	);
	if(result<0){
		if(errno==EINTR)return 0;
		if(errno==ECHILD)app->child_running=false,app->child_status_valid=false;
		else return -1;
	}else if(result==app->child)
		app->child_running=false,app->child_status_valid=true;
	if(!app->child_running&&app->pty_eof)app->running=false;
	return 0;
}

int terminal_app_step(terminal_app*app,int timeout_ms){
	struct pollfd fds[2];
	short pty_events=POLLIN;
	int result;
	if(!app||!app->initialized){errno=EINVAL;return -1;}
	if(!app->running)return 0;
	if(app->window.mapping_stale){
		if(terminal_app_configure_window(app,true)<0||terminal_app_render(app)<0)return -1;
		if(app->window.mapping_stale)return 1;
	}
	if(app->input_offset<app->input_length)pty_events|=POLLOUT;
	fds[0]=(struct pollfd){.fd=app->window.fd,.events=POLLIN};
	fds[1]=(struct pollfd){.fd=app->pty_fd,.events=pty_events};
	result=app->backend->poll(app->backend_opaque,fds,2,timeout_ms);
	if(result<0){if(errno==EINTR)return 1;return -1;}
	if(fds[0].revents&(POLLIN|POLLERR|POLLHUP|POLLNVAL)){
		int drained=terminal_drain_window(app);
		if(drained<0&&errno!=EAGAIN)return -1;
		if(!drained&&(fds[0].revents&(POLLERR|POLLHUP|POLLNVAL)))
			app->window_alive=false,app->running=false;
	}
	if(fds[1].revents&(POLLIN|POLLHUP|POLLERR|POLLNVAL))
		if(terminal_read_pty(
			app,(fds[1].revents&(POLLHUP|POLLERR|POLLNVAL))!=0
		)<0)return -1;
	if(fds[1].revents&POLLOUT)
		if(terminal_app_flush_input(app)<0)return -1;
	if(terminal_reap_child(app)<0)return -1;
	if(app->window_alive&&app->dirty&&terminal_app_render(app)<0)return -1;
	return app->running?1:0;
}

int terminal_app_init(terminal_app*app,const terminal_config*config){
	if(!app||!config||!terminal_backend_valid(config->backend?:&terminal_posix_backend)||
		!config->command||!config->command[0]||
		(config->arguments&&!config->arguments[0])||config->output>WINDOW_OUTPUT_INDEX_MAX||
		config->columns>TERMINAL_MAX_COLUMNS||config->rows>TERMINAL_MAX_ROWS||
		config->scrollback_rows>TERMINAL_MAX_SCROLLBACK){errno=EINVAL;return -1;}
	memset(app,0,sizeof(*app));
	app->backend=config->backend?:&terminal_posix_backend;
	app->backend_opaque=config->backend?config->backend_opaque:NULL;
	app->command=config->command,app->arguments=config->arguments;
	app->output=config->output;
	app->requested_columns=config->columns?:TERMINAL_DEFAULT_COLUMNS;
	app->requested_rows=config->rows?:TERMINAL_DEFAULT_ROWS;
	app->history_capacity=config->scrollback_rows;
	app->pty_fd=-1,app->child=-1,app->font=gui_font_i18n();
	strlcpy(app->title,gui_i18n_tr("Terminal"),sizeof(app->title));
	app->title_is_default=true;
	gui_theme_load(&app->theme);
	app->theme=gui_style_current()->theme;
	gui_window_client_init(&app->window);
	if(config->window_ops&&gui_window_client_set_ops(
		&app->window,config->window_ops,config->window_opaque
	)<0)return -1;
	app->initialized=true;
	return 0;
}

/*
 * The screen follows the palette instead of a hard-coded black, so the light
 * theme gets a light terminal and every application shares one background.
 */
static bool terminal_color_equal(gui_color first,gui_color second){
	return first.red==second.red&&first.green==second.green&&
		first.blue==second.blue&&first.alpha==second.alpha;
}

static void terminal_recolor_cells(
	gui_terminal_cell*cells,size_t count,gui_color old_foreground,
	gui_color old_background,gui_color foreground,gui_color background
){
	if(!cells)return;
	for(size_t index=0;index<count;index++){
		if(!cells[index].foreground_indexed&&terminal_color_equal(
			cells[index].foreground,old_foreground
		))cells[index].foreground=foreground;
		if(!cells[index].background_indexed&&terminal_color_equal(
			cells[index].background,old_background
		))cells[index].background=background;
	}
}

void terminal_app_apply_palette_to(gui_terminal*screen,const gui_theme*theme){
	if(!screen||!theme)return;
	screen->default_foreground=theme->foreground;
	screen->default_background=theme->background;
	if(!screen->foreground_indexed)screen->foreground=theme->foreground;
	if(!screen->background_indexed)screen->background=theme->background;
}

void terminal_app_apply_palette(terminal_app*app){
	gui_color foreground,background;
	if(!app)return;
	foreground=app->screen.default_foreground;
	background=app->screen.default_background;
	terminal_app_apply_palette_to(&app->screen,&app->theme);
	if(terminal_color_equal(foreground,app->theme.foreground)&&
		terminal_color_equal(background,app->theme.background))return;
	/* Cells left in the old default colours follow the new palette. */
	terminal_recolor_cells(
		app->screen_cells,app->screen.cell_count,foreground,background,
		app->theme.foreground,app->theme.background
	);
	terminal_recolor_cells(
		app->alternate_cells,app->screen.cell_count,foreground,background,
		app->theme.foreground,app->theme.background
	);
	terminal_recolor_cells(
		app->history_cells,app->history_capacity*app->screen.columns,
		foreground,background,app->theme.foreground,app->theme.background
	);
}

bool terminal_app_theme_changed(terminal_app*app){
	if(!app||!app->initialized)return false;
	if(!gui_style_update(app->canvas.width))return false;
	app->theme=gui_style_current()->theme;
	terminal_app_apply_palette(app);
	app->dirty=true;
	return true;
}

int terminal_app_locale_changed(terminal_app*app){
	const gui_font*font;
	size_t columns,rows;
	if(!app||!app->initialized){errno=EINVAL;return -1;}
	if(app->title_is_default){
		strlcpy(app->title,gui_i18n_tr("Terminal"),sizeof(app->title));
		if(app->window_alive&&(app->window.caps.features&WINDOW_FEATURE_TITLE)&&
			gui_window_client_set_title(&app->window,app->title)<0)return -1;
	}
	font=gui_font_i18n();
	if(font!=app->font){
		app->font=font;
		if(app->window_alive&&app->screen_cells){
			terminal_calculate_geometry(app,&columns,&rows);
			if((columns!=app->screen.columns||rows!=app->screen.rows)&&
				(terminal_app_resize_screen(app,columns,rows)<0||terminal_resize_pty(app)<0))return -1;
		}
	}
	app->dirty=true;
	return 0;
}

int terminal_app_open(terminal_app*app){
	struct winsize winsize;
	char*default_arguments[2];
	char*const*arguments=app->arguments;
	size_t columns,rows;
	if(!app||!app->initialized){errno=EINVAL;return -1;}
	if(app->running){errno=EBUSY;return -1;}
	if(terminal_window_setup(app)<0)goto fail;
	terminal_calculate_geometry(app,&columns,&rows);
	if(app->requested_columns&&app->requested_columns<columns)columns=app->requested_columns;
	if(app->requested_rows&&app->requested_rows<rows)rows=app->requested_rows;
	if(terminal_create_screen(app,columns,rows)<0)goto fail;
	winsize=(struct winsize){.ws_row=(uint16_t)rows,.ws_col=(uint16_t)columns};
	if(!arguments){
		default_arguments[0]=(char*)app->command,default_arguments[1]=NULL;
		arguments=default_arguments;
	}
	if((app->child=app->backend->spawn(
		app->backend_opaque,&app->pty_fd,&winsize,app->command,(char*const*)arguments
	))<0)goto fail;
	app->child_running=true,app->focused=true,app->running=true;
	app->dirty=true;
	if(terminal_app_render(app)<0)goto fail;
	return 0;
	fail:
	{
		int saved=errno;
		(void)terminal_app_destroy(app);
		errno=saved;
	}
	return -1;
}

void terminal_app_request_stop(terminal_app*app){
	if(app)app->running=false;
}

int terminal_app_exit_status(const terminal_app*app){
	if(!app||!app->child_status_valid)return 0;
	if(WIFEXITED(app->child_status))return WEXITSTATUS(app->child_status);
	if(WIFSIGNALED(app->child_status))return 128+WTERMSIG(app->child_status);
	return 1;
}

int terminal_app_destroy(terminal_app*app){
	int saved=0;
	if(!app)return 0;
	if(app->child_running){
		if(app->backend->signal_group(app->backend_opaque,app->child,SIGHUP)<0&&errno!=ESRCH&&!saved)
			saved=errno;
		if(app->backend->signal_group(app->backend_opaque,app->child,SIGTERM)<0&&errno!=ESRCH&&!saved)
			saved=errno;
	}
	if(app->pty_fd>=0){
		if(app->backend->close(app->backend_opaque,app->pty_fd)<0&&!saved)saved=errno;
		app->pty_fd=-1;
	}
	if(app->child_running){
		pid_t result;
		do result=app->backend->wait(
			app->backend_opaque,app->child,&app->child_status,WNOHANG
		);while(result<0&&errno==EINTR);
		if(!result){
			if(app->backend->signal_group(
				app->backend_opaque,app->child,SIGKILL
			)<0&&errno!=ESRCH&&!saved)saved=errno;
			do result=app->backend->wait(
				app->backend_opaque,app->child,&app->child_status,0
			);while(result<0&&errno==EINTR);
		}
		if(result==app->child)app->child_running=false,app->child_status_valid=true;
		else if(result<0&&!saved)saved=errno;
	}
	if(app->window.created&&(gui_window_client_destroy(&app->window)<0&&!saved))saved=errno;
	if(gui_window_client_close(&app->window)<0&&!saved)saved=errno;
	free(app->screen_cells),free(app->alternate_cells),free(app->view_cells);
	free(app->history_cells);
	free(app->input_buffer),free(app->clipboard),free(app->search_query);
	free(app->accessibility_text);
	app->screen_cells=NULL,app->alternate_cells=NULL,app->view_cells=NULL;
	app->history_cells=NULL;
	app->input_buffer=NULL,app->clipboard=NULL,app->search_query=NULL;
	app->accessibility_text=NULL;
	app->accessibility_text_capacity=0,app->accessibility_text_length=0;
	app->initialized=false,app->running=false,app->window_alive=false;
	if(saved){errno=saved;return -1;}
	return 0;
}
