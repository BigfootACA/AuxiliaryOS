/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../ui.h"
#include"../../gui/tests/window-fake.h"
#include<gui/i18n.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/wait.h>
#include<unistd.h>
#include<libtsm-int.h>

#define MOCK_PTY_FD 200
#define MOCK_CHILD 77
#define MOCK_PIXEL_WIDTH 640U
#define MOCK_PIXEL_HEIGHT 480U
#define MOCK_IO_CAPACITY 16384U
/* The cell the model is given when no window measured a face for it. */
#define TEST_CELL_WIDTH 8U
#define TEST_CELL_HEIGHT 16U
/* Enough steps for a configure to reach the grid through LVGL's layout. */
#define TEST_SETTLE_STEPS 8U

typedef struct terminal_mock terminal_mock;

struct terminal_mock{
	window_fake window;
	uint8_t clipboard[256];
	size_t clipboard_length;
	uint64_t clipboard_generation;
	unsigned clipboard_sets;
	unsigned clipboard_queries;
	unsigned clipboard_reads;
	int clipboard_error;
	bool clipboard_owned;
	bool clipboard_stale_read;
	uint8_t pty_output[MOCK_IO_CAPACITY];
	size_t pty_output_read;
	size_t pty_output_length;
	uint8_t pty_input[MOCK_IO_CAPACITY];
	size_t pty_input_length;
	struct winsize spawn_size;
	struct winsize resize_size;
	unsigned titles;
	unsigned spawns;
	unsigned serial_opens;
	int serial_error;
	char serial_path[TERMINAL_SERIAL_PATH_MAX];
	unsigned serial_baud;
	unsigned resizes;
	unsigned pty_closes;
	unsigned waits;
	int signals[4];
	size_t signal_count;
	int child_status;
	bool child_exited;
	bool child_reaped;
	bool pty_hup;
};

static terminal_mock mock;
static terminal_app app;
static terminal_ui ui;
static unsigned failures;

static terminal_config mock_config(char*const arguments[]);
static void mock_reset(void);

typedef struct terminal_wm_reply{
	int error;
	unsigned delay_ms;
}terminal_wm_reply;

static int32_t terminal_wm_reject(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque
){
	struct terminal_wm_reply*reply=opaque;
	(void)bus,(void)message;
	if(reply->delay_ms){
		ipcbus_call*deferred=ipcbus_defer(call);
		if(!deferred)return -errno;
		usleep(reply->delay_ms*1000U);
		(void)ipcbus_reply(deferred,0,NULL);
		return 0;
	}
	return -reply->error;
}

static bool terminal_wm_start(
	const char*path,terminal_wm_reply reply,pid_t*child
){
	int ready_pipe[2];
	pid_t pid;
	char ready;
	if(!path||!child||pipe(ready_pipe)<0)return false;
	if((pid=fork())<0){
		close(ready_pipe[0]);
		close(ready_pipe[1]);
		return false;
	}
	if(!pid){
		int bus,method;
		terminal_wm_reply*service_reply;
		close(ready_pipe[0]);
		service_reply=malloc(sizeof(*service_reply));
		if(!service_reply)_exit(2);
		*service_reply=reply;
		bus=ipcbus_create();
		method=bus>=0?ipcbus_create_method(
			bus,path,"Show",terminal_wm_reject,service_reply
		):-1;
		ready=method>=0?1:0;
		(void)write(ready_pipe[1],&ready,1);
		close(ready_pipe[1]);
		if(!ready)_exit(1);
		for(;;)(void)ipcbus_poll(bus,-1);
	}
	close(ready_pipe[1]);
	if(read(ready_pipe[0],&ready,1)!=1||!ready){
		close(ready_pipe[0]);
		(void)kill(pid,SIGKILL);
		(void)waitpid(pid,NULL,0);
		return false;
	}
	close(ready_pipe[0]);
	*child=pid;
	return true;
}

static void terminal_wm_stop(pid_t child){
	if(child>0){
		(void)kill(child,SIGTERM);
		(void)waitpid(child,NULL,0);
	}
}

static __attribute__((noinline)) int test_feed(terminal_app*target,const void*data,size_t length){
	gui_terminal view=target->screen;
	int r=terminal_app_feed_output(target,data,length);
	if(r<0)return r;
	return terminal_app_build_view(target,&view);
}

#define terminal_app_feed_output test_feed

static __attribute__((noinline)) int test_resize(terminal_app*target,size_t columns,size_t rows){
	int r=terminal_app_resize_screen(target,columns,rows);
	if(r<0)return r;
	gui_terminal view={0};
	return terminal_app_build_view(target,&view);
}

#define terminal_app_resize_screen test_resize

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static bool named_check(bool condition,const char*message){
	check(condition,message);
	if(condition)printf("PASS: %s\n",message);
	return condition;
}

/* The model alone, its cells the size a window's face would have made them. */
static int test_init(terminal_app*target,const terminal_config*config){
	if(terminal_app_init_model(target,config)<0)return -1;
	target->cell_width=TEST_CELL_WIDTH,target->cell_height=TEST_CELL_HEIGHT;
	return 0;
}

/* The terminal in its LVGL window on the mock output, its command started. */
static bool test_open(const terminal_config*config){
	static const gui_window_caps output;
	memset(&ui,0,sizeof(ui));
	if(terminal_app_init_model(&ui.app,config)<0)return false;
	if(terminal_ui_open(&ui,0,&output,SHELL_PREFS_THEME_DARK)==0&&terminal_ui_start(&ui)==0)return true;
	(void)terminal_ui_close(&ui);
	return false;
}

static bool test_prepare_with_wm(const terminal_config*config,const char*path){
	static const gui_window_caps output;
	memset(&ui,0,sizeof(ui));
	if(terminal_app_init_model(&ui.app,config)<0||
		terminal_ui_open(&ui,0,&output,SHELL_PREFS_THEME_DARK)<0)return false;
	return strlcpy(ui.wm_socket, path, sizeof(ui.wm_socket)) <
		sizeof(ui.wm_socket);
}

static void test_wm_show_policy(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	char path[96];
	pid_t child=0;
	unsigned sequence=0;
	int result;

	mock_reset();
	snprintf(path, sizeof(path), "/system/twm-%ld-%u",
		 (long)getpid(), sequence++);
	named_check(terminal_wm_start(path,(terminal_wm_reply){.error=EBUSY},&child),
		"terminal policy fixture starts a rejecting WM");
	if(child){
		errno=0;
		named_check(test_prepare_with_wm(&config,path)&&
			(result=terminal_ui_start(&ui))<0&&errno==EBUSY&&
			!(mock.window.info.flags&WINDOW_STATE_VISIBLE),
			"terminal preserves a WM policy rejection instead of showing directly");
		named_check(terminal_ui_close(&ui)==0,
			"terminal policy rejection still releases its window and PTY");
		terminal_wm_stop(child),child=0;
	}

	mock_reset();
	snprintf(path, sizeof(path), "/system/twm-%ld-%u",
		 (long)getpid(), sequence++);
	terminal_wm_reply slow_reply = { .delay_ms = 10500U };

	named_check(terminal_wm_start(path, slow_reply, &child),
		"terminal timeout fixture starts a slow-result WM");
	if(child){
		errno=0;
		named_check(test_prepare_with_wm(&config,path)&&
			(result=terminal_ui_start(&ui))==0&&
			(mock.window.info.flags&WINDOW_STATE_VISIBLE),
			"terminal falls back to direct visibility only for a WM timeout");
		named_check(terminal_ui_close(&ui)==0,
			"terminal timeout fallback releases its window and PTY");
		terminal_wm_stop(child),child=0;
	}
}

/* One step, then as much LVGL time as a press or a release needs to be read. */
static int test_step(void){
	int result=terminal_ui_step(&ui,0);
	aux_lv_tick(50);
	(void)aux_lv_timer_handler();
	return result;
}

static void test_center(lv_obj_t*obj,int64_t*x,int64_t*y){
	lv_area_t area;
	lv_obj_get_coords(obj,&area);
	*x=(area.x1+area.x2)/2,*y=(area.y1+area.y2)/2;
}

static bool terminal_test_tab_stop(const gui_terminal*terminal,size_t column){
	terminal_app*target=terminal==&app.screen?&app:&ui.app;
	return column<terminal->columns&&target->tsm->tab_ruler[column];
}

