/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../terminal-private.h"
#include<gui/i18n.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mman.h>
#include<sys/wait.h>

#define MOCK_WINDOW_FD 100
#define MOCK_PTY_FD 200
#define MOCK_CHILD 77
#define MOCK_PIXEL_WIDTH 640U
#define MOCK_PIXEL_HEIGHT 480U
#define MOCK_EVENT_CAPACITY 32U
#define MOCK_IO_CAPACITY 16384U

typedef struct terminal_mock terminal_mock;

struct terminal_mock{
	struct window_ioctl_caps caps;
	struct window_ioctl_info info;
	uint8_t pixels[MOCK_PIXEL_WIDTH*MOCK_PIXEL_HEIGHT*4];
	uint8_t clipboard[256];
	size_t clipboard_length;
	uint64_t clipboard_generation;
	unsigned clipboard_sets;
	unsigned clipboard_queries;
	unsigned clipboard_reads;
	int clipboard_error;
	bool clipboard_owned;
	bool clipboard_stale_read;
	uint8_t events[MOCK_EVENT_CAPACITY*sizeof(struct window_event)];
	size_t event_read;
	size_t event_length;
	uint8_t pty_output[MOCK_IO_CAPACITY];
	size_t pty_output_read;
	size_t pty_output_length;
	uint8_t pty_input[MOCK_IO_CAPACITY];
	size_t pty_input_length;
	char title[WINDOW_TITLE_MAX];
	struct winsize spawn_size;
	struct winsize resize_size;
	unsigned opens;
	unsigned closes;
	unsigned maps;
	unsigned unmaps;
	unsigned creates;
	unsigned destroys;
	unsigned damages;
	unsigned presents;
	unsigned titles;
	unsigned spawns;
	unsigned resizes;
	unsigned pty_closes;
	unsigned waits;
	int damage_error;
	int signals[4];
	size_t signal_count;
	int child_status;
	bool window_created;
	bool child_exited;
	bool child_reaped;
	bool pty_hup;
};

static terminal_mock mock;
static terminal_app app;
static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static bool terminal_test_tab_stop(const gui_terminal*terminal,size_t column){
	return (terminal->tab_stops[column/64]&(UINT64_C(1)<<(column%64)))!=0;
}

static void mock_reset(void){
	memset(&mock,0,sizeof(mock));
	mock.caps=(struct window_ioctl_caps){
		.version=WINDOW_ABI_VERSION,
		.features=WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|
			WINDOW_FEATURE_EVENTS|WINDOW_FEATURE_INPUT|
			WINDOW_FEATURE_CONFIGURE_BUFFER_EVENTS,
		.output_index=0,
		.supported_formats=WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888),
		.width=MOCK_PIXEL_WIDTH,
		.height=MOCK_PIXEL_HEIGHT,
		.preferred_format=WINDOW_FORMAT_ARGB8888,
	};
	mock.clipboard_generation=1;
}

static int mock_window_open(void*opaque,const char*path,int flags){
	terminal_mock*state=opaque;
	(void)flags;
	if(strcmp(path,"/dev/window0")){errno=ENOENT;return -1;}
	state->opens++;
	return MOCK_WINDOW_FD;
}

static int mock_window_close(void*opaque,int fd){
	terminal_mock*state=opaque;
	if(fd!=MOCK_WINDOW_FD){errno=EBADF;return -1;}
	state->closes++;
	return 0;
}

static int mock_window_create(terminal_mock*state,struct window_ioctl_create*request){
	request->id=42;
	state->info=(struct window_ioctl_info){
		.version=WINDOW_ABI_VERSION,
		.flags=request->flags,
		.id=request->id,
		.desktop_id=request->desktop_id,
		.x=request->x,
		.y=request->y,
		.width=request->width,
		.height=request->height,
		.frame_width=request->width+request->border_width*2,
		.frame_height=request->height+request->border_width*2,
		.border_width=request->border_width,
		.format=request->format,
		.border_argb=request->border_argb,
		.opacity=request->opacity,
		.stride=(uint64_t)request->width*4,
		.buffer_size=(uint64_t)request->width*request->height*4,
		.map_size=(uint64_t)request->width*request->height*4,
		.generation=1,
	};
	state->window_created=true,state->creates++;
	return 0;
}

static int mock_window_ioctl(
	void*opaque,int fd,unsigned long action,void*value
){
	terminal_mock*state=opaque;
	if(fd!=MOCK_WINDOW_FD){errno=EBADF;return -1;}
	switch(action){
	case WINDOW_IOC_GET_CAPS:*(struct window_ioctl_caps*)value=state->caps;return 0;
	case WINDOW_IOC_CREATE:return mock_window_create(state,value);
	case WINDOW_IOC_GET_INFO:*(struct window_ioctl_info*)value=state->info;return 0;
	case WINDOW_IOC_DAMAGE:
		state->damages++;
		if(state->damage_error){
			errno=state->damage_error;
			state->damage_error=0;
			return -1;
		}
		return 0;
	case WINDOW_IOC_PRESENT:
		state->presents++;
		((struct window_ioctl_present*)value)->frame=state->presents;
		return 0;
	case WINDOW_IOC_SET_TITLE:
		memcpy(state->title,((struct window_ioctl_title*)value)->title,sizeof(state->title));
		state->title[sizeof(state->title)-1]=0,state->titles++;
		return 0;
	case WINDOW_IOC_CLIPBOARD_SET:{
		struct window_ioctl_clipboard_set*request=value;
		if(state->clipboard_error){errno=state->clipboard_error;return -1;}
		if(request->length>sizeof(state->clipboard)||
			(request->length&&!request->data)){errno=EINVAL;return -1;}
		if(request->length)memcpy(
			state->clipboard,(const void*)(uintptr_t)request->data,(size_t)request->length
		);
		state->clipboard_length=(size_t)request->length;
		state->clipboard_owned=true,state->clipboard_sets++;
		state->clipboard_generation++;
		if(!state->clipboard_generation)state->clipboard_generation++;
		request->generation=state->clipboard_generation;
		return 0;
	}
	case WINDOW_IOC_CLIPBOARD_QUERY:{
		struct window_ioctl_clipboard_status*status=value;
		if(state->clipboard_error){errno=state->clipboard_error;return -1;}
		state->clipboard_queries++;
		*status=(struct window_ioctl_clipboard_status){
			.version=WINDOW_ABI_VERSION,
			.selection=WINDOW_SELECTION_CLIPBOARD,
			.format=state->clipboard_owned?WINDOW_CLIPBOARD_FORMAT_UTF8:WINDOW_CLIPBOARD_FORMAT_NONE,
			.flags=state->clipboard_owned?WINDOW_CLIPBOARD_STATUS_OWNED:0,
			.generation=state->clipboard_generation,
			.length=state->clipboard_length,
			.owner_window_id=state->clipboard_owned?42:WINDOW_UAPI_ID_AUTO,
			.owner_pid=state->clipboard_owned?MOCK_CHILD:0,
		};
		return 0;
	}
	case WINDOW_IOC_CLIPBOARD_READ:{
		struct window_ioctl_clipboard_read*request=value;
		if(state->clipboard_error){errno=state->clipboard_error;return -1;}
		state->clipboard_reads++;
		request->format=state->clipboard_owned?WINDOW_CLIPBOARD_FORMAT_UTF8:WINDOW_CLIPBOARD_FORMAT_NONE;
		request->generation=state->clipboard_generation;
		request->length=state->clipboard_length;
		request->copied=0;
		if(!state->clipboard_owned){errno=ENODATA;return -1;}
		if(state->clipboard_stale_read){
			state->clipboard_stale_read=false;
			state->clipboard_generation++;
			if(!state->clipboard_generation)state->clipboard_generation++;
			errno=EAGAIN;
			return -1;
		}
		if(request->generation&&request->generation!=state->clipboard_generation){
			request->generation=state->clipboard_generation;
			errno=EAGAIN;
			return -1;
		}
		if(request->capacity<state->clipboard_length&&
			!(request->flags&WINDOW_CLIPBOARD_READ_TRUNCATE)){errno=ENOSPC;return -1;}
		request->copied=request->capacity<state->clipboard_length?
			request->capacity:state->clipboard_length;
		if(request->copied)memcpy(
			(void*)(uintptr_t)request->data,state->clipboard,(size_t)request->copied
		);
		return 0;
	}
	case WINDOW_IOC_DESTROY:state->destroys++,state->window_created=false;return 0;
	default:errno=ENOTTY;return -1;
	}
}

