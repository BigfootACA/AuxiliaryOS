/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"terminal-private.h"
#include<errno.h>
#include<fcntl.h>
#include<linux/input-event-codes.h>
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

int terminal_app_resize_pty(terminal_app*app){
	struct winsize winsize={
		.ws_row=(uint16_t)app->screen.rows,
		.ws_col=(uint16_t)app->screen.columns,
	};
	if(!winsize.ws_row||!winsize.ws_col||app->pty_fd<0)return 0;
	return app->backend->resize(app->backend_opaque,app->pty_fd,&winsize);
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

int terminal_app_service_pty(terminal_app*app,short revents){
	if(!app||!app->initialized){errno=EINVAL;return -1;}
	if(revents&(POLLIN|POLLHUP|POLLERR|POLLNVAL))
		if(terminal_read_pty(
			app,(revents&(POLLHUP|POLLERR|POLLNVAL))!=0
		)<0)return -1;
	if(revents&POLLOUT)
		if(terminal_app_flush_input(app)<0)return -1;
	return terminal_reap_child(app);
}

int terminal_app_init_model(terminal_app*app,const terminal_config*config){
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
	app->pty_fd=-1,app->child=-1;
	app->cell_width=1,app->cell_height=1;
	strlcpy(app->title,gui_i18n_tr("Terminal"),sizeof(app->title));
	app->title_is_default=true;
	gui_theme_load(&app->theme);
	app->window_ops=config->window_ops,app->window_opaque=config->window_opaque;
	app->initialized=true;
	return 0;
}

void terminal_app_input_lost(terminal_app*app){
	terminal_app_keyboard_reset(app);
	gui_scroll_axis_input_reset(&app->wheel_input);
	terminal_app_selection_cancel(app);
	app->pointer_buttons=0;
}

int terminal_app_handle_event(terminal_app*app,const struct window_event*event){
	if(!app||!event){errno=EINVAL;return -1;}
	if(event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	if(event->flags&WINDOW_EVENT_OVERFLOW)terminal_app_input_lost(app);
	switch(event->type){
	case WINDOW_EVENT_ACCESSIBILITY_ACTION:
		return terminal_accessibility_handle_event(app,event);
	case WINDOW_EVENT_DESTROYED:
		app->window_alive=false,app->running=false;
		terminal_app_keyboard_reset(app);
		gui_scroll_axis_input_reset(&app->wheel_input);
		return 0;
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:
		app->focused=true,app->dirty=true;
		if(app->screen.focus_reporting)return terminal_app_queue_input(app,"\033[I",3);
		return 0;
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
		app->focused=false,app->dirty=true;
		terminal_app_keyboard_reset(app);
		gui_scroll_axis_input_reset(&app->wheel_input);
		if(app->screen.focus_reporting)return terminal_app_queue_input(app,"\033[O",3);
		return 0;
	case WINDOW_EVENT_KEYBOARD_RESET:
		terminal_app_keyboard_reset(app);
		gui_scroll_axis_input_reset(&app->wheel_input);
		return 0;
	case WINDOW_EVENT_KEYBOARD_KEY:
		if(!app->focused||event->input.input_type!=EV_KEY)return 0;
		return terminal_app_key(app,event->input.input_code,event->input.input_value);
	case WINDOW_EVENT_POINTER_LEAVE:case WINDOW_EVENT_POINTER_MOTION:
	case WINDOW_EVENT_POINTER_BUTTON:case WINDOW_EVENT_POINTER_AXIS:
	case WINDOW_EVENT_POINTER_CANCEL:
		return terminal_app_pointer_event(app,event);
	case WINDOW_EVENT_TOUCH_DOWN:case WINDOW_EVENT_TOUCH_MOTION:
	case WINDOW_EVENT_TOUCH_UP:case WINDOW_EVENT_TOUCH_CANCEL:
		return terminal_app_touch_event(app,event);
	default:return 0;
	}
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

int terminal_app_start(terminal_app*app,size_t columns,size_t rows){
	struct winsize winsize;
	char*default_arguments[2];
	char*const*arguments=app?app->arguments:NULL;
	if(!app||!app->initialized||!columns||!rows){errno=EINVAL;return -1;}
	if(app->running||app->child_running){errno=EBUSY;return -1;}
	if(app->requested_columns&&app->requested_columns<columns)columns=app->requested_columns;
	if(app->requested_rows&&app->requested_rows<rows)rows=app->requested_rows;
	if(terminal_app_resize_screen(app,columns,rows)<0)return -1;
	winsize=(struct winsize){.ws_row=(uint16_t)rows,.ws_col=(uint16_t)columns};
	if(!arguments){
		default_arguments[0]=(char*)app->command,default_arguments[1]=NULL;
		arguments=default_arguments;
	}
	if((app->child=app->backend->spawn(
		app->backend_opaque,&app->pty_fd,&winsize,app->command,(char*const*)arguments
	))<0)return -1;
	app->child_running=true,app->focused=true,app->running=true;
	app->dirty=true;
	return 0;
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
	free(app->screen_cells),free(app->alternate_cells),free(app->view_cells);
	free(app->history_cells);
	free(app->input_buffer),free(app->clipboard),free(app->search_query);
	free(app->accessibility_text);
	app->screen_cells=NULL,app->alternate_cells=NULL,app->view_cells=NULL;
	app->history_cells=NULL;
	app->input_buffer=NULL,app->clipboard=NULL,app->search_query=NULL;
	app->accessibility_text=NULL;
	app->accessibility_text_capacity=0,app->accessibility_text_length=0;
	app->initialized=false,app->running=false,app->window_alive=false,app->client=NULL;
	if(saved){errno=saved;return -1;}
	return 0;
}