static int mock_window_hook(window_fake*fake,const char*method,ipcbus_view args,gui_window_answer*answer);

static void mock_reset(void){
	window_fake_fini(&mock.window);
	memset(&mock,0,sizeof(mock));
	window_fake_init(&mock.window,MOCK_PIXEL_WIDTH,MOCK_PIXEL_HEIGHT);
	mock.window.caps.features=WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|
		WINDOW_FEATURE_EVENTS|WINDOW_FEATURE_INPUT|WINDOW_FEATURE_CONFIGURE_BUFFER_EVENTS;
	mock.window.caps.supported_formats=WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888);
	mock.window.create_id=42;
	mock.window.hook=mock_window_hook;
	mock.window.hook_opaque=&mock;
	mock.clipboard_generation=1;
}

static void mock_clipboard_bump(terminal_mock*state){
	state->clipboard_generation++;
	if(!state->clipboard_generation)state->clipboard_generation++;
}

/* The selection as the output describes it, copied bytes of it read. */
static int mock_clipboard_answer(terminal_mock*state,gui_window_answer*answer,size_t copied,int error){
	ipcbus_writer*writer=gui_window_answer_begin(answer);
	ipcbus_write_key(writer,"generation");
	ipcbus_write_int(writer,(int64_t)state->clipboard_generation);
	ipcbus_write_key(writer,"length");
	ipcbus_write_int(writer,(int64_t)state->clipboard_length);
	ipcbus_write_key(writer,"format");
	ipcbus_write_int(writer,state->clipboard_owned?WINDOW_CLIPBOARD_FORMAT_UTF8:WINDOW_CLIPBOARD_FORMAT_NONE);
	ipcbus_write_key(writer,"copied");
	ipcbus_write_int(writer,(int64_t)copied);
	if(gui_window_answer_finish(answer)<0)return -1;
	if(error){errno=error;return -1;}
	return 0;
}

static int mock_clipboard_read(terminal_mock*state,ipcbus_view args,gui_window_answer*answer){
	ipcbus_shm_ref ref;
	void*text=NULL;
	int64_t generation=0;
	bool truncate=false;
	size_t capacity=0,copied;
	state->clipboard_reads++;
	if(!state->clipboard_owned)return mock_clipboard_answer(state,answer,0,ENODATA);
	if(state->clipboard_stale_read){
		state->clipboard_stale_read=false;
		mock_clipboard_bump(state);
		return mock_clipboard_answer(state,answer,0,EAGAIN);
	}
	(void)window_fake_arg_int(args,"generation",&generation);
	(void)window_fake_arg_bool(args,"truncate",&truncate);
	if(generation&&(uint64_t)generation!=state->clipboard_generation)
		return mock_clipboard_answer(state,answer,0,EAGAIN);
	if(window_fake_arg_shm(args,"text",&ref,&text))capacity=(size_t)ref.size;
	if(capacity<state->clipboard_length&&!truncate){
		if(text)(void)ipcbus_shm_unmap(&ref,text);
		return mock_clipboard_answer(state,answer,0,ENOSPC);
	}
	copied=capacity<state->clipboard_length?capacity:state->clipboard_length;
	if(copied)memcpy(text,state->clipboard,copied);
	if(text)(void)ipcbus_shm_unmap(&ref,text);
	return mock_clipboard_answer(state,answer,copied,0);
}

/* The calls the terminal makes past drawing its window: its title, and the clipboard. */
static int mock_window_hook(window_fake*fake,const char*method,ipcbus_view args,gui_window_answer*answer){
	terminal_mock*state=fake->hook_opaque;
	ipcbus_writer*writer;
	if(!strcmp(method,"SetTitle")){state->titles++;return WINDOW_FAKE_UNHANDLED;}
	if(!strcmp(method,"AcknowledgeActivity"))return 0;
	if(strncmp(method,"Clipboard",9))return WINDOW_FAKE_UNHANDLED;
	if(state->clipboard_error){errno=state->clipboard_error;return -1;}
	if(!strcmp(method,"ClipboardSet")){
		ipcbus_view text=ipcbus_view_get(args,"text");
		const void*data;
		size_t length=0;
		if(ipcbus_view_type(text)!=IPCBUS_TYPE_BLOB){errno=EINVAL;return -1;}
		data=ipcbus_view_blob(text,&length);
		if(length>sizeof(state->clipboard)){errno=EINVAL;return -1;}
		if(length)memcpy(state->clipboard,data,length);
		state->clipboard_length=length;
		state->clipboard_owned=true,state->clipboard_sets++;
		mock_clipboard_bump(state);
		writer=gui_window_answer_begin(answer);
		ipcbus_write_key(writer,"generation");
		ipcbus_write_int(writer,(int64_t)state->clipboard_generation);
		return gui_window_answer_finish(answer);
	}
	if(!strcmp(method,"ClipboardQuery")){
		state->clipboard_queries++;
		writer=gui_window_answer_begin(answer);
		ipcbus_write_key(writer,"generation");
		ipcbus_write_int(writer,(int64_t)state->clipboard_generation);
		ipcbus_write_key(writer,"length");
		ipcbus_write_int(writer,(int64_t)state->clipboard_length);
		ipcbus_write_key(writer,"format");
		ipcbus_write_int(writer,state->clipboard_owned?WINDOW_CLIPBOARD_FORMAT_UTF8:WINDOW_CLIPBOARD_FORMAT_NONE);
		ipcbus_write_key(writer,"owned");
		ipcbus_write_bool(writer,state->clipboard_owned);
		ipcbus_write_key(writer,"ownerWindow");
		ipcbus_write_int(writer,state->clipboard_owned?42:WINDOW_UAPI_ID_AUTO);
		ipcbus_write_key(writer,"ownerPid");
		ipcbus_write_int(writer,state->clipboard_owned?MOCK_CHILD:0);
		return gui_window_answer_finish(answer);
	}
	if(!strcmp(method,"ClipboardRead"))return mock_clipboard_read(state,args,answer);
	return WINDOW_FAKE_UNHANDLED;
}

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
	/* The fake window has no descriptor: its events wait in the client's queue, which the step reads. */
	for(nfds_t index=0;index<count;index++){
		fds[index].revents=0;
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

static int mock_open_serial(
	void*opaque,const char*path,unsigned baud,int*fd
){
	terminal_mock*state=opaque;
	if(!terminal_serial_port_valid(path)||!terminal_serial_baud_valid(baud)){
		errno=EINVAL;
		return -1;
	}
	if(state->serial_error){
		errno=state->serial_error;
		return -1;
	}
	state->serial_opens++;
	strlcpy(state->serial_path,path,sizeof(state->serial_path));
	state->serial_baud=baud;
	*fd=MOCK_PTY_FD;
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
	.open_serial=mock_open_serial,
};

static terminal_config mock_config(char*const arguments[]){
	return (terminal_config){
		.backend=&mock_backend,
		.backend_opaque=&mock,
		.window_ops=&window_fake_ops,
		.window_opaque=&mock.window,
		.command="/bin/sh",
		.arguments=arguments,
		.columns=20,
		.rows=4,
		.scrollback_rows=8,
	};
}

static void mock_queue_event(const struct window_event*event){
	window_fake_events(&mock.window,event,1);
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
		test_init(&app,&config)==0&&app.output==WINDOW_OUTPUT_INDEX_MAX,
		"terminal accepts the maximum usable output index"
	);
	check(terminal_app_destroy(&app)==0,"unopen terminal destroys after output validation");
	config.output=UINT32_MAX;
	errno=0;
	check(
		test_init(&app,&config)<0&&errno==EINVAL,
		"terminal rejects the reserved output index sentinel"
	);
}