static void*mock_window_map(void*opaque,int fd,size_t length){
	terminal_mock*state=opaque;
	if(fd!=MOCK_WINDOW_FD||length>sizeof(state->pixels)){errno=ENOMEM;return MAP_FAILED;}
	state->maps++;
	return state->pixels;
}

static int mock_window_unmap(void*opaque,void*address,size_t length){
	terminal_mock*state=opaque;
	(void)length;
	if(address!=state->pixels){errno=EINVAL;return -1;}
	state->unmaps++;
	return 0;
}

static ssize_t mock_window_read(
	void*opaque,int fd,void*buffer,size_t length
){
	terminal_mock*state=opaque;
	size_t available;
	if(fd!=MOCK_WINDOW_FD){errno=EBADF;return -1;}
	available=state->event_length-state->event_read;
	if(!available){errno=EAGAIN;return -1;}
	if(length>19)length=19;
	if(length>available)length=available;
	memcpy(buffer,state->events+state->event_read,length);
	state->event_read+=length;
	return (ssize_t)length;
}

static int mock_window_wait(void*opaque,int fd,int timeout_ms){
	terminal_mock*state=opaque;
	(void)timeout_ms;
	if(fd!=MOCK_WINDOW_FD){errno=EBADF;return -1;}
	return state->event_read<state->event_length;
}

static const gui_window_client_ops mock_window_ops={
	.open=mock_window_open,
	.close=mock_window_close,
	.ioctl=mock_window_ioctl,
	.map=mock_window_map,
	.unmap=mock_window_unmap,
	.read=mock_window_read,
	.wait=mock_window_wait,
};

static pid_t mock_spawn(
	void*opaque,int*master,const struct winsize*winsize,
	const char*path,char*const argv[]
){
	terminal_mock*state=opaque;
	if(!path||!argv||!argv[0]){errno=EINVAL;return -1;}
	state->spawns++,state->spawn_size=*winsize;
	*master=MOCK_PTY_FD;
	return MOCK_CHILD;
}

static ssize_t mock_pty_read(
	void*opaque,int fd,void*buffer,size_t length
){
	terminal_mock*state=opaque;
	size_t available;
	if(fd!=MOCK_PTY_FD){errno=EBADF;return -1;}
	available=state->pty_output_length-state->pty_output_read;
	if(!available){
		if(state->pty_hup)return 0;
		errno=EAGAIN;
		return -1;
	}
	if(length>available)length=available;
	memcpy(buffer,state->pty_output+state->pty_output_read,length);
	state->pty_output_read+=length;
	return (ssize_t)length;
}

static ssize_t mock_pty_write(
	void*opaque,int fd,const void*buffer,size_t length
){
	terminal_mock*state=opaque;
	if(fd!=MOCK_PTY_FD){errno=EBADF;return -1;}
	if(length>7)length=7;
	if(length>sizeof(state->pty_input)-state->pty_input_length){errno=ENOSPC;return -1;}
	memcpy(state->pty_input+state->pty_input_length,buffer,length);
	state->pty_input_length+=length;
	return (ssize_t)length;
}

static int mock_resize(void*opaque,int fd,const struct winsize*winsize){
	terminal_mock*state=opaque;
	if(fd!=MOCK_PTY_FD){errno=EBADF;return -1;}
	state->resize_size=*winsize,state->resizes++;
	return 0;
}

static int mock_pty_close(void*opaque,int fd){
	terminal_mock*state=opaque;
	if(fd!=MOCK_PTY_FD){errno=EBADF;return -1;}
	state->pty_closes++;
	return 0;
}

static int mock_poll(
	void*opaque,struct pollfd*fds,nfds_t count,int timeout_ms
){
	terminal_mock*state=opaque;
	int ready=0;
	(void)timeout_ms;
	for(nfds_t index=0;index<count;index++){
		fds[index].revents=0;
		if(fds[index].fd==MOCK_WINDOW_FD&&state->event_read<state->event_length)
			fds[index].revents|=POLLIN;
		if(fds[index].fd==MOCK_PTY_FD){
			if(state->pty_output_read<state->pty_output_length)fds[index].revents|=POLLIN;
			if(state->pty_hup)fds[index].revents|=POLLHUP;
			if(fds[index].events&POLLOUT)fds[index].revents|=POLLOUT;
		}
		if(fds[index].revents)ready++;
	}
	return ready;
}

static pid_t mock_wait(void*opaque,pid_t child,int*status,int options){
	terminal_mock*state=opaque;
	if(child!=MOCK_CHILD){errno=ECHILD;return -1;}
	state->waits++;
	if(state->child_reaped){errno=ECHILD;return -1;}
	if(!state->child_exited){
		if(options&WNOHANG)return 0;
		errno=EAGAIN;
		return -1;
	}
	state->child_reaped=true;
	if(status)*status=state->child_status;
	return child;
}

static int mock_signal_group(void*opaque,pid_t group,int signal_number){
	terminal_mock*state=opaque;
	if(group!=MOCK_CHILD){errno=ESRCH;return -1;}
	if(state->signal_count<sizeof(state->signals)/sizeof(state->signals[0]))
		state->signals[state->signal_count++]=signal_number;
	if(signal_number==SIGKILL)
		state->child_exited=true,state->child_status=SIGKILL;
	return 0;
}

static const terminal_backend_ops mock_backend={
	.spawn=mock_spawn,
	.read=mock_pty_read,
	.write=mock_pty_write,
	.resize=mock_resize,
	.close=mock_pty_close,
	.poll=mock_poll,
	.wait=mock_wait,
	.signal_group=mock_signal_group,
};

static terminal_config mock_config(char*const arguments[]){
	return (terminal_config){
		.backend=&mock_backend,
		.backend_opaque=&mock,
		.window_ops=&mock_window_ops,
		.window_opaque=&mock,
		.command="/bin/sh",
		.arguments=arguments,
		.columns=20,
		.rows=4,
		.scrollback_rows=8,
	};
}

static void mock_queue_event(const struct window_event*event){
	check(mock.event_length+sizeof(*event)<=sizeof(mock.events),
		"mock window event queue has capacity");
	if(mock.event_length+sizeof(*event)>sizeof(mock.events))return;
	memcpy(mock.events+mock.event_length,event,sizeof(*event));
	mock.event_length+=sizeof(*event);
}

static void mock_queue_key(uint16_t code,int32_t value){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_KEY,
		.window_id=42,
		.input={.input_type=EV_KEY,.input_code=code,.input_value=value},
	};
	mock_queue_event(&event);
}

static struct window_event mock_pointer_event(
	uint32_t type,int64_t x,int64_t y,uint16_t code,int32_t value
){
	return (struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=type,
		.window_id=42,
		.input={
			.local_x=x,
			.local_y=y,
			.input_type=type==WINDOW_EVENT_POINTER_AXIS?EV_REL:EV_KEY,
			.input_code=code,
			.input_value=value,
		},
	};
}

static void terminal_test_clear_input(terminal_app*app){
	app->input_offset=0,app->input_length=0;
}

static void mock_queue_output(const void*data,size_t length){
	check(length<=sizeof(mock.pty_output)-mock.pty_output_length,
		"mock PTY output queue has capacity");
	if(length>sizeof(mock.pty_output)-mock.pty_output_length)return;
	memcpy(mock.pty_output+mock.pty_output_length,data,length);
	mock.pty_output_length+=length;
}

static void test_output_indices(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);

	config.output=WINDOW_OUTPUT_INDEX_MAX;
	check(
		terminal_app_init(&app,&config)==0&&app.output==WINDOW_OUTPUT_INDEX_MAX,
		"terminal accepts the maximum usable output index"
	);
	check(terminal_app_destroy(&app)==0,"unopen terminal destroys after output validation");
	config.output=UINT32_MAX;
	errno=0;
	check(
		terminal_app_init(&app,&config)<0&&errno==EINVAL,
		"terminal rejects the reserved output index sentinel"
	);
}

