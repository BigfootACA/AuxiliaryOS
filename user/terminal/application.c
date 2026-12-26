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
#include<stdio.h>

static bool terminal_backend_valid(const terminal_backend_ops*backend){
	return backend&&backend->spawn&&backend->read&&backend->write&&
		backend->resize&&backend->close&&backend->poll&&backend->wait&&
		backend->signal_group&&backend->open_serial;
}

bool terminal_app_wants_ime(const terminal_app*app){
	return app&&app->running&&app->window_alive&&app->focused;
}

int terminal_app_resize_pty(terminal_app*app){
	struct winsize winsize={
		.ws_row=(uint16_t)app->screen.rows,
		.ws_col=(uint16_t)app->screen.columns,
	};
	if(!winsize.ws_row||!winsize.ws_col||app->pty_fd<0||app->serial_mode)return 0;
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
	if(!app->child_running){
		/* Reaped before the last output: its end ends the session. */
		if(app->pty_eof&&!app->serial_mode&&app->child_status_valid)app->running=false;
		return 0;
	}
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
	if(app->serial_mode&&app->pty_eof)app->running=false;
	return terminal_reap_child(app);
}

int terminal_app_init_model(terminal_app*app,const terminal_config*config){
	if(!app||!config||!terminal_backend_valid(config->backend?:&terminal_posix_backend)||
		(!config->serial_port&&(!config->command||!config->command[0]))||
		(config->serial_port&&(!terminal_serial_port_valid(config->serial_port)||
			!terminal_serial_baud_valid(config->serial_speed)))||
		(config->arguments&&!config->arguments[0])||config->output>WINDOW_OUTPUT_INDEX_MAX||
		config->columns>TERMINAL_MAX_COLUMNS||config->rows>TERMINAL_MAX_ROWS||
		config->scrollback_rows>TERMINAL_MAX_SCROLLBACK){errno=EINVAL;return -1;}
	memset(app,0,sizeof(*app));
	app->backend=config->backend?:&terminal_posix_backend;
	app->backend_opaque=config->backend?config->backend_opaque:NULL;
	app->command=config->command,app->arguments=config->arguments;
	if(config->serial_port){
		strlcpy(app->serial_port,config->serial_port,sizeof(app->serial_port));
		app->serial_speed=config->serial_speed;
	}
	app->output=config->output;
	app->requested_columns=config->columns?:TERMINAL_DEFAULT_COLUMNS;
	app->requested_rows=config->rows?:TERMINAL_DEFAULT_ROWS;
	app->history_capacity=config->scrollback_rows;
	app->pty_fd=-1,app->child=-1;
	app->cell_width=1,app->cell_height=1;
	strlcpy(app->title,_("Terminal"),sizeof(app->title));
	app->title_is_default=true;
	gui_theme_load(&app->theme);
	app->window_ops=config->window_ops,app->window_opaque=config->window_opaque;
	app->initialized=true;
	return 0;
}

static int terminal_stop_session(terminal_app*app){
	int saved=0;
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
	app->child=-1;
	app->child_running=false;
	app->pty_eof=false;
	app->serial_mode=false;
	app->running=false;
	if(saved){errno=saved;return -1;}
	return 0;
}

int terminal_app_open_serial(terminal_app*app,const char*path,unsigned baud){
	char title[GUI_TERMINAL_TITLE_MAX];
	int fd=-1;
	if(!app||!app->initialized||!terminal_serial_port_valid(path)||
	   !terminal_serial_baud_valid(baud)){errno=EINVAL;return -1;}
	/* A port that does not open leaves the running session as it is. */
	if(app->backend->open_serial(app->backend_opaque,path,baud,&fd)<0)return -1;
	(void)terminal_stop_session(app);
	app->pty_fd=fd;
	app->serial_mode=true;
	app->running=true;
	app->focused=true;
	app->dirty=true;
	strlcpy(app->serial_port,path,sizeof(app->serial_port));
	app->serial_speed=baud;
	snprintf(title,sizeof(title),_("Serial %s"),path);
	strlcpy(app->title,title,sizeof(app->title));
	app->title_is_default=false;
	if(app->window_alive&&app->client&&(app->client->caps.features&WINDOW_FEATURE_TITLE))
		(void)gui_window_client_set_title(app->client,app->title);
	if(terminal_app_feed_output(app,"\033[2J\033[H",7)<0)return -1;
	return 0;
}

void terminal_app_input_lost(terminal_app*app){
	terminal_app_keyboard_reset(app);
	gui_scroll_axis_input_reset(&app->wheel_input);
	terminal_app_selection_cancel(app);
	app->pointer_buttons=0;
	memset(app->touch,0,sizeof(app->touch));
	app->velocity=0,app->tap_time=0;
	if (app->scroll_pixels) {
		app->scroll_pixels = 0;
		app->dirty = true;
	}
	app->scroll_frac = 0;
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

int terminal_app_start(terminal_app*app,size_t columns,size_t rows){
	struct winsize winsize;
	char*default_arguments[2];
	char*const*arguments=app?app->arguments:NULL;
	if(!app||!app->initialized||!columns||!rows){errno=EINVAL;return -1;}
	if(app->running||app->child_running){errno=EBUSY;return -1;}
	if(app->requested_columns&&app->requested_columns<columns)columns=app->requested_columns;
	if(app->requested_rows&&app->requested_rows<rows)rows=app->requested_rows;
	if(terminal_app_resize_screen(app,columns,rows)<0)return -1;
	if(app->serial_port[0])return terminal_app_open_serial(
		app,app->serial_port,app->serial_speed
	);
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
	if(terminal_stop_session(app)<0)saved=errno;
	free(app->view_cells),free(app->line_cells),free(app->damage);
	tsm_vte_unref(app->vte),tsm_screen_unref(app->tsm);
	free(app->input_buffer),free(app->clipboard),free(app->search_query);
	free(app->accessibility_text);
	app->view_cells=NULL,app->line_cells=NULL,app->damage=NULL;
	app->vte=NULL,app->tsm=NULL;
	app->input_buffer=NULL,app->clipboard=NULL,app->search_query=NULL;
	app->accessibility_text=NULL;
	app->accessibility_text_capacity=0,app->accessibility_text_length=0;
	app->initialized=false,app->running=false,app->window_alive=false,app->client=NULL;
	if(saved){errno=saved;return -1;}
	return 0;
}