static void test_scrollback_and_selection(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	const char output[]="one\r\ntwo\r\nthree\r\nfour";
	config.columns=8,config.rows=3,config.scrollback_rows=4;
	mock_reset();
	check(test_init(&app,&config)==0&&
		terminal_app_resize_screen(&app,8,3)==0,
		"terminal screen initializes independently of a real window");
	app.terminal_frame=(gui_rect){0,0,48,27};
	check(terminal_app_feed_output(&app,output,sizeof(output)-1)==0&&
		app.history_count==1&&app.history_sequence==1,
		"line output leaving the viewport enters bounded scrollback");
	check(terminal_app_scroll(&app,1)==0&&app.view_offset==1,
		"scrollback view moves away from the live bottom");
	check(terminal_app_selection_begin(&app,1,1,0,false)==0&&
		terminal_app_selection_end(&app,2*app.cell_width+1,1,0,false)==0&&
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
	check(test_init(&app,&config)==0&&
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
	check(test_init(&app,&config)==0&&terminal_app_resize_screen(&app,6,2)==0&&
		terminal_app_feed_output(&app,text,sizeof(text)-1)==0,
		"wide-selection fixture stores mixed terminal output");
	app.terminal_frame=(gui_rect){0,0,6*app.cell_width,18};
	check(terminal_app_selection_begin(&app,1,1,0,false)==0&&
		terminal_app_selection_end(&app,1,1,0,false)==0&&
		app.clipboard_length==3&&!memcmp(app.clipboard,"A\xcc\x81",3),
		"selecting a combined cell copies its complete UTF-8 sequence");
	check(terminal_app_selection_begin(
		&app,2*(int64_t)app.cell_width+1,1,0,false
	)==0&&terminal_app_selection_end(
		&app,2*(int64_t)app.cell_width+1,1,0,false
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

/* A window that shrinks and grows back while it is laid out keeps the prompt where it was. */
static void test_passing_shrink(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	config.columns=8,config.rows=4,config.scrollback_rows=4;
	mock_reset();
	check(test_init(&app,&config)==0&&terminal_app_resize_screen(&app,8,4)==0&&
		terminal_app_feed_output(&app,"$ ",2)==0&&terminal_app_resize_screen(&app,8,1)==0&&
		terminal_app_resize_screen(&app,8,4)==0&&!app.history_count&&
		gui_terminal_cell_at(&app.screen,0,0)->code=='$'&&app.screen.cursor_row==0&&
		app.screen.cursor_column==2,
		"a shorter screen drops the blank rows below the cursor before any above it");
	check(terminal_app_feed_output(&app,"\r\na\r\nb\r\nc",sizeof("\r\na\r\nb\r\nc")-1)==0&&
		terminal_app_resize_screen(&app,8,2)==0&&app.history_count==2&&
		gui_terminal_cell_at(&app.screen,0,0)->code=='b'&&app.screen.cursor_row==1,
		"rows above a cursor that no longer fits still go to the scrollback");
	check(terminal_app_destroy(&app)==0,"passing-shrink fixture tears down cleanly");
}

static void test_scroll_region_resize(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	config.columns=8,config.rows=5,config.scrollback_rows=4;
	mock_reset();
	check(test_init(&app,&config)==0&&
		terminal_app_resize_screen(&app,8,5)==0&&
		terminal_app_feed_output(
			&app,"\033[2;4r\033[?47h\033[1;3r\033[?47l\033[?6h\033[4h",
			sizeof("\033[2;4r\033[?47h\033[1;3r\033[?47l\033[?6h\033[4h")-1
		)==0&&terminal_app_resize_screen(&app,8,7)==0&&
		(app.tsm->flags&TSM_SCREEN_REL_ORIGIN)&&(app.tsm->flags&TSM_SCREEN_INSERT_MODE)&&
		app.tsm->margin_top==0&&app.tsm->margin_bottom==6,
		"tsm growth resets margins and retains origin and insert modes");
	check(terminal_app_destroy(&app)==0,"grown scroll-region fixture tears down cleanly");
	mock_reset();
	check(test_init(&app,&config)==0&&
		terminal_app_resize_screen(&app,8,5)==0&&
		terminal_app_feed_output(
			&app,"\033[2;4r\033[?47h\033[1;3r\033[?47l\033[?6h\033[4h",
			sizeof("\033[2;4r\033[?47h\033[1;3r\033[?47l\033[?6h\033[4h")-1
		)==0&&terminal_app_resize_screen(&app,8,4)==0&&
		(app.tsm->flags&TSM_SCREEN_REL_ORIGIN)&&(app.tsm->flags&TSM_SCREEN_INSERT_MODE)&&
		app.tsm->margin_top==0&&app.tsm->margin_bottom==3,
		"tsm shrink resets margins to the new viewport");
	check(terminal_app_resize_screen(&app,8,2)==0&&app.screen.cursor_row<2&&
		app.tsm->margin_top==0&&app.tsm->margin_bottom==1,
		"a shrink below a region's height keeps the cursor and margins in bounds");
	check(terminal_app_destroy(&app)==0,"shrunk scroll-region fixture tears down cleanly");
}

static void test_index_scrollback(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	const gui_terminal_cell*history;
	config.columns=4,config.rows=3,config.scrollback_rows=4;
	mock_reset();
	check(test_init(&app,&config)==0&&
		terminal_app_resize_screen(&app,4,3)==0&&
		terminal_app_feed_output(
			&app,"A\033[2;1HB\033[3;1HC\033D",
			sizeof("A\033[2;1HB\033[3;1HC\033D")-1
		)==0&&app.history_count==1&&app.history_sequence==1,
		"full-screen IND contributes exactly one row to scrollback");
	history=terminal_line_at(&app,0);
	check(history&&history->code=='A',"IND scrollback retains the displaced top row");
	check(terminal_app_feed_output(
		&app,"\033[2;3r\033[3;1H\033D",sizeof("\033[2;3r\033[3;1H\033D")-1
	)==0&&app.history_count==1&&app.history_sequence==1,
		"partial-region IND does not add internal rows to scrollback");
	check(terminal_app_destroy(&app)==0,"IND scrollback fixture tears down cleanly");
}

static void test_bulk_scrollback(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	uint32_t first,second;
	config.columns=4,config.rows=3,config.scrollback_rows=8;
	mock_reset();
	check(test_init(&app,&config)==0&&
		terminal_app_resize_screen(&app,4,3)==0&&
		terminal_app_feed_output(
			&app,"A\033[2;1HB\033[3;1HC\033[2S",
			sizeof("A\033[2;1HB\033[3;1HC\033[2S")-1
		)==0&&app.history_count==2&&app.history_sequence==2,
		"a multi-row terminal operation contributes every displaced row to scrollback");
	first=terminal_line_at(&app,0)->code,second=terminal_line_at(&app,1)->code;
	check(first=='A'&&second=='B'&&
		gui_terminal_cell_at(&app.screen,0,0)->code=='C',
		"tsm retains displaced rows in logical order");
	check(terminal_app_destroy(&app)==0,"bulk scrollback fixture tears down cleanly");
}

static void test_repeat_scrollback(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	uint32_t first,second;
	config.columns=4,config.rows=2,config.scrollback_rows=8;
	mock_reset();
	check(test_init(&app,&config)==0&&
		terminal_app_resize_screen(&app,4,2)==0&&terminal_app_feed_output(&app,"Z",1)==0&&
		terminal_app_resize_screen(&app,6,2)==0&&
		terminal_app_feed_output(&app,"\033[2b",sizeof("\033[2b")-1)==0&&
		gui_terminal_cell_at(&app.screen,0,0)->code=='Z'&&
		gui_terminal_cell_at(&app.screen,1,0)->code=='Z'&&
		gui_terminal_cell_at(&app.screen,2,0)->code=='Z',
		"screen resize preserves the preceding graphic used by REP");
	check(terminal_app_destroy(&app)==0,"REP resize fixture tears down cleanly");
	mock_reset();
	check(test_init(&app,&config)==0&&
		terminal_app_resize_screen(&app,4,2)==0&&
		terminal_app_feed_output(
			&app,"TOP\033[2;1HX\033[8b",sizeof("TOP\033[2;1HX\033[8b")-1
		)==0&&app.history_count==2&&app.history_sequence==2,
		"one REP operation records each automatic-wrap scroll");
	first=terminal_line_at(&app,0)->code,second=terminal_line_at(&app,1)->code;
	check(first=='T'&&second=='X'&&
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
	check(test_init(&app,&config)==0&&
		terminal_app_resize_screen(&app,4,2)==0&&
		terminal_app_feed_output(
			&app,"TOP\033[2;1HWXYZ",sizeof("TOP\033[2;1HWXYZ")-1
		)==0&&!app.history_count&&!app.history_sequence&&app.tsm->cursor_x==4,
		"a full bottom row remains visible without premature scrollback");
	check(terminal_app_feed_output(&app,"Q",1)==0&&app.history_count==1&&
		app.history_sequence==1&&gui_terminal_cell_at(&app.screen,0,0)->code=='W',
		"the following printable character performs one scrollback-producing wrap");
	history=terminal_line_at(&app,0);
	check(history&&history->code=='T',"delayed autowrap retains the displaced top row");
	check(terminal_app_destroy(&app)==0,"delayed-wrap scrollback fixture tears down cleanly");
	mock_reset();
	check(test_init(&app,&config)==0&&
		terminal_app_resize_screen(&app,4,2)==0&&
		terminal_app_feed_output(&app,"ABCD",4)==0&&app.tsm->cursor_x==4&&
		terminal_app_resize_screen(&app,6,2)==0&&app.tsm->cursor_x==4&&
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
	check(test_init(&app,&config)==0&&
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
	check(test_init(&app,&config)==0&&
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
	static const char initial[]="\033[?60;1;6;9;15c\033[0n\033[1;1R\033[?3;4R";
	terminal_config config=mock_config(arguments);
	config.columns=8,config.rows=6,config.scrollback_rows=4;
	mock_reset();
	check(test_init(&app,&config)==0&&terminal_app_resize_screen(&app,8,6)==0,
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
	check(test_init(&app,&config)==0&&terminal_app_resize_screen(&app,4,2)==0&&
		terminal_app_feed_output(
			&app,"Q\033[?1;5h\033[!",sizeof("Q\033[?1;5h\033[!")-1
		)==0&&terminal_app_resize_screen(&app,6,2)==0&&(app.tsm->flags&TSM_SCREEN_INVERSE)&&
		terminal_app_feed_output(&app,"pX",2)==0&&
		gui_terminal_cell_at(&app.screen,0,0)->code=='Q'&&
		gui_terminal_cell_at(&app.screen,1,0)->code=='X'&&!app.screen.application_cursor_keys&&
		!(app.tsm->flags&TSM_SCREEN_INVERSE),
		"resize preserves a streamed CSI intermediate until DECSTR consumes its final byte");
	check(terminal_app_destroy(&app)==0,"CSI resize fixture tears down cleanly");
}

static void test_palette_resize(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	const gui_terminal_cell*cell;
	config.columns=4,config.rows=2,config.scrollback_rows=4;
	mock_reset();
	check(test_init(&app,&config)==0&&terminal_app_resize_screen(&app,4,2)==0&&
		terminal_app_feed_output(
			&app,"\033[38;2;18;52",sizeof("\033[38;2;18;52")-1
		)==0&&terminal_app_resize_screen(&app,6,2)==0&&
		terminal_app_feed_output(
			&app,";86mA",sizeof(";86mA")-1
		)==0,"resize preserves a streamed true-colour SGR command");
	cell=gui_terminal_cell_at(&app.screen,0,0);
	check(cell&&!cell->foreground_indexed&&
		cell->foreground.red==0x12&&cell->foreground.green==0x34&&cell->foreground.blue==0x56,
		"resize preserves RGB colour components");
	check(terminal_app_feed_output(&app,"\033[38;5;196mB",sizeof("\033[38;5;196mB")-1)==0&&
		gui_terminal_cell_at(&app.screen,1,0)->foreground.red==255&&
		gui_terminal_cell_at(&app.screen,1,0)->foreground.green==0,
		"256-colour SGR reaches the rendered cell after resize");
	check(terminal_app_destroy(&app)==0,"palette resize fixture tears down cleanly");
}

static void test_runtime(void){
	static char*arguments[]={"/bin/sh",NULL};
	static const char output[]="hello\r\n\033[31mR\033[0m \xe2\x82\xac";
	static const uint8_t expected_input[]={'A',3,0x1b,'[','A'};
	terminal_config config=mock_config(arguments);
	terminal_app*app=&ui.app;
	const gui_accessibility_node*accessible_terminal;
	const gui_terminal_cell*cell;
	struct window_event event;
	unsigned presents;
	size_t page;
	mock_reset();
	mock.window.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
	check(test_open(&config),"runtime opens an LVGL window and spawns a shell on a PTY");
	if(!ui.window)return;
	check(mock.window.creates==1&&mock.window.maps>=1&&mock.window.presents>=1&&mock.spawns==1&&
		mock.spawn_size.ws_col==20&&mock.spawn_size.ws_row==4&&!mock.titles,
		"the window fits the requested grid and an unsupported title call is not attempted");
	presents=mock.window.presents;
	mock_queue_output(output,sizeof(output)-1);
	check(test_step()==1&&mock.window.presents>presents,
		"the step drains PTY output and LVGL presents the changed cells");
	cell=gui_terminal_cell_at(&app->screen,0,0);
	check(cell&&cell->code=='h'&&gui_terminal_cell_at(&app->screen,0,1)->code=='R'&&
		gui_terminal_cell_at(&app->screen,2,1)->code==0x20ac,
		"ANSI and split-safe UTF-8 output reach the GUI terminal view");
	check(gui_terminal_cell_at(&app->screen,0,1)->foreground.red>150,
		"ANSI SGR color state is retained in rendered cells");
	check(mock.window.accessibility_sets&&
		window_fake_accessibility_find(&mock.window,"Terminal output",WINDOW_ACCESSIBILITY_ROLE_TERMINAL),
		"the terminal publishes its own accessibility tree on the LVGL window");
	{
		const struct window_accessibility_node*port=window_fake_accessibility_find(
			&mock.window,"Open serial port",WINDOW_ACCESSIBILITY_ROLE_BUTTON
		);
		check(port!=NULL,"the serial action is read by name");
		if(port){
			window_fake_accessibility_action(
				&mock.window,port->id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0
			);
			check(test_step()==1&&ui.serial_dialog&&ui.serial_port&&ui.serial_baud,
				"the serial action opens a port and baud dialog");
			mock_queue_key(KEY_ESC,1);
			check(test_step()==1&&!ui.serial_dialog,"Escape dismisses the serial dialog");
			lv_obj_send_event(ui.serial_action,LV_EVENT_CLICKED,NULL);
			check(ui.serial_dialog!=NULL,"the serial action opens the dialog again");
			/* As a click beside it does. */
			if(ui.serial_dialog)lv_msgbox_close(ui.serial_dialog);
			check(!ui.serial_dialog&&!ui.serial_port&&!ui.serial_baud&&!ui.serial_error,
				"a dialog that goes by itself leaves no pointer to it");
		}
	}
	{
		unsigned closes=mock.pty_closes;
		size_t signals=mock.signal_count;
		mock.serial_error=ENOENT;
		errno=0;
		check(terminal_app_open_serial(app,"/dev/ttyS9",9600)<0&&errno==ENOENT&&
			app->running&&app->child_running&&!app->serial_mode&&
			mock.pty_closes==closes&&mock.signal_count==signals,
			"a port that does not open leaves the running shell alone");
		mock.serial_error=0;
	}
	check(terminal_accessibility_build(app)==0&&
		app->accessibility_tree.count==4&&
		strstr(app->accessibility_text,"hello")&&strstr(app->accessibility_text,"R")&&
		app->accessibility_text_length<TERMINAL_ACCESSIBILITY_TEXT_MAX&&
		(gui_accessibility_find(&app->accessibility_tree,
			TERMINAL_ACCESSIBILITY_TERMINAL_ID)->state&GUI_ACCESSIBILITY_STATE_MULTILINE),
		"terminal semantics expose the visible screen");
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_ACCESSIBILITY_ACTION,
		.accessibility={
			.node_id=TERMINAL_ACCESSIBILITY_TERMINAL_ID,
			.action=WINDOW_ACCESSIBILITY_ACTION_FOCUS,
		},
	};
	app->focused=false;
	check(terminal_app_handle_event(app,&event)==1&&app->focused,
		"accessibility focus restores terminal input focus");
	check(terminal_app_feed_output(
		app,"\r\none\r\ntwo\r\nthree\r\nfour\r\nfive",
		sizeof("\r\none\r\ntwo\r\nthree\r\nfour\r\nfive")-1
	)==0&&app->history_count,"accessibility scroll fixture creates terminal history");
	page=app->screen.rows>1?app->screen.rows-1:1;
	check(terminal_accessibility_build(app)==0&&
		(accessible_terminal=gui_accessibility_find(
			&app->accessibility_tree,TERMINAL_ACCESSIBILITY_TERMINAL_ID
		))&&accessible_terminal->numeric&&accessible_terminal->value_now==0&&
		accessible_terminal->value_maximum==(int64_t)app->history_count&&
		accessible_terminal->value_step==(int64_t)page&&
		(accessible_terminal->actions&
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_SET_VALUE)),
		"terminal accessibility exposes its bounded scrollback viewport");
	event.accessibility.action=WINDOW_ACCESSIBILITY_ACTION_INCREMENT;
	check(terminal_app_handle_event(app,&event)==1&&
		app->view_offset==(page<app->history_count?page:app->history_count),
		"accessibility increment scrolls one terminal page into history");
	event.accessibility.action=WINDOW_ACCESSIBILITY_ACTION_DECREMENT;
	check(terminal_app_handle_event(app,&event)==1&&!app->view_offset,
		"accessibility decrement returns one terminal page toward live output");
	event.accessibility.action=WINDOW_ACCESSIBILITY_ACTION_SET_VALUE;
	event.accessibility.value=INT64_MAX;
	check(terminal_app_handle_event(app,&event)==1&&
		app->view_offset==app->history_count,
		"accessibility set-value clamps at the oldest retained terminal row");
	event.accessibility.value=-1;
	check(terminal_app_handle_event(app,&event)==1&&!app->view_offset,
		"accessibility set-value clamps negative offsets at live output");
	/* The same action arriving from the output takes the window's way to the model. */
	window_fake_accessibility_action(
		&mock.window,TERMINAL_ACCESSIBILITY_TERMINAL_ID,WINDOW_ACCESSIBILITY_ACTION_INCREMENT,0
	);
	check(test_step()==1&&app->view_offset,"an accessibility action on the window scrolls the terminal");
	(void)terminal_app_scroll(app,-(int64_t)app->view_offset);
	mock_queue_key(KEY_LEFTSHIFT,1);
	mock_queue_key(KEY_A,1);
	mock_queue_key(KEY_LEFTSHIFT,0);
	mock_queue_key(KEY_LEFTCTRL,1);
	mock_queue_key(KEY_C,1);
	mock_queue_key(KEY_LEFTCTRL,0);
	mock_queue_key(KEY_UP,1);
	check(test_step()==1&&test_step()==1&&
		mock.pty_input_length==sizeof(expected_input)&&
		!memcmp(mock.pty_input,expected_input,sizeof(expected_input)),
		"targeted window key events translate to printable, control, and ANSI input");
	window_fake_set_size(&mock.window,mock.window.info.width+app->cell_width,mock.window.info.height+app->cell_height);
	mock_queue_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_CONFIGURE,
		.flags=WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED,
		.window_id=42,
		.width=mock.window.info.width,
		.height=mock.window.info.height,
	});
	for(unsigned step=0;step<TEST_SETTLE_STEPS&&app->screen.rows!=5;step++)(void)test_step();
	check(mock.window.unmaps==1&&app->screen.columns==21&&app->screen.rows==5&&mock.resizes>=1&&
		mock.resize_size.ws_col==21&&mock.resize_size.ws_row==5,
		"configure remaps the window and propagates the new grid to the PTY");
	presents=mock.window.presents;
	mock_queue_output("bye",3);
	mock.pty_hup=true,mock.child_exited=true,mock.child_status=7<<8;
	check(test_step()==0&&!app->running&&terminal_app_exit_status(app)==7&&
		mock.window.presents>presents,
		"PTY tail output is drawn before an exited shell ends the loop");
	/* Closing the window's client is what takes the window away. */
	check(terminal_ui_close(&ui)==0&&mock.pty_closes==1&&mock.window.closes==1&&!mock.signal_count,
		"normally reaped shell and window release every owned resource once");
}

static void test_paused_ui_lifecycle(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	terminal_app*target=&ui.app;
	gui_window_client*client;
	struct window_event event;
	mock_reset();
	check(test_open(&config),"paused terminal fixture opens its mock window");
	if(!ui.window)return;
	client=target->client;
	/* The fake transport does not create an activity window itself; seed the
	 * observed RESUMED state so the next event follows the real client path. */
	client->activity=WINDOW_ACTIVITY_RESUMED;
	client->activity_window=mock.window.info.id;
	client->activity_revision=1;
	client->event_head=client->event_count=0;
	client->event_overflow=false;
	if(!client->mapping)client->mapping=mock.window.pixels;
	target->touch[0]=(typeof(target->touch[0])){.slot=3,.down=true};
	target->touch[1]=(typeof(target->touch[1])){.slot=4,.down=true};
	target->velocity=1200;
	target->pointer_buttons=1;
	ui.pointer_captured=true;
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_ACTIVITY,
		.window_id=client->activity_window,
		.activity={.revision=2,.state=WINDOW_ACTIVITY_PAUSED,.client=client->id},
	};
	mock_queue_event(&event);
	named_check(test_step()==1&&client->activity==WINDOW_ACTIVITY_PAUSED&&
		!target->touch[0].down&&!target->touch[1].down&&!target->velocity&&
		!target->pointer_buttons&&!ui.pointer_captured,
		"paused terminal drops touch, pointer, and inertia state before its next step");
	target->touch[0].down=false,target->touch[1].down=false;
	target->velocity=1200,target->touch_tick=0;
	named_check(test_step()==1&&target->velocity==1200,
		"paused terminal does not run the touch tick while activity input is gated");
	check(terminal_ui_close(&ui)==0,"paused terminal fixture closes cleanly");
}

static void test_input_method_lifecycle(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	terminal_app*app=&ui.app;
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_FOCUS_OUT,
	};
	mock_reset();
	check(test_open(&config)&&terminal_app_wants_ime(app),
		"a running focused terminal requests the input method");
	check(terminal_app_handle_event(app,&event)==0&&
		!terminal_app_wants_ime(app),
		"terminal focus loss suppresses the input method request");
	event.type=WINDOW_EVENT_KEYBOARD_FOCUS_IN;
	check(terminal_app_handle_event(app,&event)==0&&
		terminal_app_wants_ime(app),
		"terminal focus gain restores the input method request");
	terminal_app_request_stop(app);
	check(!terminal_app_wants_ime(app),
		"a stopped terminal suppresses the input method before teardown");
	app->running=true;
	event.type=WINDOW_EVENT_DESTROYED;
	check(terminal_app_handle_event(app,&event)==0&&
		!terminal_app_wants_ime(app),
		"window destruction suppresses an outstanding terminal input request");
	check(terminal_ui_close(&ui)==0,
		"input-method fixture closes its application lifecycle");
}

static void test_search_interactions(void){
	static char*arguments[]={"/bin/sh",NULL};
	static const char output[]="one\r\ntwo\r\none\r\nthree";
	terminal_config config=mock_config(arguments);
	terminal_app*app=&ui.app;
	struct window_event event;
	uint64_t match;
	int64_t x=0,y=0;
	mock_reset();
	check(test_open(&config)&&terminal_app_feed_output(app,output,sizeof(output)-1)==0,
		"search interaction fixture opens with repeated output");
	if(!ui.window)return;
	check(terminal_app_key(app,KEY_LEFTCTRL,1)==0&&
		terminal_app_key(app,KEY_LEFTSHIFT,1)==0&&terminal_app_key(app,KEY_F,1)==0&&
		terminal_app_key(app,KEY_LEFTCTRL,0)==0&&
		terminal_app_key(app,KEY_LEFTSHIFT,0)==0&&app->search_active,
		"Ctrl+Shift+F opens terminal search without reaching the PTY");
	check(terminal_app_key(app,KEY_O,1)==0&&terminal_app_key(app,KEY_N,1)==0&&
		terminal_app_key(app,KEY_E,1)==0&&app->search_length==3&&
		!memcmp(app->search_query,"one",3)&&!app->input_length&&test_step()==1&&
		!lv_obj_has_flag(ui.search,LV_OBJ_FLAG_HIDDEN)&&!strcmp(lv_label_get_text(ui.search_text),"one"),
		"typing edits the search query in the search bar without sending shell input");
	check(terminal_accessibility_build(app)==0&&
		app->accessibility_tree.count==TERMINAL_ACCESSIBILITY_NODE_COUNT&&
		gui_accessibility_find(
			&app->accessibility_tree,TERMINAL_ACCESSIBILITY_SEARCH_FIELD_ID
		)->value_length==3&&gui_accessibility_find(
			&app->accessibility_tree,TERMINAL_ACCESSIBILITY_SEARCH_NEXT_ID
		)->role==GUI_ACCESSIBILITY_ROLE_BUTTON,
		"active search exposes its query and navigation as semantic controls");
	match=app->search_match_first.line;
	test_center(ui.search_buttons[1],&x,&y);
	event=mock_pointer_event(WINDOW_EVENT_POINTER_MOTION,x,y,REL_X,0);
	mock_queue_event(&event);
	(void)test_step();
	event=mock_pointer_event(WINDOW_EVENT_POINTER_BUTTON,x,y,BTN_LEFT,1);
	mock_queue_event(&event);
	(void)test_step();
	check(!app->selecting&&!ui.pointer_captured,"a press on the search bar stays out of the grid");
	event.input.input_value=0;
	mock_queue_event(&event);
	(void)test_step();
	check(app->search_match_first.line!=match&&!app->input_length,
		"a click on next advances search without emitting xterm mouse input");
	match=app->search_match_first.line;
	test_center(ui.search_buttons[0],&x,&y);
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_DOWN,
		.window_id=42,
		.input={.local_x=x,.local_y=y,.slot=9},
	};
	mock_queue_event(&event);
	(void)test_step();
	event.type=WINDOW_EVENT_TOUCH_UP;
	mock_queue_event(&event);
	(void)test_step();
	check(app->search_match_first.line!=match&&!app->selecting,
		"a tap on previous navigates search and releases its contact");
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_ACCESSIBILITY_ACTION,
		.accessibility={
			.node_id=TERMINAL_ACCESSIBILITY_SEARCH_NEXT_ID,
			.action=WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,
		},
	};
	match=app->search_match_first.line;
	check(terminal_app_handle_event(app,&event)==1&&
		app->search_match_first.line!=match,
		"accessibility activation follows the same next-match path");
	test_center(ui.search_buttons[2],&x,&y);
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_DOWN,
		.window_id=42,
		.input={.local_x=x,.local_y=y,.slot=10},
	};
	mock_queue_event(&event);
	(void)test_step();
	event.type=WINDOW_EVENT_TOUCH_UP;
	mock_queue_event(&event);
	(void)test_step();
	(void)test_step();
	check(!app->search_active&&lv_obj_has_flag(ui.search,LV_OBJ_FLAG_HIDDEN)&&terminal_ui_close(&ui)==0,
		"a tap on close hides search and the terminal releases all search state");
}

static void test_title_protocol(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	(void)gui_i18n_set_locale("en");
	mock_reset();
	mock.window.caps.features|=WINDOW_FEATURE_TITLE;
	check(test_open(&config)&&mock.titles==1&&!strcmp(mock.window.title,"Terminal"),
		"title-capable windows receive the initial title");
	check(terminal_app_feed_output(
		&ui.app,"\033]2;Build shell\033\\",sizeof("\033]2;Build shell\033\\")-1
	)==0&&mock.titles==2&&!strcmp(mock.window.title,"Build shell")&&
		!strcmp(ui.app.title,"Build shell")&&!ui.app.title_is_default,
		"OSC titles propagate through the window title call");
	check(terminal_ui_close(&ui)==0,"title-capable terminal tears down cleanly");
	mock_reset();
	check(test_init(&app,&config)==0&&terminal_app_resize_screen(&app,8,3)==0&&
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
	check(test_init(&app,&config)==0&&terminal_app_resize_screen(&app,10,4)==0,
		"terminal input-protocol fixture initializes");
	app.pty_fd=MOCK_PTY_FD;
	line_height=app.cell_height;
	app.terminal_frame=(gui_rect){0,0,(uint32_t)(10*app.cell_width),4*line_height};
	check(terminal_app_feed_output(&app,"\033[?9h",sizeof("\033[?9h")-1)==0,
		"X10 mouse tracking enables");
	event=mock_pointer_event(
		WINDOW_EVENT_POINTER_BUTTON,2*app.cell_width+1,line_height+1,BTN_LEFT,1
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
		WINDOW_EVENT_POINTER_BUTTON,2*app.cell_width+1,line_height+1,BTN_RIGHT,1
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
		WINDOW_EVENT_POINTER_AXIS,2*app.cell_width+1,line_height+1,REL_WHEEL,1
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
	event.input.source_kind=WINDOW_INPUT_SOURCE_TOUCHPAD;
	event.input.input_value=GUI_SCROLL_WHEEL_HI_RES_UNITS;
	check(terminal_app_handle_event(&app,&event)==0&&
		app.input_length==sizeof("\033[<64;3;2M")-1&&
		!memcmp(app.input_buffer,"\033[<64;3;2M",sizeof("\033[<64;3;2M")-1),
		"touchpad fingers moving down report scroll up without another inversion");
	terminal_test_clear_input(&app);
	event.input.input_value=-GUI_SCROLL_WHEEL_HI_RES_UNITS;
	check(terminal_app_handle_event(&app,&event)==0&&
		app.input_length==sizeof("\033[<65;3;2M")-1&&
		!memcmp(app.input_buffer,"\033[<65;3;2M",sizeof("\033[<65;3;2M")-1),
		"touchpad fingers moving up report scroll down without another inversion");
	terminal_test_clear_input(&app);
	check(terminal_app_feed_output(&app,"\033[?1002h",sizeof("\033[?1002h")-1)==0,
		"drag mouse tracking enables");
	event=mock_pointer_event(
		WINDOW_EVENT_POINTER_MOTION,3*app.cell_width+1,2*line_height+1,REL_X,1
	);
	check(terminal_app_handle_event(&app,&event)==0&&!app.input_length,
		"drag tracking filters motion while no button is pressed");
	event=mock_pointer_event(
		WINDOW_EVENT_POINTER_BUTTON,2*app.cell_width+1,line_height+1,BTN_LEFT,1
	);
	check(terminal_app_handle_event(&app,&event)==0,"drag fixture presses the primary button");
	event=mock_pointer_event(
		WINDOW_EVENT_POINTER_MOTION,3*app.cell_width+1,2*line_height+1,REL_X,1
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
	check(terminal_app_handle_event(&app,&event)==0&&!app.selecting&&app.touch[0].slot==7,
		"touch down captures a contact without starting selection");
	event.input.slot=8;
	check(terminal_app_handle_event(&app,&event)==0&&app.touch_multi&&!app.selection_valid,
		"a second contact enters scrolling without selection");
	event.type=WINDOW_EVENT_TOUCH_CANCEL;
	check(terminal_app_handle_event(&app,&event)==0&&app.touch[0].down&&!app.touch[1].down,
		"touch cancellation releases only its own contact");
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
	terminal_app*app=&ui.app;
	int64_t x,y;
	mock_reset();
	mock.window.caps.features|=WINDOW_FEATURE_CLIPBOARD;
	check(test_open(&config),"system clipboard fixture opens a clipboard-capable window");
	x=app->terminal_frame.x,y=app->terminal_frame.y;
	check(terminal_app_feed_output(app,"copy",4)==0&&
		terminal_app_selection_begin(app,x+1,y+1,0,false)==0&&
		terminal_app_selection_end(
			app,x+3*(int64_t)app->cell_width+1,y+1,0,false
		)==0&&mock.clipboard_sets==1&&mock.clipboard_length==4&&
		!memcmp(mock.clipboard,"copy",4)&&app->clipboard_generation==2,
		"selection copy publishes UTF-8 text and records its generation");
	memcpy(mock.clipboard,"remote",6);
	mock.clipboard_length=6,mock.clipboard_owned=true,mock.clipboard_generation++;
	terminal_test_clear_input(app);
	check(terminal_app_key(app,KEY_LEFTCTRL,1)==0&&
		terminal_app_key(app,KEY_LEFTSHIFT,1)==0&&terminal_app_key(app,KEY_V,1)==0&&
		app->input_length==6&&!memcmp(app->input_buffer,"remote",6)&&
		app->clipboard_generation==3,
		"paste prefers the current system selection over the local snapshot");
	terminal_app_keyboard_reset(app),terminal_test_clear_input(app);
	mock.clipboard_stale_read=true;
	check(terminal_app_paste(app)==0&&app->input_length==6&&
		mock.clipboard_reads>=3,
		"paste retries a stale generation before using the refreshed selection");
	terminal_test_clear_input(app),mock.clipboard_error=EIO;
	check(terminal_app_paste(app)==0&&app->clipboard_failed&&!app->input_length&&
		test_step()==1&&!app->clipboard_failed,
		"a failed paste is reported instead of pasting a stale snapshot");
	mock.clipboard_error=EACCES;
	check(terminal_app_key(app,KEY_LEFTCTRL,1)==0&&
		terminal_app_key(app,KEY_LEFTSHIFT,1)==0&&terminal_app_key(app,KEY_V,1)==0&&
		app->clipboard_failed&&!app->input_length&&test_step()==1,
		"the terminal survives a paste the system clipboard refuses");
	terminal_app_keyboard_reset(app),terminal_test_clear_input(app);
	check(terminal_app_selection_begin(app,x+1,y+1,0,false)==0&&
		terminal_app_selection_end(app,x+3*(int64_t)app->cell_width+1,y+1,0,false)==0&&
		app->clipboard_failed&&app->clipboard_length==4&&
		!memcmp(app->clipboard,"copy",4)&&test_step()==1,
		"a refused copy keeps the local text and the terminal running");
	check(terminal_app_search_begin(app)==0&&terminal_app_key(app,KEY_LEFTCTRL,1)==0&&
		terminal_app_key(app,KEY_V,1)==0&&app->clipboard_failed&&!app->search_length&&
		test_step()==1,
		"the terminal survives a refused paste into its search");
	terminal_app_search_close(app);
	terminal_app_keyboard_reset(app),terminal_test_clear_input(app),mock.clipboard_error=0;
	mock.clipboard_owned=false,mock.clipboard_length=0,mock.clipboard_generation++;
	check(terminal_app_paste(app)==0&&!app->input_length&&!app->clipboard_length,
		"an explicitly empty system selection clears the local fallback");
	check(terminal_ui_close(&ui)==0,"system clipboard fixture releases its window");
}

static void test_forced_teardown(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	mock_reset();
	check(test_open(&config),"forced-teardown fixture starts a live shell");
	check(terminal_ui_close(&ui)==0&&mock.signal_count==3&&
		mock.signals[0]==SIGHUP&&mock.signals[1]==SIGTERM&&mock.signals[2]==SIGKILL&&
		mock.child_reaped&&mock.pty_closes==1&&mock.window.closes==1,
		"teardown signals the PTY process group, escalates, reaps, and closes deterministically");
}

static int test_touch(uint32_t type,uint32_t slot,int64_t x,int64_t y){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,.type=type,
		.input={.slot=slot,.local_x=x,.local_y=y},
	};
	return terminal_app_handle_event(&app,&event);
}

static void test_touch_scrollback(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	config.scrollback_rows=64;
	mock_reset();
	check(test_init(&app,&config)==0&&terminal_app_resize_screen(&app,16,6)==0,
		"touch fixture initializes");
	for(unsigned i=0;i<40;i++)check(terminal_app_feed_output(&app,"alpha beta\r\n",12)==0,
		"touch fixture retains scrollback");
	check(test_touch(WINDOW_EVENT_TOUCH_DOWN,1,9,9)==0&&!app.selection_valid&&
		test_touch(WINDOW_EVENT_TOUCH_MOTION,1,9,57)==0&&app.view_offset==3&&!app.selecting&&
		!app.selection_valid,"one finger drags content down into scrollback without selecting");
	size_t offset = app.view_offset;

	check(test_touch(WINDOW_EVENT_TOUCH_UP, 1, 9, 57) == 0 && app.velocity > 0 &&
	      terminal_app_touch_tick(&app, app.touch_tick + 15) == 0 &&
	      (app.view_offset > offset || app.scroll_pixels > 0),
	      "a released drag advances on a 15 ms vsync tick without skipping");
	offset = app.view_offset;
	check(terminal_app_touch_tick(&app, app.touch_tick + 32) == 0 &&
	      app.view_offset > offset,
	      "a released drag continues scrolling with inertia");
	terminal_app_input_lost(&app);
	offset = app.view_offset;
	check(test_touch(WINDOW_EVENT_TOUCH_DOWN, 1, 9, 9) == 0 &&
	      test_touch(WINDOW_EVENT_TOUCH_MOTION, 1, 9, 35) == 0 &&
	      app.view_offset == offset + 1 && app.scroll_pixels == 10 && app.dirty,
	      "one finger drag preserves sub-row pixel offset between rows");
	terminal_app_input_lost(&app);
	offset=app.view_offset;
	check(test_touch(WINDOW_EVENT_TOUCH_DOWN,1,9,9)==0&&
		test_touch(WINDOW_EVENT_TOUCH_DOWN,2,50,9)==0&&
		test_touch(WINDOW_EVENT_TOUCH_MOTION,1,9,41)==0&&
		test_touch(WINDOW_EVENT_TOUCH_MOTION,2,50,41)==0&&app.view_offset==offset+2&&
		!app.selection_valid,"two fingers moving down reveal older content in the same direction");
	check(test_touch(WINDOW_EVENT_TOUCH_MOTION,1,9,9)==0&&
		test_touch(WINDOW_EVENT_TOUCH_MOTION,2,50,9)==0&&app.view_offset==offset,
		"two fingers moving up return toward live output");
	terminal_app_input_lost(&app);
	struct window_event wheel=mock_pointer_event(WINDOW_EVENT_POINTER_AXIS,9,9,REL_WHEEL_HI_RES,60);
	wheel.input.source_kind=WINDOW_INPUT_SOURCE_TOUCHPAD;
	check(terminal_app_handle_event(&app,&wheel)==0&&app.view_offset==offset&&
		terminal_app_handle_event(&app,&wheel)==0&&app.view_offset==offset+3&&!app.selection_valid,
		"touchpad downward half-detents accumulate to move content down without selecting");
	wheel.input.input_value=-120;
	check(terminal_app_handle_event(&app,&wheel)==0&&app.view_offset==offset,
		"touchpad upward scroll returns toward live output");
	wheel.input.source_kind=WINDOW_INPUT_SOURCE_MOUSE;
	check(terminal_app_handle_event(&app,&wheel)==0&&app.view_offset==offset-3,
		"a physical mouse wheel scrolls down toward live output");
	wheel.input.input_code=REL_WHEEL,wheel.input.input_value=1;
	check(terminal_app_handle_event(&app,&wheel)==0&&app.view_offset==offset,
		"a physical mouse wheel scrolls up into history");
	check(test_touch(WINDOW_EVENT_TOUCH_DOWN,3,9,17)==0&&
		terminal_app_touch_tick(&app,app.touch_time+500)==0&&app.selection_valid&&
		app.selection_anchor.column==0&&app.selection_focus.column==4,
		"a stationary long press selects a word");
	check(test_touch(WINDOW_EVENT_TOUCH_UP,3,9,17)==0&&app.clipboard_length==5&&
		!memcmp(app.clipboard,"alpha",5),"long-press selection copies through the existing clipboard");
	check(test_touch(WINDOW_EVENT_TOUCH_DOWN,3,40,32)==0&&app.selecting&&
		test_touch(WINDOW_EVENT_TOUCH_MOTION,3,73,17)==0&&
		test_touch(WINDOW_EVENT_TOUCH_UP,3,73,17)==0&&app.clipboard_length==10&&
		!memcmp(app.clipboard,"alpha beta",10),"dragging the end handle extends the selected range");
	terminal_app_input_lost(&app);
	check(test_touch(WINDOW_EVENT_TOUCH_DOWN,4,9,17)==0&&test_touch(WINDOW_EVENT_TOUCH_UP,4,9,17)==0&&
		test_touch(WINDOW_EVENT_TOUCH_DOWN,4,9,17)==0&&app.selection_valid&&
		test_touch(WINDOW_EVENT_TOUCH_UP,4,9,17)==0&&app.clipboard_length==5,
		"double tap selects the entire word");
	terminal_app_input_lost(&app);
	check(test_touch(WINDOW_EVENT_TOUCH_DOWN,5,9,17)==0&&
		test_touch(WINDOW_EVENT_TOUCH_MOTION,5,9,50)==0&&
		terminal_app_touch_tick(&app,app.touch_time+1000)==0&&!app.selection_valid,
		"holding after a drag never changes scrolling into selection");
	check(test_touch(WINDOW_EVENT_TOUCH_CANCEL,5,9,50)==0&&!app.velocity&&!app.touch[0].down,
		"touch cancellation stops the gesture and inertia");
	check(terminal_app_destroy(&app)==0,"touch fixture releases its tsm screen");
}

static void test_vt_damage(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	const char output[]="\033[3;2H\033[1;4;38;5;196;48;2;10;20;30mX";
	gui_terminal view={0};
	mock_reset();
	check(test_init(&app,&config)==0&&terminal_app_resize_screen(&app,16,6)==0&&
		terminal_app_feed_output(&app,output,sizeof(output)-1)==0,
		"tsm accepts cursor movement and indexed and true-colour SGR");
	const gui_terminal_cell*cell=gui_terminal_cell_at(&app.screen,1,2);
	check(cell->code=='X'&&cell->foreground.red==255&&cell->foreground.green==0&&
		cell->background.red==10&&cell->background.green==20&&cell->background.blue==30&&
		(cell->attributes&GUI_TERMINAL_BOLD)&&(cell->attributes&GUI_TERMINAL_UNDERLINE),
		"tsm attributes reach the rendered cell without colour quantization");
	check(terminal_app_build_view(&app,&view)==0,"damage fixture draws its initial frame");
	memset(app.damage,0,app.screen.rows*sizeof(*app.damage));
	check(terminal_app_feed_output(&app,"Y",1)==0&&app.damage[2]&&!app.damage[0]&&!app.damage[1]&&
		!app.damage[3]&&!app.damage[4]&&!app.damage[5],"one changed row leaves other rows undamaged");
	check(terminal_app_feed_output(&app,"\033[?25l",6)==0&&!app.screen.cursor_visible&&
		terminal_app_feed_output(&app,"\033[2J\033[H",7)==0&&
		gui_terminal_cell_at(&app.screen,1,2)->code==' '&&app.screen.cursor_column==0&&
		app.screen.cursor_row==0,"erase and hidden cursor state come from tsm");
	check(terminal_app_feed_output(&app,"\033[0mMAIN\033[?1049hALT\033[?1049l",
		sizeof("\033[0mMAIN\033[?1049hALT\033[?1049l")-1)==0&&
		gui_terminal_cell_at(&app.screen,0,0)->code=='M'&&!app.screen.alternate_active,
		"alternate screen output preserves the primary buffer");
	check(terminal_app_feed_output(&app,"\033[4;1H\xf0\x9f",8)==0&&
		terminal_app_feed_output(&app,"\x98\x80",2)==0&&
		gui_terminal_cell_at(&app.screen,0,3)->code==0x1f600&&
		gui_terminal_cell_at(&app.screen,1,3)->continuation,
		"split UTF-8 above the BMP retains a wide glyph");
	app.window_alive=true;
	check(terminal_accessibility_build(&app)==0&&strstr(app.accessibility_text,"MAIN")&&
		app.accessibility_text_length<TERMINAL_ACCESSIBILITY_TEXT_MAX,
		"accessibility includes other visible rows");
	char long_line[600];
	memset(long_line,'x',sizeof(long_line));
	check(terminal_app_resize_screen(&app,1024,2)==0&&
		terminal_app_feed_output(&app,"\033[H",3)==0&&
		terminal_app_feed_output(&app,long_line,sizeof(long_line))==0&&
		terminal_accessibility_build(&app)==0&&app.accessibility_text_length>sizeof(long_line),
		"assistive clients receive long lines without the old 511 byte truncation");
	app.window_alive=false;
	check(terminal_app_destroy(&app)==0,"VT damage fixture releases its resources");
}

static void test_cursor_scrollback(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	gui_terminal view={0};
	mock_reset();
	check(test_init(&app,&config)==0&&terminal_app_resize_screen(&app,8,3)==0&&
		terminal_app_feed_output(&app,"a\r\nb\r\nc\r\nd\r\ne\r\nf",16)==0,
		"cursor fixture creates live rows and history");
	check(terminal_app_scroll(&app,1)==0&&terminal_app_build_view(&app,&view)==0,
		"cursor fixture draws shallow scrollback");
	for(size_t y=0;y<view.rows;y++)
		check(!(gui_terminal_cell_at(&view,app.screen.cursor_column,y)->attributes&GUI_TERMINAL_INVERSE),
			"scrollback cells do not retain the live cursor inversion");
	check(terminal_app_scroll(&app,100)==0&&terminal_app_build_view(&app,&view)==0,
		"cursor fixture draws deep scrollback");
	for(size_t y=0;y<view.rows;y++)
		check(!(gui_terminal_cell_at(&view,app.screen.cursor_column,y)->attributes&GUI_TERMINAL_INVERSE),
			"history rows never receive a cursor overlay");
	app.window_alive=true;
	check(terminal_accessibility_build(&app)==0&&app.accessibility_text[0]=='a',
		"accessibility follows the displayed scrollback viewport");
	app.window_alive=false;
	check(terminal_app_destroy(&app)==0,"cursor fixture releases its resources");
}

static void test_serial(void){
	static char*arguments[]={"/bin/sh",NULL};
	terminal_config config=mock_config(arguments);
	check(terminal_serial_port_valid("/dev/ttyS0")&&
		terminal_serial_port_valid("/dev/ttyUSB0")&&
		!terminal_serial_port_valid(NULL)&&!terminal_serial_port_valid("ttyS0")&&
		!terminal_serial_port_valid("/dev/")&&!terminal_serial_port_valid("/dev/."),
		"serial device names must be real paths under /dev");
	check(terminal_serial_baud_valid(50)&&terminal_serial_baud_valid(115200)&&
		terminal_serial_baud_valid(4000000)&&!terminal_serial_baud_valid(0)&&
		!terminal_serial_baud_valid(12345),"serial baud rates come from the supported table");
	terminal_serial_settings settings;
	terminal_serial_settings_init(&settings);
	check(settings.save_status&&settings.speed==TERMINAL_SERIAL_BAUD_DEFAULT&&
		!strcmp(settings.port,TERMINAL_SERIAL_PORT_DEFAULT),
		"serial settings start with the documented defaults");
	config.serial_port="/dev/ttyS0",config.serial_speed=9600;
	mock_reset();
	check(test_init(&app,&config)==0&&terminal_app_resize_screen(&app,16,4)==0&&
		terminal_app_start(&app,16,4)==0&&mock.serial_opens==1&&
		!strcmp(mock.serial_path,"/dev/ttyS0")&&mock.serial_baud==9600&&
		app.serial_mode&&app.running&&!app.child_running,
		"a serial configuration opens the port without spawning a child");
	mock_queue_output("serial hello",12);
	gui_terminal serial_view={0};
	check(terminal_app_service_pty(&app,POLLIN)==0&&
		terminal_app_build_view(&app,&serial_view)==0&&
		gui_terminal_cell_at(&serial_view,0,0)->code=='s',
		"serial input reaches the terminal view");
	mock.pty_hup=true;
	check(terminal_app_service_pty(&app,POLLHUP)==0&&!app.running,
		"a disconnected serial port ends the terminal session");
	check(terminal_app_destroy(&app)==0&&mock.pty_closes==1,
		"a serial session closes its descriptor once");
}

int main(void){
	test_wm_show_policy();
	test_serial();
	test_output_indices();
	test_scrollback_and_selection();
	test_scrollback_search();
	test_wide_selection_and_resize();
	test_passing_shrink();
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
	test_paused_ui_lifecycle();
	test_input_method_lifecycle();
	test_search_interactions();
	test_title_protocol();
	test_input_protocols();
	test_system_clipboard();
	test_forced_teardown();
	test_touch_scrollback();
	test_vt_damage();
	test_cursor_scrollback();
	if(failures){
		printf("Terminal selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("Terminal selftest: all checks passed\n");
	return 0;
}