static void test_scrollback_and_selection(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	const char output[]="one\r\ntwo\r\nthree\r\nfour";
	config.columns=8,config.rows=3,config.scrollback_rows=4;
	mock_reset();
	check(terminal_app_init(&app,&config)==0&&
		terminal_app_resize_screen(&app,8,3)==0,
		"terminal screen initializes independently of a real window");
	app.terminal_frame=(gui_rect){0,0,48,27};
	check(terminal_app_feed_output(&app,output,sizeof(output)-1)==0&&
		app.history_count==1&&app.history_sequence==1,
		"line output leaving the viewport enters bounded scrollback");
	check(terminal_app_scroll(&app,1)==0&&app.view_offset==1,
		"scrollback view moves away from the live bottom");
	check(terminal_app_selection_begin(&app,1,1,0,false)==0&&
		terminal_app_selection_end(&app,2*app.font->advance+1,1,0,false)==0&&
		app.clipboard_length==3&&!strcmp(app.clipboard,"one"),
		"pointer selection extracts UTF-8 text from historical rows");
	check(terminal_app_resize_screen(&app,5,2)==0&&app.history_count>=2,
		"screen shrink preserves removed live rows in scrollback");
	check(terminal_app_destroy(&app)==0,
		"standalone terminal screen tears down cleanly");
}

static void test_scrollback_search(void){
	static char*arguments[]={"/bin/sh",NULL};
	static const char output[]="alpha\r\nbeta\r\nalpha\r\ngamma";
	terminal_config config=mock_config(arguments);
	uint64_t newest_match,oldest_match;
	config.columns=8,config.rows=3,config.scrollback_rows=4;
	mock_reset();
	check(terminal_app_init(&app,&config)==0&&
		terminal_app_resize_screen(&app,8,3)==0&&
		terminal_app_feed_output(&app,output,sizeof(output)-1)==0,
		"scrollback-search fixture retains repeated output");
	check(terminal_app_search_begin(&app)==0&&
		terminal_app_search_insert(&app,"alpha",5)>0&&
		app.search_match_valid&&!app.search_not_found,
		"search opens and selects the newest matching terminal row");
	newest_match=app.search_match_first.line;
	check(terminal_app_search_next(&app,true)>0&&app.search_match_valid&&
		app.search_match_first.line<newest_match,
		"previous search walks toward older retained output");
	oldest_match=app.search_match_first.line;
	check(terminal_app_search_next(&app,false)>0&&
		app.search_match_first.line==newest_match&&
		terminal_app_search_next(&app,false)>0&&
		app.search_match_first.line==oldest_match,
		"next search walks forward and wraps across scrollback");
	check(terminal_app_search_clear(&app)>0&&
		terminal_app_search_insert(&app,"missing",7)>0&&
		!app.search_match_valid&&app.search_not_found&&!app.selection_valid,
		"a missing query clears stale result highlighting");
	check(terminal_app_search_backspace(&app)>0&&app.search_length==6&&
		!memcmp(app.search_query,"missin",6),
		"search backspace removes the last complete query character");
	terminal_app_search_close(&app);
	check(!app.search_active&&terminal_app_destroy(&app)==0,
		"scrollback search closes and releases its query storage");
}

static void test_wide_selection_and_resize(void){
	static char*arguments[]={"/bin/sh",NULL};
	static const char text[]="A\xcc\x81" "\xe4\xb8\xad" "B";
	terminal_config config=mock_config(arguments);
	config.columns=6,config.rows=2,config.scrollback_rows=2;
	mock_reset();
	check(terminal_app_init(&app,&config)==0&&terminal_app_resize_screen(&app,6,2)==0&&
		terminal_app_feed_output(&app,text,sizeof(text)-1)==0,
		"wide-selection fixture stores mixed terminal output");
	app.terminal_frame=(gui_rect){0,0,6*app.font->advance,18};
	check(terminal_app_selection_begin(&app,1,1,0,false)==0&&
		terminal_app_selection_end(&app,1,1,0,false)==0&&
		app.clipboard_length==3&&!memcmp(app.clipboard,"A\xcc\x81",3),
		"selecting a combined cell copies its complete UTF-8 sequence");
	check(terminal_app_selection_begin(
		&app,2*(int64_t)app.font->advance+1,1,0,false
	)==0&&terminal_app_selection_end(
		&app,2*(int64_t)app.font->advance+1,1,0,false
	)==0&&app.clipboard_length==3&&!memcmp(app.clipboard,"\xe4\xb8\xad",3),
		"selecting a wide continuation copies its UTF-8 glyph exactly once");
	app.window_alive=true;
	check(terminal_accessibility_build(&app)==0&&
		strstr(app.accessibility_text,text),
		"terminal accessibility omits internal wide continuation cells");
	app.window_alive=false;
	check(terminal_app_resize_screen(&app,2,2)==0&&
		gui_terminal_cell_at(&app.screen,1,0)->code==' '&&
		!gui_terminal_cell_at(&app.screen,1,0)->continuation,
		"narrowing a terminal drops a wide glyph whose continuation was truncated");
	check(terminal_app_destroy(&app)==0,"wide-selection fixture tears down cleanly");
}

static void test_scroll_region_resize(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	config.columns=8,config.rows=5,config.scrollback_rows=4;
	mock_reset();
	check(terminal_app_init(&app,&config)==0&&
		terminal_app_resize_screen(&app,8,5)==0&&
		terminal_app_feed_output(
			&app,"\033[2;4r\033[?47h\033[1;3r\033[?47l\033[?6h\033[4h",
			sizeof("\033[2;4r\033[?47h\033[1;3r\033[?47l\033[?6h\033[4h")-1
		)==0&&terminal_app_resize_screen(&app,8,7)==0&&
		app.screen.origin_mode&&app.screen.insert_mode&&app.screen.cursor_row==1&&
		app.screen.scroll_top==1&&app.screen.scroll_bottom==4&&
		app.screen.alternate_state.scroll_top==0&&
		app.screen.alternate_state.scroll_bottom==3,
		"screen growth preserves independent primary and alternate scrolling regions");
	check(terminal_app_destroy(&app)==0,"grown scroll-region fixture tears down cleanly");
	mock_reset();
	check(terminal_app_init(&app,&config)==0&&
		terminal_app_resize_screen(&app,8,5)==0&&
		terminal_app_feed_output(
			&app,"\033[2;4r\033[?47h\033[1;3r\033[?47l\033[?6h\033[4h",
			sizeof("\033[2;4r\033[?47h\033[1;3r\033[?47l\033[?6h\033[4h")-1
		)==0&&terminal_app_resize_screen(&app,8,4)==0&&
		app.screen.origin_mode&&app.screen.insert_mode&&app.screen.cursor_row==0&&
		app.screen.scroll_top==0&&app.screen.scroll_bottom==3&&
		app.screen.alternate_state.scroll_top==0&&
		app.screen.alternate_state.scroll_bottom==2,
		"screen shrink translates and clamps both buffers' scrolling regions");
	check(terminal_app_destroy(&app)==0,"shrunk scroll-region fixture tears down cleanly");
}

static void test_index_scrollback(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	const gui_terminal_cell*history;
	config.columns=4,config.rows=3,config.scrollback_rows=4;
	mock_reset();
	check(terminal_app_init(&app,&config)==0&&
		terminal_app_resize_screen(&app,4,3)==0&&
		terminal_app_feed_output(
			&app,"A\033[2;1HB\033[3;1HC\033D",
			sizeof("A\033[2;1HB\033[3;1HC\033D")-1
		)==0&&app.history_count==1&&app.screen.scroll_sequence==1,
		"full-screen IND contributes exactly one row to scrollback");
	history=terminal_line_at(&app,0);
	check(history&&history->code=='A',"IND scrollback retains the displaced top row");
	check(terminal_app_feed_output(
		&app,"\033[2;3r\033[3;1H\033D",sizeof("\033[2;3r\033[3;1H\033D")-1
	)==0&&app.history_count==1&&app.screen.scroll_sequence==1,
		"partial-region IND does not add internal rows to scrollback");
	check(terminal_app_destroy(&app)==0,"IND scrollback fixture tears down cleanly");
}

static void test_bulk_scrollback(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	const gui_terminal_cell*first,*second;
	config.columns=4,config.rows=3,config.scrollback_rows=8;
	mock_reset();
	check(terminal_app_init(&app,&config)==0&&
		terminal_app_resize_screen(&app,4,3)==0&&
		terminal_app_feed_output(
			&app,"A\033[2;1HB\033[3;1HC\033[2S",
			sizeof("A\033[2;1HB\033[3;1HC\033[2S")-1
		)==0&&app.history_count==2&&app.screen.scroll_sequence==2,
		"a multi-row terminal operation contributes every displaced row to scrollback");
	first=terminal_line_at(&app,0),second=terminal_line_at(&app,1);
	check(first&&second&&first->code=='A'&&second->code=='B'&&
		gui_terminal_cell_at(&app.screen,0,0)->code=='C',
		"scrollback callbacks retain displaced rows in logical order");
	check(terminal_app_destroy(&app)==0,"bulk scrollback fixture tears down cleanly");
}

static void test_repeat_scrollback(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	const gui_terminal_cell*first,*second;
	config.columns=4,config.rows=2,config.scrollback_rows=8;
	mock_reset();
	check(terminal_app_init(&app,&config)==0&&
		terminal_app_resize_screen(&app,4,2)==0&&terminal_app_feed_output(&app,"Z",1)==0&&
		terminal_app_resize_screen(&app,6,2)==0&&
		terminal_app_feed_output(&app,"\033[2b",sizeof("\033[2b")-1)==0&&
		gui_terminal_cell_at(&app.screen,0,0)->code=='Z'&&
		gui_terminal_cell_at(&app.screen,1,0)->code=='Z'&&
		gui_terminal_cell_at(&app.screen,2,0)->code=='Z',
		"screen resize preserves the preceding graphic used by REP");
	check(terminal_app_destroy(&app)==0,"REP resize fixture tears down cleanly");
	mock_reset();
	check(terminal_app_init(&app,&config)==0&&
		terminal_app_resize_screen(&app,4,2)==0&&
		terminal_app_feed_output(
			&app,"TOP\033[2;1HX\033[8b",sizeof("TOP\033[2;1HX\033[8b")-1
		)==0&&app.history_count==2&&app.screen.scroll_sequence==2,
		"one REP operation records each automatic-wrap scroll");
	first=terminal_line_at(&app,0),second=terminal_line_at(&app,1);
	check(first&&second&&first->code=='T'&&second->code=='X'&&
		gui_terminal_cell_at(&app.screen,0,0)->code=='X'&&
		gui_terminal_cell_at(&app.screen,0,1)->code=='X',
		"REP scrollback retains the original and repeated displaced rows");
	check(terminal_app_destroy(&app)==0,"REP scrollback fixture tears down cleanly");
}

static void test_delayed_wrap_scrollback(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	const gui_terminal_cell*history;
	config.columns=4,config.rows=2,config.scrollback_rows=4;
	mock_reset();
	check(terminal_app_init(&app,&config)==0&&
		terminal_app_resize_screen(&app,4,2)==0&&
		terminal_app_feed_output(
			&app,"TOP\033[2;1HWXYZ",sizeof("TOP\033[2;1HWXYZ")-1
		)==0&&!app.history_count&&!app.screen.scroll_sequence&&app.screen.wrap_pending,
		"a full bottom row remains visible without premature scrollback");
	check(terminal_app_feed_output(&app,"Q",1)==0&&app.history_count==1&&
		app.screen.scroll_sequence==1&&gui_terminal_cell_at(&app.screen,0,0)->code=='W',
		"the following printable character performs one scrollback-producing wrap");
	history=terminal_line_at(&app,0);
	check(history&&history->code=='T',"delayed autowrap retains the displaced top row");
	check(terminal_app_destroy(&app)==0,"delayed-wrap scrollback fixture tears down cleanly");
	mock_reset();
	check(terminal_app_init(&app,&config)==0&&
		terminal_app_resize_screen(&app,4,2)==0&&
		terminal_app_feed_output(&app,"ABCD",4)==0&&app.screen.wrap_pending&&
		terminal_app_resize_screen(&app,6,2)==0&&!app.screen.wrap_pending&&
		app.screen.cursor_column==4&&terminal_app_feed_output(&app,"E",1)==0&&
		gui_terminal_cell_at(&app.screen,4,0)->code=='E'&&!app.history_count,
		"screen growth clears pending wrap when the cursor is no longer at the final column");
	check(terminal_app_destroy(&app)==0,"delayed-wrap resize fixture tears down cleanly");
}

static void test_tab_stop_resize(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	config.columns=12,config.rows=2,config.scrollback_rows=4;
	mock_reset();
	check(terminal_app_init(&app,&config)==0&&
		terminal_app_resize_screen(&app,12,2)==0&&
		terminal_app_feed_output(
			&app,"\033[1;6H\033H\033[1;9H\033[g",
			sizeof("\033[1;6H\033H\033[1;9H\033[g")-1
		)==0&&terminal_test_tab_stop(&app.screen,5)&&
		!terminal_test_tab_stop(&app.screen,8)&&terminal_app_resize_screen(&app,20,2)==0&&
		terminal_test_tab_stop(&app.screen,5)&&!terminal_test_tab_stop(&app.screen,8)&&
		terminal_test_tab_stop(&app.screen,16),
		"resize preserves overlapping custom tab stops and initializes added columns");
	check(terminal_app_destroy(&app)==0,"tab-stop resize fixture tears down cleanly");
}

static void test_charset_resize(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	config.columns=4,config.rows=2,config.scrollback_rows=4;
	mock_reset();
	check(terminal_app_init(&app,&config)==0&&
		terminal_app_resize_screen(&app,4,2)==0&&
		terminal_app_feed_output(
			&app,"\033(0\0337\033(B",sizeof("\033(0\0337\033(B")-1
		)==0&&terminal_app_resize_screen(&app,6,2)==0&&
		terminal_app_feed_output(&app,"\0338q",sizeof("\0338q")-1)==0&&
		gui_terminal_cell_at(&app.screen,0,0)->code==0x2500,
		"resize preserves current and saved terminal character sets");
	check(terminal_app_destroy(&app)==0,"character-set resize fixture tears down cleanly");
}

static void test_terminal_responses(void){
	static char*arguments[]={"/bin/sh",NULL};
	static const char initial[]="\033[?1;2c\033[0n\033[1;1R\033[?3;4R";
	terminal_config config=mock_config(arguments);
	config.columns=8,config.rows=6,config.scrollback_rows=4;
	mock_reset();
	check(terminal_app_init(&app,&config)==0&&terminal_app_resize_screen(&app,8,6)==0,
		"terminal response fixture initializes");
	app.pty_fd=MOCK_PTY_FD;
	check(terminal_app_feed_output(
		&app,
		"\033[c\033[5n\033[6n\033[2;5r\033[?6h\033[3;4H\033[?6n",
		sizeof("\033[c\033[5n\033[6n\033[2;5r\033[?6h\033[3;4H\033[?6n")-1
	)==0&&app.input_length==sizeof(initial)-1&&
		!memcmp(app.input_buffer,initial,sizeof(initial)-1),
		"terminal device and status reports queue complete replies for the PTY");
	terminal_test_clear_input(&app);
	check(terminal_app_resize_screen(&app,10,6)==0&&
		terminal_app_feed_output(&app,"\033c\033[6n",sizeof("\033c\033[6n")-1)==0&&
		app.input_length==sizeof("\033[1;1R")-1&&
		!memcmp(app.input_buffer,"\033[1;1R",sizeof("\033[1;1R")-1),
		"screen resize reinstalls the PTY response handler");
	terminal_test_clear_input(&app),app.pty_eof=true;
	errno=0;
	check(terminal_app_feed_output(&app,"\033[5n",sizeof("\033[5n")-1)==-1&&
		errno==EPIPE&&!app.input_length,
		"closed PTY response failures propagate through terminal output parsing");
	check(terminal_app_destroy(&app)==0&&mock.pty_closes==1,
		"terminal response fixture releases its PTY and buffers");
}

static void test_csi_resize(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	config.columns=4,config.rows=2,config.scrollback_rows=4;
	mock_reset();
	check(terminal_app_init(&app,&config)==0&&terminal_app_resize_screen(&app,4,2)==0&&
		terminal_app_feed_output(
			&app,"Q\033[?1;5h\033[!",sizeof("Q\033[?1;5h\033[!")-1
		)==0&&terminal_app_resize_screen(&app,6,2)==0&&app.screen.reverse_video&&
		terminal_app_feed_output(&app,"pX",2)==0&&
		gui_terminal_cell_at(&app.screen,0,0)->code=='X'&&
		gui_terminal_cell_at(&app.screen,1,0)->code==' '&&!app.screen.application_cursor_keys&&
		!app.screen.reverse_video,
		"resize preserves a streamed CSI intermediate until DECSTR consumes its final byte");
	check(terminal_app_destroy(&app)==0,"CSI resize fixture tears down cleanly");
}

static void test_palette_resize(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	const gui_terminal_cell*cell;
	config.columns=4,config.rows=2,config.scrollback_rows=4;
	mock_reset();
	check(terminal_app_init(&app,&config)==0&&terminal_app_resize_screen(&app,4,2)==0&&
		terminal_app_feed_output(
			&app,"\033]4;1;rgb:12/34",sizeof("\033]4;1;rgb:12/34")-1
		)==0&&terminal_app_resize_screen(&app,6,2)==0&&
		terminal_app_feed_output(
			&app,"/56\a\033[31mA",sizeof("/56\a\033[31mA")-1
		)==0,"resize preserves a streamed OSC palette command");
	cell=gui_terminal_cell_at(&app.screen,0,0);
	check(cell&&cell->foreground_indexed&&cell->foreground_index==1&&
		cell->foreground.red==0x12&&cell->foreground.green==0x34&&cell->foreground.blue==0x56,
		"resize preserves programmed palette state for subsequent indexed cells");
	check(terminal_app_feed_output(&app,"\033]104;1\a",sizeof("\033]104;1\a")-1)==0&&
		cell->foreground.red==205&&cell->foreground.green==49&&cell->foreground.blue==49,
		"palette reset refreshes indexed cells after resize");
	check(terminal_app_destroy(&app)==0,"palette resize fixture tears down cleanly");
}

static void test_runtime(void){
	static char*arguments[]={"/bin/sh",NULL};
	static const char output[]="hello\r\n\033[31mR\033[0m \xe2\x82\xac";
	static const uint8_t expected_input[]={'A',3,0x1b,'[','A'};
	terminal_config config=mock_config(arguments);
	const gui_accessibility_node*accessible_terminal;
	const gui_terminal_cell*cell;
	struct window_event event;
	size_t page;
	mock_reset();
	check(terminal_app_init(&app,&config)==0&&terminal_app_open(&app)==0,
		"runtime opens, maps, renders, and spawns a shell on a PTY");
	check(mock.creates==1&&mock.maps==1&&mock.presents==1&&mock.spawns==1&&
		mock.spawn_size.ws_col==20&&mock.spawn_size.ws_row==4&&!mock.titles,
		"initial geometry is correct and an unsupported title ioctl is not attempted");
	mock_queue_output(output,sizeof(output)-1);
	check(terminal_app_step(&app,0)==1,
		"poll loop drains PTY output and presents changed terminal cells");
	cell=gui_terminal_cell_at(&app.screen,0,0);
	check(cell&&cell->code=='h'&&gui_terminal_cell_at(&app.screen,0,1)->code=='R'&&
		gui_terminal_cell_at(&app.screen,2,1)->code==0x20ac,
		"ANSI and split-safe UTF-8 output reach the GUI terminal view");
	check(gui_terminal_cell_at(&app.screen,0,1)->foreground.red>150,
		"ANSI SGR color state is retained in rendered cells");
	check(terminal_accessibility_build(&app)==0&&
		app.accessibility_tree.count==3&&
		strstr(app.accessibility_text,"hello")&&
		(gui_accessibility_find(&app.accessibility_tree,
			TERMINAL_ACCESSIBILITY_TERMINAL_ID)->state&GUI_ACCESSIBILITY_STATE_MULTILINE),
		"terminal semantics expose bounded multiline output text");
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_ACCESSIBILITY_ACTION,
		.accessibility={
			.node_id=TERMINAL_ACCESSIBILITY_TERMINAL_ID,
			.action=WINDOW_ACCESSIBILITY_ACTION_FOCUS,
		},
	};
	app.focused=false;
	check(terminal_app_handle_event(&app,&event)==1&&app.focused,
		"accessibility focus restores terminal input focus");
	check(terminal_app_feed_output(
		&app,"\r\none\r\ntwo\r\nthree\r\nfour\r\nfive",
		sizeof("\r\none\r\ntwo\r\nthree\r\nfour\r\nfive")-1
	)==0&&app.history_count,"accessibility scroll fixture creates terminal history");
	page=app.screen.rows>1?app.screen.rows-1:1;
	check(terminal_accessibility_build(&app)==0&&
		(accessible_terminal=gui_accessibility_find(
			&app.accessibility_tree,TERMINAL_ACCESSIBILITY_TERMINAL_ID
		))&&accessible_terminal->numeric&&accessible_terminal->value_now==0&&
		accessible_terminal->value_maximum==(int64_t)app.history_count&&
		accessible_terminal->value_step==(int64_t)page&&
		(accessible_terminal->actions&
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_SET_VALUE)),
		"terminal accessibility exposes its bounded scrollback viewport");
	event.accessibility.action=WINDOW_ACCESSIBILITY_ACTION_INCREMENT;
	check(terminal_app_handle_event(&app,&event)==1&&
		app.view_offset==(page<app.history_count?page:app.history_count),
		"accessibility increment scrolls one terminal page into history");
	event.accessibility.action=WINDOW_ACCESSIBILITY_ACTION_DECREMENT;
	check(terminal_app_handle_event(&app,&event)==1&&!app.view_offset,
		"accessibility decrement returns one terminal page toward live output");
	event.accessibility.action=WINDOW_ACCESSIBILITY_ACTION_SET_VALUE;
	event.accessibility.value=INT64_MAX;
	check(terminal_app_handle_event(&app,&event)==1&&
		app.view_offset==app.history_count,
		"accessibility set-value clamps at the oldest retained terminal row");
	event.accessibility.value=-1;
	check(terminal_app_handle_event(&app,&event)==1&&!app.view_offset,
		"accessibility set-value clamps negative offsets at live output");
	mock_queue_key(KEY_LEFTSHIFT,1);
	mock_queue_key(KEY_A,1);
	mock_queue_key(KEY_LEFTSHIFT,0);
	mock_queue_key(KEY_LEFTCTRL,1);
	mock_queue_key(KEY_C,1);
	mock_queue_key(KEY_LEFTCTRL,0);
	mock_queue_key(KEY_UP,1);
	check(terminal_app_step(&app,0)==1&&terminal_app_step(&app,0)==1&&
		mock.pty_input_length==sizeof(expected_input)&&
		!memcmp(mock.pty_input,expected_input,sizeof(expected_input)),
		"targeted window key events translate to printable, control, and ANSI input");
	{
		struct window_event state_event={
			.version=WINDOW_ABI_VERSION,
			.type=WINDOW_EVENT_CONFIGURE,
			.window_id=42,
		};
		check(terminal_app_handle_event(&app,&state_event)==0&&mock.unmaps==0&&mock.maps==1,
			"state-only configure preserves the terminal canvas mapping");
	}
	mock.info.width+=app.font->advance;
	mock.info.height+=(uint32_t)app.font->glyph_height+app.font->line_gap;
	mock.info.stride=(uint64_t)mock.info.width*4;
	mock.info.buffer_size=(uint64_t)mock.info.width*mock.info.height*4;
	mock.info.map_size=mock.info.buffer_size;
	mock.info.generation++;
	mock_queue_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_CONFIGURE,
		.flags=WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED,
		.window_id=42,
	});
	check(terminal_app_step(&app,0)==1&&mock.unmaps==1&&mock.maps==2&&
		app.screen.columns==21&&app.screen.rows==5&&mock.resizes==1&&
		mock.resize_size.ws_col==21&&mock.resize_size.ws_row==5,
		"configure remaps the staging buffer and propagates PTY size with SIGWINCH semantics");
	mock_queue_output("bye",3);
	mock.pty_hup=true,mock.child_exited=true,mock.child_status=7<<8;
	check(terminal_app_step(&app,0)==0&&!app.running&&
		terminal_app_exit_status(&app)==7&&mock.presents>=3,
		"PTY tail output is rendered before an exited shell closes the event loop");
	check(terminal_app_destroy(&app)==0&&mock.pty_closes==1&&
		mock.destroys==1&&mock.closes==1&&!mock.signal_count,
		"normally reaped shell and window release every owned resource once");
}

static void test_render_resize_race(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_CONFIGURE,
		.flags=WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED,
		.window_id=42,
	};
	unsigned presents;
	mock_reset();
	check(terminal_app_init(&app,&config)==0&&terminal_app_open(&app)==0,
		"resize-race fixture opens a terminal window");
	presents=mock.presents;
	mock.info.height-=(uint32_t)app.font->glyph_height+app.font->line_gap;
	mock.info.buffer_size=(uint64_t)mock.info.stride*mock.info.height;
	mock.info.map_size=mock.info.buffer_size;
	mock.info.generation++;
	mock.damage_error=EINVAL;
	app.dirty=true;
	check(terminal_app_render(&app)==0&&app.running&&app.dirty&&
		mock.presents==presents,
		"a damage raced by an asynchronous resize stays pending instead of exiting");
	mock_queue_event(&event);
	check(terminal_app_step(&app,0)==1&&app.running&&!app.dirty&&
		mock.unmaps==1&&mock.maps==2&&mock.presents==presents+1,
		"the following configure remaps and presents the retained terminal damage");
	check(terminal_app_destroy(&app)==0,
		"resize-race fixture releases its terminal resources");
}

static void test_input_method_lifecycle(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_FOCUS_OUT,
	};
	mock_reset();
	check(terminal_app_init(&app,&config)==0&&terminal_app_open(&app)==0&&
		terminal_app_wants_ime(&app),
		"a running focused terminal requests the input method");
	check(terminal_app_handle_event(&app,&event)==0&&
		!terminal_app_wants_ime(&app),
		"terminal focus loss suppresses the input method request");
	event.type=WINDOW_EVENT_KEYBOARD_FOCUS_IN;
	check(terminal_app_handle_event(&app,&event)==0&&
		terminal_app_wants_ime(&app),
		"terminal focus gain restores the input method request");
	terminal_app_request_stop(&app);
	check(!terminal_app_wants_ime(&app),
		"a stopped terminal suppresses the input method before teardown");
	app.running=true;
	event.type=WINDOW_EVENT_DESTROYED;
	check(terminal_app_handle_event(&app,&event)==0&&
		!terminal_app_wants_ime(&app),
		"window destruction suppresses an outstanding terminal input request");
	check(terminal_app_destroy(&app)==0,
		"input-method fixture closes its application lifecycle");
}

static void test_search_interactions(void){
	static char*arguments[]={"/bin/sh",NULL};
	static const char output[]="one\r\ntwo\r\none\r\nthree";
	terminal_config config=mock_config(arguments);
	terminal_search_layout layout;
	struct window_event event;
	uint64_t match;
	mock_reset();
	check(terminal_app_init(&app,&config)==0&&terminal_app_open(&app)==0&&
		terminal_app_feed_output(&app,output,sizeof(output)-1)==0,
		"search interaction fixture opens with repeated output");
	check(terminal_app_key(&app,KEY_LEFTCTRL,1)==0&&
		terminal_app_key(&app,KEY_LEFTSHIFT,1)==0&&terminal_app_key(&app,KEY_F,1)==0&&
		terminal_app_key(&app,KEY_LEFTCTRL,0)==0&&
		terminal_app_key(&app,KEY_LEFTSHIFT,0)==0&&app.search_active,
		"Ctrl+Shift+F opens terminal search without reaching the PTY");
	check(terminal_app_key(&app,KEY_O,1)==0&&terminal_app_key(&app,KEY_N,1)==0&&
		terminal_app_key(&app,KEY_E,1)==0&&app.search_length==3&&
		!memcmp(app.search_query,"one",3)&&!app.input_length&&
		terminal_app_render(&app)>0,
		"typing edits and renders the search query without sending shell input");
	check(terminal_accessibility_build(&app)==0&&
		app.accessibility_tree.count==TERMINAL_ACCESSIBILITY_NODE_COUNT&&
		gui_accessibility_find(
			&app.accessibility_tree,TERMINAL_ACCESSIBILITY_SEARCH_FIELD_ID
		)->value_length==3&&gui_accessibility_find(
			&app.accessibility_tree,TERMINAL_ACCESSIBILITY_SEARCH_NEXT_ID
		)->role==GUI_ACCESSIBILITY_ROLE_BUTTON,
		"active search exposes its query and navigation as semantic controls");
	terminal_search_layout_build(&app,&layout);
	match=app.search_match_first.line;
	event=mock_pointer_event(
		WINDOW_EVENT_POINTER_BUTTON,
		layout.next.x+(int64_t)layout.next.width/2,
		layout.next.y+(int64_t)layout.next.height/2,BTN_LEFT,1
	);
	check(terminal_app_handle_event(&app,&event)==0&&app.search_pointer_down,
		"pointer press is captured by the search navigation button");
	event.input.input_value=0;
	check(terminal_app_handle_event(&app,&event)==0&&!app.search_pointer_down&&
		app.search_match_first.line!=match&&!app.input_length,
		"pointer release advances search without emitting xterm mouse input");
	match=app.search_match_first.line;
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_DOWN,
		.input={
			.local_x=layout.previous.x+(int64_t)layout.previous.width/2,
			.local_y=layout.previous.y+(int64_t)layout.previous.height/2,
			.slot=9,
		},
	};
	check(terminal_app_handle_event(&app,&event)==0&&app.search_pointer_down&&
		app.search_pointer_touch,"touch press captures the previous-match button");
	event.type=WINDOW_EVENT_TOUCH_UP;
	check(terminal_app_handle_event(&app,&event)==0&&!app.search_pointer_down&&
		app.search_match_first.line!=match,
		"touch release navigates search and releases its contact");
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_ACCESSIBILITY_ACTION,
		.accessibility={
			.node_id=TERMINAL_ACCESSIBILITY_SEARCH_NEXT_ID,
			.action=WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,
		},
	};
	match=app.search_match_first.line;
	check(terminal_app_handle_event(&app,&event)==1&&
		app.search_match_first.line!=match,
		"accessibility activation follows the same next-match path");
	event.type=WINDOW_EVENT_TOUCH_DOWN;
	event.input=(struct window_event_input){
		.local_x=layout.close.x+(int64_t)layout.close.width/2,
		.local_y=layout.close.y+(int64_t)layout.close.height/2,
		.slot=10,
	};
	check(terminal_app_handle_event(&app,&event)==0&&app.search_pointer_down,
		"touch captures the close-search control");
	event.type=WINDOW_EVENT_TOUCH_UP;
	check(terminal_app_handle_event(&app,&event)==0&&!app.search_active&&
		!app.search_pointer_down&&terminal_app_destroy(&app)==0,
		"touch closes search and the terminal releases all search state");
}

static void test_title_protocol(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	const gui_font*locale_font;
	size_t columns,rows;
	uint32_t line_height;
	(void)gui_i18n_set_locale("en");
	mock_reset();
	mock.caps.features|=WINDOW_FEATURE_TITLE;
	check(terminal_app_init(&app,&config)==0&&terminal_app_open(&app)==0&&
		mock.titles==1&&!strcmp(mock.title,"Terminal")&&app.font==gui_font_builtin(),
		"title-capable windows receive the initial title and locale font");
	check(gui_i18n_set_locale("zh-CN"),"title fixture selects the Chinese locale");
	locale_font=gui_font_i18n();
	line_height=(uint32_t)locale_font->glyph_height+locale_font->line_gap;
	columns=app.terminal_frame.width/locale_font->advance;
	rows=app.terminal_frame.height/line_height;
	if(!columns)columns=1;
	if(!rows)rows=1;
	check(locale_font!=app.font&&terminal_app_locale_changed(&app)==0&&
		mock.titles==2&&!strcmp(mock.title,"命令行")&&app.font==locale_font&&
		app.screen.columns==columns&&app.screen.rows==rows&&mock.resizes==1&&
		mock.resize_size.ws_col==columns&&mock.resize_size.ws_row==rows,
		"runtime locale changes update terminal titles, glyphs, and PTY geometry");
	check(terminal_app_feed_output(
		&app,"\033]2;Build shell\033\\",sizeof("\033]2;Build shell\033\\")-1
	)==0&&mock.titles==3&&!strcmp(mock.title,"Build shell")&&
		!strcmp(app.title,"Build shell"),"OSC titles propagate through the window title ioctl");
	app.dirty=false;
	check(gui_i18n_set_locale("en"),"title fixture restores the English locale");
	locale_font=gui_font_i18n();
	line_height=(uint32_t)locale_font->glyph_height+locale_font->line_gap;
	columns=app.terminal_frame.width/locale_font->advance;
	rows=app.terminal_frame.height/line_height;
	if(!columns)columns=1;
	if(!rows)rows=1;
	check(terminal_app_locale_changed(&app)==0&&mock.titles==3&&
		!strcmp(mock.title,"Build shell")&&app.font==locale_font&&
		app.screen.columns==columns&&app.screen.rows==rows&&mock.resizes==2&&app.dirty,
		"runtime locale changes preserve OSC titles while restoring terminal metrics");
	check(terminal_app_destroy(&app)==0,"title-capable terminal tears down cleanly");
	mock_reset();
	check(terminal_app_init(&app,&config)==0&&terminal_app_resize_screen(&app,8,3)==0&&
		terminal_app_feed_output(
			&app,"\033]0;Retained\a",sizeof("\033]0;Retained\a")-1
		)==0&&!strcmp(app.title,"Retained")&&!mock.titles,
		"OSC title state is retained when the window title capability is absent");
	check(terminal_app_destroy(&app)==0,"title fallback fixture tears down cleanly");
}

static void test_input_protocols(void){
	static char*arguments[]={"/bin/sh",NULL};
	static const uint8_t x10_press[]={0x1b,'[','M',32,35,34};
	terminal_config config=mock_config(arguments);
	struct window_event event;
	uint32_t line_height;
	mock_reset();
	check(terminal_app_init(&app,&config)==0&&terminal_app_resize_screen(&app,10,4)==0,
		"terminal input-protocol fixture initializes");
	app.pty_fd=MOCK_PTY_FD;
	line_height=(uint32_t)app.font->glyph_height+app.font->line_gap;
	app.terminal_frame=(gui_rect){0,0,(uint32_t)(10*app.font->advance),4*line_height};
	check(terminal_app_feed_output(&app,"\033[?9h",sizeof("\033[?9h")-1)==0,
		"X10 mouse tracking enables");
	event=mock_pointer_event(
		WINDOW_EVENT_POINTER_BUTTON,2*app.font->advance+1,line_height+1,BTN_LEFT,1
	);
	check(terminal_app_handle_event(&app,&event)==0&&
		app.input_length==sizeof(x10_press)&&!memcmp(app.input_buffer,x10_press,sizeof(x10_press)),
		"X10 button presses use one-based cell coordinates and legacy encoding");
	event.input.input_value=0;
	check(terminal_app_handle_event(&app,&event)==0&&app.input_length==sizeof(x10_press),
		"X10 mode suppresses button-release reports");
	terminal_test_clear_input(&app);
	check(terminal_app_feed_output(
		&app,"\033[?1000;1006h",sizeof("\033[?1000;1006h")-1
	)==0,"normal SGR mouse tracking enables");
	event=mock_pointer_event(
		WINDOW_EVENT_POINTER_BUTTON,2*app.font->advance+1,line_height+1,BTN_RIGHT,1
	);
	check(terminal_app_handle_event(&app,&event)==0&&
		app.input_length==sizeof("\033[<2;3;2M")-1&&
		!memcmp(app.input_buffer,"\033[<2;3;2M",sizeof("\033[<2;3;2M")-1),
		"SGR mouse presses encode the reported button");
	event.input.input_value=0;
	check(terminal_app_handle_event(&app,&event)==0&&
		!memcmp(
			app.input_buffer+sizeof("\033[<2;3;2M")-1,
			"\033[<2;3;2m",sizeof("\033[<2;3;2m")-1
		),"SGR mouse releases use the lower-case terminator");
	terminal_test_clear_input(&app);
	event=mock_pointer_event(
		WINDOW_EVENT_POINTER_AXIS,2*app.font->advance+1,line_height+1,REL_WHEEL,1
	);
	check(terminal_app_handle_event(&app,&event)==0&&
		app.input_length==sizeof("\033[<64;3;2M")-1&&
		!memcmp(app.input_buffer,"\033[<64;3;2M",sizeof("\033[<64;3;2M")-1),
		"SGR wheel reports use the xterm wheel button range");
	terminal_test_clear_input(&app);
	event.input.input_code=REL_WHEEL_HI_RES,event.input.input_value=60;
	check(terminal_app_handle_event(&app,&event)==0&&!app.input_length&&
		app.wheel_input.vertical_remainder==60,
		"partial high-resolution wheel input does not emit an xterm report");
	check(terminal_app_handle_event(&app,&event)==0&&
		app.input_length==sizeof("\033[<64;3;2M")-1&&
		!app.wheel_input.vertical_remainder,
		"two half-detents emit exactly one xterm wheel report");
	terminal_test_clear_input(&app);
	event.input.input_value=2*GUI_SCROLL_WHEEL_HI_RES_UNITS;
	check(terminal_app_handle_event(&app,&event)==0&&
		app.input_length==2*(sizeof("\033[<64;3;2M")-1)&&
		!memcmp(app.input_buffer,"\033[<64;3;2M\033[<64;3;2M",
			sizeof("\033[<64;3;2M\033[<64;3;2M")-1),
		"multi-detent high-resolution input emits one xterm report per detent");
	terminal_test_clear_input(&app);
	check(terminal_app_feed_output(&app,"\033[?1002h",sizeof("\033[?1002h")-1)==0,
		"drag mouse tracking enables");
	event=mock_pointer_event(
		WINDOW_EVENT_POINTER_MOTION,3*app.font->advance+1,2*line_height+1,REL_X,1
	);
	check(terminal_app_handle_event(&app,&event)==0&&!app.input_length,
		"drag tracking filters motion while no button is pressed");
	event=mock_pointer_event(
		WINDOW_EVENT_POINTER_BUTTON,2*app.font->advance+1,line_height+1,BTN_LEFT,1
	);
	check(terminal_app_handle_event(&app,&event)==0,"drag fixture presses the primary button");
	event=mock_pointer_event(
		WINDOW_EVENT_POINTER_MOTION,3*app.font->advance+1,2*line_height+1,REL_X,1
	);
	check(terminal_app_handle_event(&app,&event)==0&&
		app.input_length>=sizeof("\033[<32;4;3M")-1&&
		!memcmp(
			app.input_buffer+app.input_length-(sizeof("\033[<32;4;3M")-1),
			"\033[<32;4;3M",sizeof("\033[<32;4;3M")-1
		),"drag tracking reports motion only while a button is held");
	terminal_test_clear_input(&app);
	free(app.clipboard);
	app.clipboard=malloc(sizeof("paste"));
	check(app.clipboard!=NULL,"bracketed-paste fixture allocates clipboard text");
	if(app.clipboard){
		memcpy(app.clipboard,"paste",sizeof("paste"));
		app.clipboard_length=sizeof("paste")-1;
	}
	check(terminal_app_feed_output(&app,"\033[?2004h",sizeof("\033[?2004h")-1)==0&&
		terminal_app_key(&app,KEY_LEFTCTRL,1)==0&&
		terminal_app_key(&app,KEY_LEFTSHIFT,1)==0&&terminal_app_key(&app,KEY_V,1)==0&&
		app.input_length==sizeof("\033[200~paste\033[201~")-1&&
		!memcmp(app.input_buffer,"\033[200~paste\033[201~",sizeof("\033[200~paste\033[201~")-1),
		"clipboard paste is framed atomically when bracketed paste is enabled");
	terminal_app_keyboard_reset(&app);
	terminal_test_clear_input(&app);
	check(terminal_app_feed_output(&app,"\033[?1h",sizeof("\033[?1h")-1)==0&&
		terminal_app_key(&app,KEY_UP,1)==0&&app.input_length==3&&
		!memcmp(app.input_buffer,"\033OA",3),"application cursor mode selects SS3 arrow sequences");
	terminal_test_clear_input(&app);
	check(terminal_app_key(&app,KEY_LEFTSHIFT,1)==0&&terminal_app_key(&app,KEY_LEFT,1)==0&&
		terminal_app_key(&app,KEY_LEFTSHIFT,0)==0&&
		terminal_app_key(&app,KEY_LEFTCTRL,1)==0&&terminal_app_key(&app,KEY_F5,1)==0&&
		terminal_app_key(&app,KEY_LEFTCTRL,0)==0&&
		terminal_app_key(&app,KEY_LEFTALT,1)==0&&terminal_app_key(&app,KEY_DELETE,1)==0&&
		terminal_app_key(&app,KEY_LEFTALT,0)==0&&
		terminal_app_key(&app,KEY_LEFTSHIFT,1)==0&&terminal_app_key(&app,KEY_LEFTALT,1)==0&&
		terminal_app_key(&app,KEY_LEFTCTRL,1)==0&&terminal_app_key(&app,KEY_F1,1)==0&&
		app.input_length==sizeof("\033[1;2D\033[15;5~\033[3;3~\033[1;8P")-1&&
		!memcmp(
			app.input_buffer,"\033[1;2D\033[15;5~\033[3;3~\033[1;8P",
			sizeof("\033[1;2D\033[15;5~\033[3;3~\033[1;8P")-1
		),"special keys encode Shift, Control, Alt, and combined xterm modifiers");
	terminal_app_keyboard_reset(&app);
	terminal_test_clear_input(&app);
	check(terminal_app_feed_output(&app,"\033[?1004h",sizeof("\033[?1004h")-1)==0,
		"focus reporting enables");
	event=(struct window_event){.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_FOCUS_OUT};
	check(terminal_app_handle_event(&app,&event)==0,"focus-out report queues");
	event.type=WINDOW_EVENT_KEYBOARD_FOCUS_IN;
	check(terminal_app_handle_event(&app,&event)==0&&app.input_length==6&&
		!memcmp(app.input_buffer,"\033[O\033[I",6),"focus changes emit xterm focus reports");
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_DOWN,
		.input={.local_x=1,.local_y=1,.slot=7},
	};
	check(terminal_app_handle_event(&app,&event)==0&&app.selecting&&
		app.touch_selecting&&app.selection_slot==7,
		"touch selection captures its initiating contact");
	event.input.slot=8;
	check(terminal_app_handle_event(&app,&event)==0&&app.selection_slot==7,
		"another touch contact cannot replace an active selection");
	event.type=WINDOW_EVENT_TOUCH_CANCEL;
	check(terminal_app_handle_event(&app,&event)==0&&app.selecting,
		"touch cancellation from another slot is ignored");
	event.input.slot=7;
	check(terminal_app_handle_event(&app,&event)==0&&!app.selecting&&!app.selection_valid,
		"touch cancellation releases the matching selection contact");
	terminal_test_clear_input(&app);
	check(terminal_app_feed_output(&app,"\033=",sizeof("\033=")-1)==0&&
		terminal_app_resize_screen(&app,12,4)==0&&terminal_app_key(&app,KEY_KP1,1)==0&&
		terminal_app_key(&app,KEY_KPPLUS,1)==0&&terminal_app_key(&app,KEY_KPENTER,1)==0&&
		app.input_length==9&&!memcmp(app.input_buffer,"\033Oq\033Ok\033OM",9),
		"application keypad mode survives resize and emits VT100 SS3 sequences");
	terminal_test_clear_input(&app);
	check(terminal_app_feed_output(&app,"\033>",sizeof("\033>")-1)==0&&
		terminal_app_key(&app,KEY_KP1,1)==0&&terminal_app_key(&app,KEY_KPENTER,1)==0&&
		app.input_length==2&&!memcmp(app.input_buffer,"1\r",2),
		"numeric keypad mode restores printable digits and carriage return");
	check(terminal_app_destroy(&app)==0&&mock.pty_closes==1,
		"input-protocol fixture releases its PTY and buffers");
}

static void test_system_clipboard(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	mock_reset();
	mock.caps.features|=WINDOW_FEATURE_CLIPBOARD;
	check(terminal_app_init(&app,&config)==0&&terminal_app_open(&app)==0,
		"system clipboard fixture opens a clipboard-capable window");
	check(terminal_app_feed_output(&app,"copy",4)==0&&
		terminal_app_selection_begin(&app,1,1,0,false)==0&&
		terminal_app_selection_end(
			&app,4*(int64_t)app.font->advance+1,1,0,false
		)==0&&mock.clipboard_sets==1&&mock.clipboard_length==4&&
		!memcmp(mock.clipboard,"copy",4)&&app.clipboard_generation==2,
		"selection copy publishes UTF-8 text and records its generation");
	memcpy(mock.clipboard,"remote",6);
	mock.clipboard_length=6,mock.clipboard_owned=true,mock.clipboard_generation++;
	terminal_test_clear_input(&app);
	check(terminal_app_key(&app,KEY_LEFTCTRL,1)==0&&
		terminal_app_key(&app,KEY_LEFTSHIFT,1)==0&&terminal_app_key(&app,KEY_V,1)==0&&
		app.input_length==6&&!memcmp(app.input_buffer,"remote",6)&&
		app.clipboard_generation==3,
		"paste prefers the current system selection over the local snapshot");
	terminal_app_keyboard_reset(&app),terminal_test_clear_input(&app);
	mock.clipboard_stale_read=true;
	check(terminal_app_paste(&app)==0&&app.input_length==6&&
		mock.clipboard_reads>=3,
		"paste retries a stale generation before using the refreshed selection");
	terminal_test_clear_input(&app),mock.clipboard_error=EIO;
	errno=0;
	check(terminal_app_paste(&app)==-1&&errno==EIO&&!app.input_length,
		"paste reports hard clipboard failures instead of pasting a stale snapshot");
	terminal_test_clear_input(&app),mock.clipboard_error=0;
	mock.clipboard_owned=false,mock.clipboard_length=0,mock.clipboard_generation++;
	check(terminal_app_paste(&app)==0&&!app.input_length&&!app.clipboard_length,
		"an explicitly empty system selection clears the local fallback");
	check(terminal_app_destroy(&app)==0,"system clipboard fixture releases its window");
}

static void test_forced_teardown(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	mock_reset();
	check(terminal_app_init(&app,&config)==0&&terminal_app_open(&app)==0,
		"forced-teardown fixture starts a live shell");
	check(terminal_app_destroy(&app)==0&&mock.signal_count==3&&
		mock.signals[0]==SIGHUP&&mock.signals[1]==SIGTERM&&mock.signals[2]==SIGKILL&&
		mock.child_reaped&&mock.pty_closes==1&&mock.destroys==1,
		"teardown signals the PTY process group, escalates, reaps, and closes deterministically");
}

int main(void){
	test_output_indices();
	test_scrollback_and_selection();
	test_scrollback_search();
	test_wide_selection_and_resize();
	test_scroll_region_resize();
	test_index_scrollback();
	test_bulk_scrollback();
	test_repeat_scrollback();
	test_delayed_wrap_scrollback();
	test_tab_stop_resize();
	test_charset_resize();
	test_terminal_responses();
	test_csi_resize();
	test_palette_resize();
	test_runtime();
	test_render_resize_race();
	test_input_method_lifecycle();
	test_search_interactions();
	test_title_protocol();
	test_input_protocols();
	test_system_clipboard();
	test_forced_teardown();
	if(failures){
		printf("Terminal selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("Terminal selftest: all checks passed\n");
	return 0;
}
