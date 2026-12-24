/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<pkgd/pkgd.h>
#include"window.h"
#include<aux-log.h>
#include<dlfcn.h>
#include<gui/app-principal.h>
#include<gui/apphost-native.h>
#include<gui/css.h>
#include<gui/i18n.h>
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-script-ui.h>
#include<errno.h>
#include<fcntl.h>
#include<libintl.h>
#include<limits.h>
#include<linux/input-event-codes.h>
#include<poll.h>
#include<pthread.h>
#include<sys/epoll.h>
#include<sys/eventfd.h>
#include<mxml.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/socket.h>
#include<sys/stat.h>
#include<sys/timerfd.h>
#include<time.h>
#include<unistd.h>
#include<script/script.h>
#include<zip.h>

#define APPHOST_XML_MAX AUX_LV_XML_SOURCE_MAX
#define APPHOST_CSS_MAX (512U*1024U)
#define APPHOST_SCRIPT_MAX (256U*1024U)
#define APPHOST_MANIFEST_MAX (1024U*1024U)
#define APPHOST_SCRIPT_NAME_MAX 128U
/* The host's own group is the other one. */
#define APPHOST_NATIVE_API_GROUPS_MAX (SCRIPT_API_GROUPS_MAX - 1U)
#define APPHOST_NATIVE_WIDGETS_MAX 32U
#define APPHOST_IMPORTED_SCRIPTS_MAX 64U
#define APPHOST_FD_WATCH_MAX 32U
#define APPHOST_FD_WATCH_EVENTS (EPOLLIN | EPOLLPRI | EPOLLOUT | EPOLLERR | EPOLLHUP | \
	EPOLLRDNORM | EPOLLRDBAND | EPOLLWRNORM | EPOLLWRBAND | EPOLLRDHUP)
#define APPHOST_WORK_MAX 16U
#define APPHOST_WORK_STOP_MS 5000
#define APPHOST_WORK_RESULT_MAX (256U*1024U)
#define APPHOST_NATIVE_CALLBACK_MAX 64U
#define APPHOST_APP_EVENT_MAX 7U
/* The window manager waits 250 ms for the answer to a gesture. */
#define APPHOST_BACK_MS 200
#define APPHOST_TOUCH_WATCH_MAX 8U
#define APPHOST_IMAGE_MAX (8U*1024U*1024U)
#define APPHOST_CATALOG_MAX (1024U*1024U)
#define APPHOST_CATALOGS_MAX 64U
/* The connection pkgd hands over launch arguments on, the first with the launch itself. */
#define APPHOST_ARGS_FD 5
/* Turns the hidden event gets at once, enough for a save that takes a few steps. */
#define APPHOST_HIDDEN_TURNS 16U
/* In the loop, next to 0 for wake_fd and the ids of the watches. */
#define APPHOST_LOOP_ARGS UINT64_MAX
#define APPHOST_LOOP_TIMER (UINT64_MAX-1U)
#define APPHOST_LOOP_EVENTS (APPHOST_FD_WATCH_MAX+3U)

typedef struct apphost_native_mod {
	void *handle;
	aux_app_native_fini_fn fini;
	void *opaque;
} apphost_native_mod;

typedef struct apphost_native_stop {
	aux_app_native_stop_fn stop;
	void *opaque;
} apphost_native_stop;

typedef struct apphost_touch_watch {
	uint64_t id;
	aux_app_native_touch_fn touch;
	void *opaque;
	/* A window watch: all input, not the touches alone. */
	bool window;
	/* The keys whose press it was given and not yet the release. */
	uint8_t keys[(KEY_MAX+8U)/8U];
} apphost_touch_watch;

typedef struct apphost_script{
	char*source;
	size_t length;
	char name[APPHOST_SCRIPT_NAME_MAX];
	char path[PKGD_PATH_MAX];
	/* Run by the current engine; only imported scripts use it. */
	bool evaluated;
}apphost_script;

enum apphost_watch_state {
	/* The loop reports it, once. */
	WATCH_ARMED,
	/* Reported; armed again after its callback ran. */
	WATCH_FIRED,
	/* Nothing listens yet; armed again once something does. */
	WATCH_BLOCKED,
	/* Hung up with nothing left to read. */
	WATCH_ENDED,
};

typedef struct apphost_fd_watch {
	bool used;
	enum apphost_watch_state state;
	uint64_t id;
	int fd;
	uint32_t events;
	char callback[APPHOST_NATIVE_CALLBACK_MAX];
	void *opaque;
} apphost_fd_watch;

typedef struct apphost_runtime apphost_runtime;

typedef struct apphost_work {
	bool used;
	bool done;
	uint64_t id;
	pthread_t thread;
	aux_app_native_work_fn work;
	apphost_runtime *runtime;
	void *opaque;
	char callback[APPHOST_NATIVE_CALLBACK_MAX];
	int error;
	char *result;
	size_t result_length;
} apphost_work;

struct apphost_runtime{
	zip_t *archive;
	char*xml;
	size_t xml_length;
	char*css;
	size_t css_length;
	char*script_source;
	size_t script_length;
	char script_name[PKGD_PATH_MAX];
	apphost_script*scripts;
	size_t script_count;
	apphost_script imported[APPHOST_IMPORTED_SCRIPTS_MAX];
	size_t import_count;
	pkgd_manifest manifest;
	pkgd_activity activity;
	aux_lv_script_ui*ui;
	lv_obj_t *screen;
	struct pkgd_app*app;
	const script_engine *script_eng;
	script engine;
	aux_app_native_host native_host;
	apphost_native_mod native_mods[PKGD_NATIVE_LIB_MAX];
	size_t native_mod_count;
	apphost_native_stop native_stops[PKGD_NATIVE_LIB_MAX];
	size_t native_stop_count;
	script_api_group native_apis[APPHOST_NATIVE_API_GROUPS_MAX];
	size_t native_api_count;
	char native_widgets[APPHOST_NATIVE_WIDGETS_MAX][AUX_LV_XML_NAME_MAX];
	size_t native_widget_count;
	char allowed[1024];
	bool network, failed, first_present, input_seen, close_logged;
	/* The window lost the keyboard focus and has not had it back. */
	bool blurred;
	bool system_mode;
	apphost_fd_watch watches[APPHOST_FD_WATCH_MAX];
	uint64_t next_watch_id;
	apphost_work works[APPHOST_WORK_MAX];
	uint64_t next_work_id;
	apphost_touch_watch touches[APPHOST_TOUCH_WATCH_MAX];
	uint64_t next_touch_id;
	pthread_mutex_t work_lock;
	/* The window waits on loop_fd, which holds the watches and wake_fd. */
	bool loop_ready;
	int loop_fd,wake_fd;
	/* Set to timer_due, when the script next has something to do; -1 for never. */
	int timer_fd;
	int64_t timer_due;
	int args_fd;
	bool ticking;
	/* The script was asked about closing, and is not told again. */
	bool close_asked;
	/* Work did not stop, so its library and this process stay until exit. */
	bool abandoned;
	ipcbus_value *args;
	script_callback *app_callbacks[APPHOST_APP_EVENT_MAX];
	pthread_t ui_thread;
	bool ui_thread_set;
};

static void apphost_report_close(apphost_runtime*runtime);
static int apphost_load_script_bundle(zip_t*archive,apphost_script*script);
static int apphost_tick(void *opaque);
static void apphost_wake(void *opaque);

enum apphost_app_event {
	APP_EVENT_NEWARGS,
	APP_EVENT_VISIBLE,
	APP_EVENT_HIDDEN,
	APP_EVENT_FOCUS,
	APP_EVENT_BLUR,
	APP_EVENT_CLOSE,
	APP_EVENT_BACK,
	APP_EVENT_COUNT,
};

static int apphost_queue_app_event(
	apphost_runtime*runtime,enum apphost_app_event event,ipcbus_value*payload
);

static void apphost_event_log(
	const apphost_runtime*runtime,const char*event,const char*detail
){
	if(!runtime||!event)return;
	(void)aux_log(AUX_LOG_DEBUG,"apphost","activity=%s event=%s%s%s",
		runtime->manifest.id,event,detail?" ":"",detail?:"");
}

/* The window may be stopped, or gone, by the next turn, so what saves on hidden runs now. */
static void apphost_hidden(apphost_runtime *runtime)
{
	if (runtime->ticking || runtime->failed)
		return;
	for (unsigned int i = 0; i < APPHOST_HIDDEN_TURNS && runtime->ui &&
	     aux_lv_script_ui_pending(runtime->ui); i++)
		if (apphost_tick(runtime) < 0) {
			runtime->failed = true;
			return;
		}
}

static void apphost_activity(uint32_t state, void *opaque)
{
	apphost_runtime *runtime = opaque;
	ipcbus_value *payload;
	if (!runtime)
		return;
	payload = ipcbus_value_map();
	if (!payload || script_tree_set(payload, "state",
		ipcbus_value_int(state)) < 0) {
		script_tree_free(payload);
		return;
	}
	if (state == WINDOW_ACTIVITY_STARTED || state == WINDOW_ACTIVITY_RESUMED)
		(void)apphost_queue_app_event(runtime, APP_EVENT_VISIBLE, payload);
	else if (state == WINDOW_ACTIVITY_PAUSED || state == WINDOW_ACTIVITY_STOPPED) {
		(void)apphost_queue_app_event(runtime, APP_EVENT_HIDDEN, payload);
		if (runtime->app_callbacks[APP_EVENT_HIDDEN])
			apphost_hidden(runtime);
	} else
		script_tree_free(payload);
}

static void apphost_present(uint64_t frame,void*opaque){
	apphost_runtime*runtime=opaque;
	char detail[48];
	if(!runtime||runtime->first_present)return;
	runtime->first_present=true;
	snprintf(detail,sizeof(detail),"frame=%llu",(unsigned long long)frame);
	apphost_event_log(runtime,"first-present",detail);
}

static void apphost_report_close(apphost_runtime*runtime){
	if(!runtime||runtime->close_logged)return;
	runtime->close_logged=true;
	apphost_event_log(runtime,"close",runtime->input_seen?
		"source=script-input":"source=script");
}

static bool apphost_touch_event(uint32_t type){
	return type==WINDOW_EVENT_TOUCH_DOWN||type==WINDOW_EVENT_TOUCH_MOTION||
		type==WINDOW_EVENT_TOUCH_UP||type==WINDOW_EVENT_TOUCH_CANCEL;
}

static bool apphost_input_event(uint32_t type){
	switch(type){
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
	case WINDOW_EVENT_KEYBOARD_KEY:
	case WINDOW_EVENT_KEYBOARD_RESET:
	case WINDOW_EVENT_POINTER_ENTER:
	case WINDOW_EVENT_POINTER_LEAVE:
	case WINDOW_EVENT_POINTER_MOTION:
	case WINDOW_EVENT_POINTER_BUTTON:
	case WINDOW_EVENT_POINTER_AXIS:
	case WINDOW_EVENT_POINTER_CANCEL:
		return true;
	default:return apphost_touch_event(type)||WINDOW_EVENT_IS_STYLUS(type);
	}
}

/* What ends a press or a hover; one kept from a library would leave it stuck. */
static bool apphost_input_ends(const struct window_event*event){
	switch(event->type){
	case WINDOW_EVENT_POINTER_LEAVE:
	case WINDOW_EVENT_POINTER_CANCEL:
	case WINDOW_EVENT_TOUCH_UP:
	case WINDOW_EVENT_TOUCH_CANCEL:
	case WINDOW_EVENT_STYLUS_UP:
	case WINDOW_EVENT_STYLUS_CANCEL:return true;
	case WINDOW_EVENT_POINTER_BUTTON:return !event->input.input_value;
	default:return false;
	}
}

static bool apphost_keyboard_state(uint32_t type){
	return type==WINDOW_EVENT_KEYBOARD_FOCUS_IN||type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT||
		type==WINDOW_EVENT_KEYBOARD_RESET;
}

static bool apphost_password_focused(lv_group_t*group){
	lv_obj_t*focused=group?lv_group_get_focused(group):NULL;
	return focused&&lv_obj_check_type(focused,&lv_textarea_class)&&
		lv_textarea_get_password_mode(focused);
}

/* Keys that no library may see: without the focus, for a dialog, or typed into a password. */
static bool apphost_key_private(const apphost_runtime*runtime){
	if(runtime->blurred||aux_lv_script_ui_modal(runtime->ui)||apphost_password_focused(lv_group_get_default()))return true;
	/* A library may have given the keyboard a group of its own. */
	for(lv_indev_t*indev=lv_indev_get_next(NULL);indev;indev=lv_indev_get_next(indev))
		if(apphost_password_focused(lv_indev_get_group(indev)))return true;
	return false;
}

/* The release follows its press to the watch, whatever came in between, and none else does. */
static bool apphost_watch_key(
	const apphost_runtime*runtime,apphost_touch_watch*watch,
	const struct window_event*event,bool consumed
){
	uint32_t code=event->input.input_code;
	uint8_t bit=(uint8_t)(1U<<(code&7U));
	bool held;
	if(event->input.input_type!=EV_KEY||code>KEY_MAX)return false;
	held=(watch->keys[code/8U]&bit)!=0;
	if(!event->input.input_value){
		watch->keys[code/8U]&=(uint8_t)~bit;
		return held;
	}
	if(consumed||apphost_key_private(runtime)||(event->input.input_value!=1&&!held))return false;
	watch->keys[code/8U]|=bit;
	return true;
}

/* Watches made by a callback see the next event, not this one. */
static bool apphost_watch_event(
	apphost_runtime*runtime,const struct window_event*event,bool consumed
){
	const struct window_event lost={
		.version=event->version,.type=WINDOW_EVENT_KEYBOARD_RESET,
		.flags=WINDOW_EVENT_OVERFLOW,.window_id=event->window_id,
	};
	uint64_t last=runtime->next_touch_id;
	bool touch=apphost_touch_event(event->type),input=apphost_input_event(event->type);
	bool state=apphost_keyboard_state(event->type),ends=apphost_input_ends(event);
	for(size_t i=0;i<APPHOST_TOUCH_WATCH_MAX;i++){
		apphost_touch_watch*watch=&runtime->touches[i];
		uint64_t id=watch->id;
		if(!id||id>last)continue;
		if(!watch->window){
			if(touch&&watch->touch(event,watch->opaque))consumed=true;
			continue;
		}
		/* The event that says so may be none the watch is given. */
		if((event->flags&WINDOW_EVENT_OVERFLOW)&&event->type!=WINDOW_EVENT_KEYBOARD_RESET){
			memset(watch->keys,0,sizeof(watch->keys));
			(void)watch->touch(&lost,watch->opaque);
			if(watch->id!=id)continue;
		}
		if(!input)continue;
		if(event->type==WINDOW_EVENT_KEYBOARD_KEY){
			if(!apphost_watch_key(runtime,watch,event,consumed))continue;
		}else if(consumed&&!state&&!ends)continue;
		if(event->type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT||event->type==WINDOW_EVENT_KEYBOARD_RESET)
			memset(watch->keys,0,sizeof(watch->keys));
		/* The widgets need the state of the keyboard too. */
		if(watch->touch(event,watch->opaque)&&!state)consumed=true;
	}
	return consumed;
}

static int apphost_event(const struct window_event*event,void*opaque){
	apphost_runtime*runtime=opaque;
	ipcbus_value *payload;
	bool consumed;
	if(!runtime||!event)return 0;
	if (event->type == WINDOW_EVENT_KEYBOARD_FOCUS_IN ||
	    event->type == WINDOW_EVENT_KEYBOARD_FOCUS_OUT) {
		runtime->blurred = event->type == WINDOW_EVENT_KEYBOARD_FOCUS_OUT;
		payload = ipcbus_value_map();
		if (payload && script_tree_set(payload, "focused",
			ipcbus_value_bool(event->type == WINDOW_EVENT_KEYBOARD_FOCUS_IN)) == 0)
			(void)apphost_queue_app_event(runtime,
				event->type == WINDOW_EVENT_KEYBOARD_FOCUS_IN ?
				APP_EVENT_FOCUS : APP_EVENT_BLUR, payload);
		else
			script_tree_free(payload);
	} else if (event->type == WINDOW_EVENT_ACTIVITY || (event->flags & WINDOW_EVENT_OVERFLOW)) {
		/* A focus event may have been dropped; keys come to the focused window only. */
		runtime->blurred = false;
	}
	if (event->type == WINDOW_EVENT_KEYBOARD_FOCUS_OUT ||
	    event->type == WINDOW_EVENT_KEYBOARD_RESET)
		aux_lv_script_ui_keys_reset(runtime->ui);
	if(!runtime->input_seen&&event->type==WINDOW_EVENT_KEYBOARD_KEY&&
		event->input.input_type==EV_KEY&&event->input.input_code==KEY_ENTER&&
		event->input.input_value==1){
		runtime->input_seen=true;
		apphost_event_log(runtime,"input-enter",NULL);
	}
	consumed = aux_lv_script_ui_input(runtime->ui, event);
	consumed = apphost_watch_event(runtime, event, consumed);
	return consumed ? AUX_LV_APP_EVENT_CONSUMED : AUX_LV_APP_EVENT_NONE;
}

/* Only a handler that answers true in time has a step back of its own. */
static bool apphost_back_request(apphost_runtime *runtime)
{
	script_callback *callback = runtime->app_callbacks[APP_EVENT_BACK];
	ipcbus_value *payload, *answer = NULL;
	bool handled = false;
	if (runtime->failed || !callback || !(payload = ipcbus_value_map()))
		return false;
	script_callback_ref(callback);
	if (script_callback_invoke_timed(&runtime->engine, callback, payload, &answer,
					 APPHOST_BACK_MS) < 0 ||
	    !answer || !ipcbus_value_as_bool(answer, &handled))
		handled = false;
	script_callback_unref(callback);
	script_tree_free(payload);
	script_tree_free(answer);
	apphost_wake(runtime);
	return handled || aux_lv_script_ui_closed(runtime->ui);
}

static enum aux_lv_app_back_result apphost_back(void *opaque)
{
	apphost_runtime *runtime = opaque;
	if (!runtime->ui || aux_lv_script_ui_closed(runtime->ui) ||
	    (!aux_lv_script_ui_back(runtime->ui) && !apphost_back_request(runtime)))
		return AUX_LV_APP_BACK_UNHANDLED;
	aux_lv_app_request_redraw();
	return AUX_LV_APP_BACK_HANDLED;
}

/* Only a handler that answers false keeps the window; one that fails cannot. */
static bool apphost_close_request(void *opaque)
{
	apphost_runtime *runtime = opaque;
	script_callback *callback;
	ipcbus_value *payload, *answer = NULL;
	bool close = true;
	/* What the user did before closing counts, as the edit that makes a file unsaved. */
	for (unsigned int i = 0; i < APPHOST_HIDDEN_TURNS && !runtime->failed && runtime->ui &&
	     aux_lv_script_ui_pending(runtime->ui); i++)
		if (apphost_tick(runtime) < 0)
			return true;
	if (runtime->failed || !runtime->ui || aux_lv_script_ui_closed(runtime->ui) ||
	    !(callback = runtime->app_callbacks[APP_EVENT_CLOSE]))
		return true;
	if (!(payload = ipcbus_value_map()))
		return true;
	script_callback_ref(callback);
	if (script_callback_invoke_result(callback, payload, &answer) < 0 || !answer ||
	    !ipcbus_value_as_bool(answer, &close))
		close = true;
	script_callback_unref(callback);
	script_tree_free(payload);
	script_tree_free(answer);
	if (aux_lv_script_ui_closed(runtime->ui))
		close = true;
	runtime->close_asked = close;
	apphost_wake(runtime);
	return close;
}

static bool utf8_valid(const char*text,size_t length){
	for(size_t at=0;at<length;){
		unsigned char c=(unsigned char)text[at++];
		uint32_t code;size_t need;
		if(!c) return false;
		if(c<0x80)continue;
		if(c>=0xc2&&c<=0xdf){code=c&0x1fU;need=1;}
		else if(c>=0xe0&&c<=0xef){code=c&0x0fU;need=2;}
		else if(c>=0xf0&&c<=0xf4){code=c&0x07U;need=3;}
		else return false;
		if(at+need>length)return false;
		for(size_t i=0;i<need;i++){
			unsigned char next=(unsigned char)text[at++];
			if((next&0xc0U)!=0x80U)return false;
			code=(code<<6)|(next&0x3fU);
		}
		if((need==2&&code<0x800U)||(need==3&&code<0x10000U)||
		   (code>=0xd800U&&code<=0xdfffU)||code>0x10ffffU)return false;
	}
	return true;
}

static zip_t*open_bundle(int root){
	int fd,saved;
	struct stat st;
	size_t used=0,length;
	char*data=NULL;
	zip_t*archive=NULL;
	zip_source_t*source;
	fd=openat(root,"archive.zip",O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
	if(fd<0)return NULL;
	if(fstat(fd,&st)<0)goto out;
	if(!S_ISREG(st.st_mode)||st.st_uid!=0){errno=EACCES;goto out;}
	if(st.st_size<=0||(uint64_t)st.st_size>PKGD_ARCHIVE_MAX){
		errno=EINVAL;goto out;
	}
	length=(size_t)st.st_size;
	if(!(data=malloc(length)))goto out;
	while(used<length){
		ssize_t n=read(fd,data+used,length-used);
		if(n<0&&errno==EINTR)continue;
		if(n<0)goto out;
		if(n==0){errno=EIO;goto out;}
		used+=(size_t)n;
	}
	source=zip_source_buffer_create(data,length,1,NULL);
	if(!source){errno=ENOMEM;goto out;}
	data=NULL;
	archive=zip_open_from_source(source,ZIP_RDONLY,NULL);
	if(!archive){zip_source_free(source);errno=EINVAL;}
out:
	saved=errno;
	free(data);
	close(fd);
	errno=saved;
	return archive;
}

static int read_bundle_data(zip_t*archive,const char*path,size_t limit,char**data,size_t*length){
	zip_stat_t entry;
	zip_file_t*file;
	char*buffer;
	size_t used=0;
	if(!pkgd_path_valid(path)){errno=EINVAL;return -1;}
	if(zip_stat(archive,path+1,ZIP_FL_ENC_RAW,&entry)<0){errno=ENOENT;return -1;}
	if((entry.valid&(ZIP_STAT_SIZE|ZIP_STAT_INDEX))!=(ZIP_STAT_SIZE|ZIP_STAT_INDEX)){
		errno=EINVAL;return -1;
	}
	if(entry.size>limit){errno=EFBIG;return -1;}
	if(!(buffer=malloc((size_t)entry.size+1U)))return -1;
	file=zip_fopen_index(archive,entry.index,0);
	if(!file){free(buffer);errno=EIO;return -1;}
	while(used<(size_t)entry.size){
		zip_int64_t n=zip_fread(file,buffer+used,(size_t)entry.size-used);
		if(n<=0)break;
		used+=(size_t)n;
	}
	if(zip_fclose(file)!=0||used!=(size_t)entry.size){
		free(buffer);errno=EIO;return -1;
	}
	buffer[used]=0;*data=buffer;*length=used;return 0;
}

static int read_bundle(zip_t*archive,const char*path,size_t limit,char**data,size_t*length){
	if(read_bundle_data(archive,path,limit,data,length)<0)return -1;
	if(utf8_valid(*data,*length))return 0;
	free(*data);*data=NULL;errno=EINVAL;
	return -1;
}

static int apphost_read_file(
	void *opaque, const char *path, size_t limit, void **data, size_t *length
)
{
	apphost_runtime *runtime = opaque;
	char *text;
	if (!runtime->archive) {
		errno = ENOENT;
		return -1;
	}
	if (read_bundle_data(runtime->archive, path,
			     limit < APPHOST_IMAGE_MAX ? limit : APPHOST_IMAGE_MAX,
			     &text, length) < 0)
		return -1;
	*data = text;
	return 0;
}

static int css_preflight(const char*text,size_t length){
	aux_css_diag diag;aux_css_sheet*sheet=aux_css_parse(text,length,"<package.css>",&diag);
	if(!sheet)return -1;
	if(aux_css_warning_count(sheet)){
		aux_css_free(sheet);errno=EINVAL;return -1;
	}
	aux_css_free(sheet);return 0;
}

static void apphost_runtime_reset(apphost_runtime*runtime){
	if(!runtime)return;
	if(runtime->ui){
		aux_lv_script_ui_destroy(runtime->ui);runtime->ui=NULL;
	}
	if(runtime->engine.engine){
		for (size_t i = 0; i < APP_EVENT_COUNT; i++) {
			script_callback_unref(runtime->app_callbacks[i]);
			runtime->app_callbacks[i] = NULL;
		}
		script_shutdown(&runtime->engine);
		if (runtime->script_eng)
			runtime->script_eng->destroy(&runtime->engine);
	}
	runtime->engine=(script){.bus=-1};
	for (size_t i = 0; i < runtime->import_count; i++)
		runtime->imported[i].evaluated = false;
	runtime->first_present=false;
	runtime->input_seen=false;
	runtime->close_logged=false;
}

static int apphost_import_script(script *owner,const char *path,void *opaque)
{
	apphost_runtime *runtime = opaque;
	apphost_script *imported = NULL;
	if (!owner || !runtime || owner != &runtime->engine || !path ||
	    path[0] != '/' || strncmp(path, "/scripts/", 9) ||
	    !pkgd_path_valid(path)) {
		errno = EINVAL;
		return -1;
	}
	if (!strcmp(runtime->script_name, path))
		return 0;
	for (size_t i = 0; i < runtime->script_count; i++)
		if (!strcmp(runtime->scripts[i].path, path))
			return 0;
	for (size_t i = 0; i < runtime->import_count && !imported; i++)
		if (!strcmp(runtime->imported[i].path, path))
			imported = &runtime->imported[i];
	if (!imported) {
		if (!runtime->archive) {
			errno = ENOENT;
			return -1;
		}
		if (runtime->import_count >= APPHOST_IMPORTED_SCRIPTS_MAX) {
			errno = E2BIG;
			return -1;
		}
		imported = &runtime->imported[runtime->import_count];
		memset(imported, 0, sizeof(*imported));
		if (snprintf(imported->path, sizeof(imported->path), "%s", path) >=
		    (int)sizeof(imported->path) ||
		    snprintf(imported->name, sizeof(imported->name), "%s", path) >=
		    (int)sizeof(imported->name)) {
			errno = E2BIG;
			return -1;
		}
		if (apphost_load_script_bundle(runtime->archive, imported) < 0)
			return -1;
		runtime->import_count++;
	}
	if (imported->evaluated)
		return 0;
	/* Set first, so scripts that import each other end. */
	imported->evaluated = true;
	errno = 0;
	if (runtime->script_eng->eval(owner, imported->source, imported->length,
				     imported->name, false) < 0) {
		imported->evaluated = false;
		if (!errno)
			errno = EINVAL;
		return -1;
	}
	return 0;
}

static bool apphost_callback_name_valid(const char *name)
{
	if (!name || !name[0] || strlen(name) >= APPHOST_NATIVE_CALLBACK_MAX)
		return false;
	for (const unsigned char *at = (const unsigned char *)name; *at; at++)
		if (*at < 0x20 || *at == 0x7f)
			return false;
	return true;
}

static int apphost_app_event_index(const char *name)
{
	static const char *const names[APP_EVENT_COUNT] = {
		"newargs", "visible", "hidden", "focus", "blur", "close", "back",
	};
	for (int i = 0; i < APP_EVENT_COUNT; i++)
		if (!strcmp(name, names[i]))
			return i;
	return -1;
}

static int apphost_queue_app_event(
	apphost_runtime *runtime, enum apphost_app_event event,
	ipcbus_value *payload
)
{
	if (!runtime || event < 0 || event >= APP_EVENT_COUNT) {
		script_tree_free(payload);
		errno = EINVAL;
		return -1;
	}
	if (!runtime->ui || !runtime->app_callbacks[event]) {
		script_tree_free(payload);
		return 0;
	}
	return aux_lv_script_ui_queue_callback(runtime->ui,
		runtime->app_callbacks[event], "app", payload);
}

static int apphost_write_value(ipcbus_writer *writer, const ipcbus_value *value)
{
	bool boolean;
	int64_t integer;
	double number;
	size_t length;
	const void *data;
	if (!writer || !value) return ipcbus_write_null(writer);
	switch (ipcbus_value_type(value)) {
	case IPCBUS_TYPE_NULL: return ipcbus_write_null(writer);
	case IPCBUS_TYPE_BOOL:
		return ipcbus_value_as_bool(value, &boolean) ?
			ipcbus_write_bool(writer, boolean) : -1;
	case IPCBUS_TYPE_INTEGER:
		return ipcbus_value_as_int(value, &integer) ?
			ipcbus_write_int(writer, integer) : -1;
	case IPCBUS_TYPE_NUMBER:
		return ipcbus_value_as_number(value, &number) ?
			ipcbus_write_number(writer, number) : -1;
	case IPCBUS_TYPE_STRING:
		data = ipcbus_value_as_string(value, &length);
		return data ? ipcbus_write_stringn(writer, data, length) : -1;
	case IPCBUS_TYPE_BLOB:
		data = ipcbus_value_as_blob(value, &length);
		return data ? ipcbus_write_blob(writer, data, length) : -1;
	case IPCBUS_TYPE_ARRAY:
		if (ipcbus_write_array_begin(writer) < 0) return -1;
		for (size_t i = 0; i < ipcbus_value_count(value); i++)
			if (apphost_write_value(writer, ipcbus_value_at(value, i)) < 0)
				return -1;
		return ipcbus_write_array_end(writer);
	case IPCBUS_TYPE_MAP:
		if (ipcbus_write_map_begin(writer) < 0) return -1;
		for (size_t i = 0; i < ipcbus_value_count(value); i++) {
			if (ipcbus_write_key(writer, ipcbus_value_key_at(value, i)) < 0 ||
			    apphost_write_value(writer, ipcbus_value_at(value, i)) < 0)
				return -1;
		}
		return ipcbus_write_map_end(writer);
	default:
		errno = ENOTSUP;
		return -1;
	}
}

static int apphost_app_args(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	apphost_runtime *runtime = script_call_data(script);
	(void)args; (void)count;
	if (!runtime || !runtime->args) { errno = ENOENT; return -1; }
	result->value = script_tree_clone(runtime->args);
	return result->value ? 0 : -1;
}

static int apphost_app_on(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	apphost_runtime *runtime = script_call_data(script);
	const char *name;
	int event;
	(void)count; (void)result;
	if (!runtime || !(name = ipcbus_value_as_string(args[0].value, NULL)) ||
	    (event = apphost_app_event_index(name)) < 0 || !args[1].callback) {
		errno = EINVAL;
		return -1;
	}
	script_callback_ref(args[1].callback);
	script_callback_unref(runtime->app_callbacks[event]);
	runtime->app_callbacks[event] = args[1].callback;
	return 0;
}

static int apphost_app_launch(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	apphost_runtime *runtime = script_call_data(script);
	const char *target, *activity;
	char id[PKGD_ACTIVITY_ID_MAX];
	ipcbus_writer writer;
	ipcbus_result reply = {0};
	int bus, error = 0;
	(void)result;
	/* "package" for its launcher activity, or "package/activity". */
	if (!runtime || !(target = ipcbus_value_as_string(args[0].value, NULL)) ||
	    strcspn(target, "/") >= sizeof(id)) {
		errno = EINVAL;
		return -1;
	}
	strlcpy(id, target, strcspn(target, "/") + 1U);
	activity = target + strlen(id);
	if (!pkgd_identifier_valid(id) || (*activity && !pkgd_identifier_valid(++activity))) {
		errno = EINVAL;
		return -1;
	}
	if (!runtime->system_mode &&
	    !pkgd_apphost_has_permission(runtime->manifest.id,
					  "aux.permission.launch")) {
		errno = EPERM;
		return -1;
	}
	if (count > 1 && args[1].value &&
	    ipcbus_value_type(args[1].value) != IPCBUS_TYPE_NULL &&
	    !script_serializable(args[1].value, 0)) {
		errno = E2BIG;
		return -1;
	}
	bus = ipcbus_create();
	if (bus < 0) return -1;
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "id"); ipcbus_write_string(&writer, id);
	ipcbus_write_key(&writer, "activity"); ipcbus_write_string(&writer, activity);
	if (count > 1 && args[1].value &&
	    ipcbus_value_type(args[1].value) != IPCBUS_TYPE_NULL) {
		ipcbus_write_key(&writer, "args");
		if (apphost_write_value(&writer, args[1].value) < 0) {
			error = errno ? errno : EINVAL;
			goto done;
		}
	}
	ipcbus_write_map_end(&writer);
	if (ipcbus_call_method_writer(bus, PKGD_PATH, "Launch", &writer, &reply) < 0 ||
	    reply.status < 0)
		error = reply.status < 0 ? (int)-reply.status : (errno ? errno : EIO);
done:
	ipcbus_result_release(bus, &reply);
	ipcbus_writer_fini(&writer);
	ipcbus_destroy(bus);
	if (error) { errno = error; return -1; }
	return 0;
}

static const script_api apphost_apis[] = {
	{"app.args", "", 'v', apphost_app_args},
	{"app.on", "sc", '-', apphost_app_on},
	{"app.launch", "!sv?", '-', apphost_app_launch},
};

#if defined(AUXILIARYOS_APP_E2E_TEST)
#include"tests/e2e.h"
#endif

/*
 * Takes one set of launch arguments: 1 when there was one, 0 when there is
 * none yet, -1 when no more will come. They are another program's, so
 * nothing about them is trusted here.
 */
static int apphost_args_receive(apphost_runtime *runtime)
{
	const size_t size = PKGD_LAUNCH_ARGS_MESSAGE_MAX;
	void *data = malloc(size);
	ipcbus_value *args;
	ssize_t length;
	int result = 0;
	if (!data)
		return -1;
	do {
		length = recv(runtime->args_fd, data, size, MSG_DONTWAIT | MSG_TRUNC);
	} while (length < 0 && errno == EINTR);
	if (length <= 0) {
		result = length < 0 && errno == EAGAIN ? 0 : -1;
	} else if ((size_t)length > size || ipcbus_value_check(data, (size_t)length, NULL) < 0 ||
		   !(args = script_tree_import(ipcbus_view_root(data, (size_t)length, NULL)))) {
		apphost_event_log(runtime, "launch-args-dropped", NULL);
	} else {
		ipcbus_value_free(runtime->args);
		runtime->args = args;
		result = 1;
	}
	free(data);
	return result;
}

static void apphost_args_close(apphost_runtime *runtime)
{
	if (runtime->args_fd < 0)
		return;
	if (runtime->loop_ready)
		(void)epoll_ctl(runtime->loop_fd, EPOLL_CTL_DEL, runtime->args_fd, NULL);
	close(runtime->args_fd);
	runtime->args_fd = -1;
}

/* An older launcher passes no connection; what is there then is not ours. */
static void apphost_args_open(apphost_runtime *runtime)
{
	int type = 0;
	socklen_t length = sizeof(type);
	if (getsockopt(APPHOST_ARGS_FD, SOL_SOCKET, SO_TYPE, &type, &length) < 0 ||
	    type != SOCK_SEQPACKET || fcntl(APPHOST_ARGS_FD, F_SETFD, FD_CLOEXEC) < 0)
		return;
	runtime->args_fd = APPHOST_ARGS_FD;
	if (apphost_args_receive(runtime) < 0)
		apphost_args_close(runtime);
}

static void apphost_newargs(apphost_runtime *runtime)
{
	int received = apphost_args_receive(runtime);
	if (received < 0)
		apphost_args_close(runtime);
	else if (received)
		(void)apphost_queue_app_event(runtime, APP_EVENT_NEWARGS,
					      script_tree_clone(runtime->args));
}

/* Nothing else wakes an idle window for a timer of the script. */
static void apphost_timer_arm(apphost_runtime *runtime)
{
	int64_t due = script_next_due(&runtime->engine);
	struct itimerspec when = {0};
	if (due == runtime->timer_due)
		return;
	if (due >= 0) {
		when.it_value.tv_sec = due / 1000;
		when.it_value.tv_nsec = due % 1000 * 1000000;
		/* All zero would stop it. */
		if (!due)
			when.it_value.tv_nsec = 1;
	}
	if (timerfd_settime(runtime->timer_fd, TFD_TIMER_ABSTIME, &when, NULL) == 0)
		runtime->timer_due = due;
}

static int apphost_loop_init(apphost_runtime *runtime)
{
	struct epoll_event event = {.events = EPOLLIN};
	int saved;
	if (runtime->loop_ready)
		return 0;
	runtime->timer_fd = -1;
	runtime->timer_due = -1;
	runtime->loop_fd = epoll_create1(EPOLL_CLOEXEC);
	if (runtime->loop_fd < 0)
		return -1;
	runtime->wake_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	if (runtime->wake_fd < 0)
		goto fail;
	if (epoll_ctl(runtime->loop_fd, EPOLL_CTL_ADD, runtime->wake_fd, &event) < 0)
		goto fail;
	runtime->timer_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	event.data.u64 = APPHOST_LOOP_TIMER;
	if (runtime->timer_fd < 0 ||
	    epoll_ctl(runtime->loop_fd, EPOLL_CTL_ADD, runtime->timer_fd, &event) < 0)
		goto fail;
	event.data.u64 = APPHOST_LOOP_ARGS;
	if (runtime->args_fd >= 0 &&
	    epoll_ctl(runtime->loop_fd, EPOLL_CTL_ADD, runtime->args_fd, &event) < 0)
		goto fail;
	if (pthread_mutex_init(&runtime->work_lock, NULL) != 0) {
		errno = EBUSY;
		goto fail;
	}
	runtime->loop_ready = true;
	return 0;
fail:
	saved = errno;
	if (runtime->timer_fd >= 0)
		close(runtime->timer_fd);
	if (runtime->wake_fd >= 0)
		close(runtime->wake_fd);
	close(runtime->loop_fd);
	errno = saved;
	return -1;
}

static void apphost_wake(void *opaque)
{
	apphost_runtime *runtime = opaque;
	uint64_t one = 1;
	if (runtime->loop_ready)
		(void)write(runtime->wake_fd, &one, sizeof(one));
}

static void *apphost_work_thread(void *opaque)
{
	apphost_work *work = opaque;
	apphost_runtime *runtime = work->runtime;
	char *result = NULL;
	size_t length = 0;
	int error = work->work(work->opaque, &result, &length);
	if (length > APPHOST_WORK_RESULT_MAX ||
	    (length && !result)) {
		free(result);
		result = NULL;
		length = 0;
		error = E2BIG;
	}
	pthread_mutex_lock(&runtime->work_lock);
	work->error = error < 0 ? -error : error;
	work->result = result;
	work->result_length = length;
	work->done = true;
	pthread_mutex_unlock(&runtime->work_lock);
	/* The loop outlives the thread, which is joined before it closes. */
	apphost_wake(runtime);
	return NULL;
}

static bool apphost_work_done(apphost_runtime *runtime, const apphost_work *work)
{
	bool done;
	pthread_mutex_lock(&runtime->work_lock);
	done = work->done;
	pthread_mutex_unlock(&runtime->work_lock);
	return done;
}

static int apphost_watch_control(apphost_runtime *runtime, apphost_fd_watch *watch, int operation)
{
	struct epoll_event event = {
		.events = watch->events | EPOLLONESHOT,
		.data.u64 = watch->id,
	};
	return epoll_ctl(runtime->loop_fd, operation, watch->fd, &event);
}

/* The registration belongs to the open file, so closing the copy keeps it. */
static void apphost_watch_drop(apphost_runtime *runtime, apphost_fd_watch *watch)
{
	(void)apphost_watch_control(runtime, watch, EPOLL_CTL_DEL);
	close(watch->fd);
	memset(watch, 0, sizeof(*watch));
}

static int native_host_watch_fd(
	void *ctx, int fd, uint32_t events, const char *callback,
	void *opaque, uint64_t *id
)
{
	apphost_runtime *runtime = ctx;
	apphost_fd_watch *watch = NULL;
	int copy;
	events &= APPHOST_FD_WATCH_EVENTS;
	if (!runtime || fd < 0 || !events || !apphost_callback_name_valid(callback) ||
	    !id) {
		errno = EINVAL;
		return -1;
	}
	if (apphost_loop_init(runtime) < 0)
		return -1;
	for (size_t i = 0; i < APPHOST_FD_WATCH_MAX && !watch; i++)
		if (!runtime->watches[i].used)
			watch = &runtime->watches[i];
	if (!watch) {
		errno = E2BIG;
		return -1;
	}
	copy = fcntl(fd, F_DUPFD_CLOEXEC, 3);
	if (copy < 0)
		return -1;
	*watch = (apphost_fd_watch) {
		.used = true, .id = ++runtime->next_watch_id, .fd = copy,
		.events = events, .opaque = opaque,
	};
	strcpy(watch->callback, callback);
	if (apphost_watch_control(runtime, watch, EPOLL_CTL_ADD) < 0) {
		int saved = errno;
		close(copy);
		memset(watch, 0, sizeof(*watch));
		errno = saved;
		return -1;
	}
	*id = watch->id;
	return 0;
}

static int native_host_unwatch_fd(void *ctx, uint64_t id)
{
	apphost_runtime *runtime = ctx;
	if (!runtime || !id) {
		errno = EINVAL;
		return -1;
	}
	for (size_t i = 0; i < APPHOST_FD_WATCH_MAX; i++)
		if (runtime->watches[i].used && runtime->watches[i].id == id) {
			apphost_watch_drop(runtime, &runtime->watches[i]);
			return 0;
		}
	errno = ENOENT;
	return -1;
}

static int native_host_set_stop(void *ctx, aux_app_native_stop_fn stop, void *opaque)
{
	apphost_runtime *runtime = ctx;
	if (!runtime || !stop) {
		errno = EINVAL;
		return -1;
	}
	if (runtime->native_stop_count >= PKGD_NATIVE_LIB_MAX) {
		errno = E2BIG;
		return -1;
	}
	runtime->native_stops[runtime->native_stop_count++] = (apphost_native_stop) {
		.stop = stop, .opaque = opaque,
	};
	return 0;
}

static int native_host_watch(
	void *ctx, aux_app_native_touch_fn touch, void *opaque, uint64_t *id,
	bool window
)
{
	apphost_runtime *runtime = ctx;
	if (!runtime || !touch || !id) {
		errno = EINVAL;
		return -1;
	}
	for (size_t i = 0; i < APPHOST_TOUCH_WATCH_MAX; i++)
		if (!runtime->touches[i].id) {
			runtime->touches[i] = (apphost_touch_watch) {
				.id = ++runtime->next_touch_id, .touch = touch, .opaque = opaque,
				.window = window,
			};
			*id = runtime->touches[i].id;
			return 0;
		}
	errno = E2BIG;
	return -1;
}

static int native_host_watch_touch(
	void *ctx, aux_app_native_touch_fn touch, void *opaque, uint64_t *id
)
{
	return native_host_watch(ctx, touch, opaque, id, false);
}

static int native_host_watch_window(
	void *ctx, aux_app_native_window_fn window, void *opaque, uint64_t *id
)
{
	return native_host_watch(ctx, window, opaque, id, true);
}

static int native_host_unwatch_touch(void *ctx, uint64_t id)
{
	apphost_runtime *runtime = ctx;
	if (!runtime || !id) {
		errno = EINVAL;
		return -1;
	}
	for (size_t i = 0; i < APPHOST_TOUCH_WATCH_MAX; i++)
		if (runtime->touches[i].id == id) {
			runtime->touches[i] = (apphost_touch_watch) {0};
			return 0;
		}
	errno = ENOENT;
	return -1;
}

static int native_host_submit_work(
	void *ctx, aux_app_native_work_fn work, void *opaque,
	const char *callback, uint64_t *id
)
{
	apphost_runtime *runtime = ctx;
	apphost_work *slot = NULL;
	if (!runtime || !work || !apphost_callback_name_valid(callback) || !id) {
		errno = EINVAL;
		return -1;
	}
	if (apphost_loop_init(runtime) < 0)
		return -1;
	if (pthread_mutex_lock(&runtime->work_lock) != 0)
		return -1;
	for (size_t i = 0; i < APPHOST_WORK_MAX; i++)
		if (!runtime->works[i].used) {
			slot = &runtime->works[i];
			break;
		}
	if (!slot) {
		pthread_mutex_unlock(&runtime->work_lock);
		errno = E2BIG;
		return -1;
	}
	memset(slot, 0, sizeof(*slot));
	slot->used = true;
	slot->id = ++runtime->next_work_id;
	if (!slot->id)
		slot->id = ++runtime->next_work_id;
	slot->work = work;
	slot->runtime = runtime;
	slot->opaque = opaque;
	strcpy(slot->callback, callback);
	if (pthread_create(&slot->thread, NULL, apphost_work_thread, slot) != 0) {
		memset(slot, 0, sizeof(*slot));
		pthread_mutex_unlock(&runtime->work_lock);
		errno = EAGAIN;
		return -1;
	}
	*id = slot->id;
	pthread_mutex_unlock(&runtime->work_lock);
	return 0;
}

static void apphost_watch_fire(apphost_runtime *runtime, apphost_fd_watch *watch, uint32_t events)
{
	const uint32_t readable = EPOLLIN | EPOLLPRI | EPOLLRDNORM | EPOLLRDBAND;
	ipcbus_value *payload = ipcbus_value_map();
	watch->state = WATCH_FIRED;
	if (!payload ||
	    script_tree_set(payload, "id", ipcbus_value_int((int64_t)watch->id)) < 0 ||
	    script_tree_set(payload, "fd", ipcbus_value_int(watch->fd)) < 0 ||
	    script_tree_set(payload, "events", ipcbus_value_int(events)) < 0) {
		script_tree_free(payload);
		return;
	}
	if (aux_lv_script_ui_emit_payload(runtime->ui, watch->callback, "fd", payload) < 0) {
		if (errno == ENOENT)
			watch->state = WATCH_BLOCKED;
	} else if ((events & (EPOLLERR | EPOLLHUP)) && !(events & readable)) {
		watch->state = WATCH_ENDED;
	}
}

/* Each event is reported once until the script, or a new one, has dealt with it. */
static void apphost_watches_arm(apphost_runtime *runtime, bool rebuilt)
{
	for (size_t i = 0; i < APPHOST_FD_WATCH_MAX; i++) {
		apphost_fd_watch *watch = &runtime->watches[i];
		if (!watch->used || watch->state == WATCH_ARMED ||
		    (watch->state == WATCH_ENDED && !rebuilt) ||
		    (watch->state == WATCH_BLOCKED &&
		     !aux_lv_script_ui_listens(runtime->ui, watch->callback)))
			continue;
		watch->state = apphost_watch_control(runtime, watch, EPOLL_CTL_MOD) < 0 ?
			WATCH_ENDED : WATCH_ARMED;
	}
}

static void apphost_native_dispatch(apphost_runtime *runtime)
{
	struct epoll_event events[APPHOST_LOOP_EVENTS];
	int count;
	if (!runtime || !runtime->ui || !runtime->loop_ready)
		return;
	count = epoll_wait(runtime->loop_fd, events, APPHOST_LOOP_EVENTS, 0);
	for (int i = 0; i < count; i++) {
		uint64_t value;
		if (!events[i].data.u64) {
			(void)read(runtime->wake_fd, &value, sizeof(value));
			continue;
		}
		if (events[i].data.u64 == APPHOST_LOOP_TIMER) {
			(void)read(runtime->timer_fd, &value, sizeof(value));
			runtime->timer_due = -1;
			continue;
		}
		if (events[i].data.u64 == APPHOST_LOOP_ARGS) {
			apphost_newargs(runtime);
			continue;
		}
		for (size_t j = 0; j < APPHOST_FD_WATCH_MAX; j++)
			if (runtime->watches[j].used &&
			    runtime->watches[j].id == events[i].data.u64)
				apphost_watch_fire(runtime, &runtime->watches[j],
						   events[i].events);
	}
	for (size_t i = 0; i < APPHOST_WORK_MAX; i++) {
		apphost_work *work = &runtime->works[i];
			char callback[APPHOST_NATIVE_CALLBACK_MAX];
			char *result;
			size_t length;
			int error;
			if (!work->used || !apphost_work_done(runtime, work))
				continue;
			pthread_join(work->thread, NULL);
			pthread_mutex_lock(&runtime->work_lock);
			strcpy(callback, work->callback);
			result = work->result;
			length = work->result_length;
			error = work->error;
			work->used = false;
			work->result = NULL;
			pthread_mutex_unlock(&runtime->work_lock);
			{
				ipcbus_value *payload = ipcbus_value_map();
				if (payload && script_tree_set(payload, "error",
					ipcbus_value_int(error)) == 0 &&
				    script_tree_set(payload, "result",
					result ? ipcbus_value_stringn(result, length) :
					ipcbus_value_null()) == 0)
					(void)aux_lv_script_ui_emit_payload(runtime->ui,
						callback, "work", payload);
				else
					script_tree_free(payload);
			}
			free(result);
		}
}

static bool apphost_works_finished(apphost_runtime *runtime)
{
	for (size_t i = 0; i < APPHOST_WORK_MAX; i++)
		if (runtime->works[i].used && !apphost_work_done(runtime, &runtime->works[i]))
			return false;
	return true;
}

static int apphost_time_left(const struct timespec *start, int64_t limit_ms)
{
	struct timespec now;
	int64_t left;
	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	left = limit_ms - ((int64_t)(now.tv_sec - start->tv_sec) * 1000 +
		(now.tv_nsec - start->tv_nsec) / 1000000);
	return left > 0 ? (int)left : 0;
}

/* Waits for the work a library was told to stop. Each result writes wake_fd. */
static bool apphost_works_stop(apphost_runtime *runtime)
{
	struct pollfd wake = {.fd = runtime->wake_fd, .events = POLLIN};
	struct timespec start;
	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	while (!apphost_works_finished(runtime)) {
		uint64_t value;
		int left = apphost_time_left(&start, APPHOST_WORK_STOP_MS);
		if (!left)
			return false;
		if (poll(&wake, 1, left) > 0)
			(void)read(runtime->wake_fd, &value, sizeof(value));
	}
	return true;
}

static void apphost_native_transport_close(apphost_runtime *runtime)
{
	aux_lv_window *window;
	for (size_t i = runtime->native_stop_count; i > 0; i--)
		runtime->native_stops[i - 1].stop(runtime->native_stops[i - 1].opaque);
	if (!runtime->loop_ready)
		return;
	window = aux_lv_window_for_display(runtime->screen ?
		lv_obj_get_display(runtime->screen) : NULL);
	if (window)
		(void)aux_lv_window_set_wake_fd(window, -1);
	runtime->screen = NULL;
	for (size_t i = 0; i < APPHOST_FD_WATCH_MAX; i++)
		if (runtime->watches[i].used)
			apphost_watch_drop(runtime, &runtime->watches[i]);
	if (runtime->native_stop_count && !apphost_works_stop(runtime)) {
		apphost_event_log(runtime, "work-abandoned", NULL);
		runtime->abandoned = true;
		return;
	}
	for (size_t i = 0; i < APPHOST_WORK_MAX; i++)
		if (runtime->works[i].used) {
			pthread_join(runtime->works[i].thread, NULL);
			free(runtime->works[i].result);
			memset(&runtime->works[i], 0, sizeof(runtime->works[i]));
		}
	runtime->loop_ready = false;
	close(runtime->loop_fd);
	close(runtime->wake_fd);
	close(runtime->timer_fd);
	pthread_mutex_destroy(&runtime->work_lock);
}

static void apphost_native_unload(apphost_runtime *runtime)
{
	if (!runtime || runtime->abandoned)
		return;
	apphost_native_transport_close(runtime);
	if (runtime->abandoned)
		return;
	runtime->native_stop_count = 0;
	memset(runtime->touches, 0, sizeof(runtime->touches));
	for (size_t i = runtime->native_mod_count; i > 0; i--) {
		apphost_native_mod *m = &runtime->native_mods[i - 1];

		if (m->fini)
			m->fini(m->opaque);
	}
	for (size_t i = 0; i < runtime->native_widget_count; i++)
		aux_lv_xml_unregister_widget(runtime->native_widgets[i]);
	runtime->native_widget_count = 0;
	runtime->native_api_count = 0;
	for (size_t i = runtime->native_mod_count; i > 0; i--) {
		if (runtime->native_mods[i - 1].handle)
			dlclose(runtime->native_mods[i - 1].handle);
	}
	memset(runtime->native_mods, 0, sizeof(runtime->native_mods));
	runtime->native_mod_count = 0;
}

static int native_host_register_apis(
	void *ctx, const struct script_api *apis, size_t count, void *opaque
)
{
	apphost_runtime *runtime = ctx;

	if (!runtime || !apis || !count) {
		errno = EINVAL;
		return -1;
	}
	if (runtime->native_api_count >= APPHOST_NATIVE_API_GROUPS_MAX) {
		errno = ENOSPC;
		return -1;
	}
	runtime->native_apis[runtime->native_api_count++] = (script_api_group) {
		.apis = apis,
		.count = count,
		.data = opaque,
	};
	if (runtime->engine.engine)
		return script_add_app_apis(&runtime->engine, apis, count, opaque);
	return 0;
}

static int native_host_register_widget(
	void *ctx, const char *tag, aux_lv_xml_widget_factory factory,
	void *opaque
)
{
	apphost_runtime *runtime = ctx;

	if (!runtime || !tag || !tag[0] || !factory) {
		errno = EINVAL;
		return -1;
	}
	if (aux_lv_xml_register_widget(tag, factory, opaque) < 0)
		return -1;
	for (size_t i = 0; i < runtime->native_widget_count; i++) {
		if (!strcmp(runtime->native_widgets[i], tag))
			return 0;
	}
	if (runtime->native_widget_count < APPHOST_NATIVE_WIDGETS_MAX) {
		snprintf(runtime->native_widgets[runtime->native_widget_count++],
			 AUX_LV_XML_NAME_MAX, "%s", tag);
	}
	return 0;
}

static lv_obj_t *native_host_find_widget(void *ctx, const char *name)
{
	apphost_runtime *runtime = ctx;

	if (!runtime || !runtime->ui)
		return NULL;
	return aux_lv_script_ui_find_widget(runtime->ui, name);
}

static lv_obj_t *native_host_screen(void *ctx)
{
	apphost_runtime *runtime = ctx;

	return runtime ? runtime->screen : NULL;
}

static void native_host_request_redraw(void *ctx)
{
	apphost_runtime *runtime = ctx;

	if (runtime && runtime->ui)
		aux_lv_script_ui_request_redraw(runtime->ui);
	aux_lv_app_request_redraw();
}

static int native_host_emit_event(
	void *ctx, const char *callback, const char *target_name,
	const char *trigger, const char *user_data
)
{
	apphost_runtime *runtime = ctx;

	if (!runtime || !runtime->ui) {
		errno = ENOENT;
		return -1;
	}
	if (!runtime->ui_thread_set ||
	    !pthread_equal(runtime->ui_thread,pthread_self())) {
		errno = EBUSY;
		return -1;
	}
	return aux_lv_script_ui_emit(runtime->ui, callback, target_name,
				     trigger, user_data);
}

static bool native_host_has_permission(void *ctx, const char *permission)
{
	apphost_runtime *runtime = ctx;

	if (!runtime || !permission || !permission[0])
		return false;
	if (runtime->system_mode)
		return true;
	return pkgd_apphost_has_permission(runtime->manifest.id, permission);
}

static int apphost_load_native_libs(int root, apphost_runtime *runtime)
{
	int saved_cwd;

	if (!runtime || !runtime->manifest.native_lib_count)
		return 0;
	saved_cwd = open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (saved_cwd < 0)
		return -1;
	runtime->native_host = (aux_app_native_host) {
		.abi_version = AUX_APP_NATIVE_ABI_VERSION,
		.package_id = runtime->manifest.id,
		.activity_id = runtime->activity.id,
		.system_package = runtime->system_mode,
		.ctx = runtime,
		.register_apis = native_host_register_apis,
		.register_widget = native_host_register_widget,
		.find_widget = native_host_find_widget,
		.screen = native_host_screen,
		.request_redraw = native_host_request_redraw,
		.emit_event = native_host_emit_event,
		.has_permission = native_host_has_permission,
		.watch_fd = native_host_watch_fd,
		.unwatch_fd = native_host_unwatch_fd,
		.submit_work = native_host_submit_work,
		.set_stop = native_host_set_stop,
		.watch_touch = native_host_watch_touch,
		.unwatch_touch = native_host_unwatch_touch,
		.watch_window = native_host_watch_window,
		.unwatch_window = native_host_unwatch_touch,
	};
	for (size_t i = 0; i < runtime->manifest.native_lib_count; i++) {
		const char *path = runtime->manifest.native_libs[i];
		const char *base = strrchr(path, '/');
		char rel[PKGD_PATH_MAX];
		struct stat st;
		void *handle;
		aux_app_native_init_fn init_fn;
		apphost_native_mod *mod;

		if (!base || !base[1] ||
		    snprintf(rel, sizeof(rel), "libs/%s", base + 1) >=
		    (int)sizeof(rel)) {
			errno = EINVAL;
			goto fail;
		}
		if (fstatat(root, rel, &st, AT_SYMLINK_NOFOLLOW) < 0 ||
		    !S_ISREG(st.st_mode) || st.st_uid != 0) {
			errno = EACCES;
			goto fail;
		}
		if (fchdir(root) < 0)
			goto fail;
		snprintf(rel, sizeof(rel), "./libs/%s", base + 1);
		handle = dlopen(rel, RTLD_NOW | RTLD_LOCAL);
		(void)fchdir(saved_cwd);
		if (!handle) {
			fprintf(stderr, "apphost: dlopen %s failed: %s\n",
				base + 1, dlerror() ?: "unknown");
			errno = ENOEXEC;
			goto fail;
		}
		mod = &runtime->native_mods[runtime->native_mod_count++];
		mod->handle = handle;
		init_fn = (aux_app_native_init_fn)dlsym(
			handle, AUX_APP_NATIVE_INIT_SYMBOL);
		if (init_fn) {
			if (init_fn(&runtime->native_host, &mod->fini, &mod->opaque) < 0) {
				if (!errno)
					errno = EIO;
				goto fail;
			}
		}
	}
	close(saved_cwd);
	return 0;
fail:
	{
		int saved = errno;

		(void)fchdir(saved_cwd);
		close(saved_cwd);
		apphost_native_unload(runtime);
		errno = saved;
		return -1;
	}
}

static void apphost_cleanup(void*opaque){
	apphost_runtime*runtime=opaque;
	if(!runtime)return;
	/* First, so a launch that comes now starts the app again. */
	apphost_args_close(runtime);
	if (runtime->ui && runtime->app_callbacks[APP_EVENT_CLOSE] && !runtime->close_asked) {
		ipcbus_value *payload = ipcbus_value_map();
		if (payload)
			(void)apphost_queue_app_event(runtime, APP_EVENT_CLOSE, payload);
		/* It comes after what is waiting, such as the hidden event. */
		for (unsigned int i = 0; i < APPHOST_HIDDEN_TURNS &&
		     aux_lv_script_ui_pending(runtime->ui); i++)
			if (aux_lv_script_ui_dispatch(runtime->ui, 0) < 0)
				break;
	}
	if(runtime->ui&&aux_lv_script_ui_closed(runtime->ui))apphost_report_close(runtime);
	apphost_runtime_reset(runtime);
	apphost_native_unload(runtime);
	if(runtime->app){pkgd_app_close(runtime->app);runtime->app=NULL;}
	free(runtime->xml);free(runtime->css);free(runtime->script_source);
	for(size_t index=0;index<runtime->script_count;index++)
		free(runtime->scripts[index].source);
	free(runtime->scripts);
	for(size_t index=0;index<runtime->import_count;index++)
		free(runtime->imported[index].source);
	if (runtime->archive) {
		zip_discard(runtime->archive);
		runtime->archive = NULL;
	}
	runtime->xml=NULL;runtime->css=NULL;runtime->script_source=NULL;
	runtime->scripts=NULL;runtime->script_count=0;
	runtime->import_count=0;
	memset(runtime->imported, 0, sizeof(runtime->imported));
	ipcbus_value_free(runtime->args);
	runtime->args=NULL;
}

static void apphost_build(lv_obj_t*screen,void*opaque){
	apphost_runtime*runtime=opaque;aux_lv_script_ui_diag diag;
	const script_api*apis;size_t api_count=0;
	aux_lv_script_ui_apis host;
	bool rebuilding;
	if(!runtime||!screen){errno=EINVAL;return;}
	rebuilding=runtime->ui!=NULL;
	apphost_runtime_reset(runtime);runtime->failed=false;
	runtime->screen = screen;
	runtime->ui_thread = pthread_self();
	runtime->ui_thread_set = true;
	runtime->engine=(script){.bus=-1,.restricted=true};
	if (!runtime->args)
		runtime->args = ipcbus_value_array();
	runtime->engine.import_script=apphost_import_script;
	runtime->engine.import_data=runtime;
	if (!runtime->script_eng)
		runtime->script_eng = &script_lua;
	if (runtime->script_eng->init(&runtime->engine) < 0) {
		runtime->failed = true;
		return;
	}
	apis=pkgd_app_api_table(&api_count);
	host=(aux_lv_script_ui_apis){.apis=apis,.count=api_count,.data=runtime->app};
	runtime->ui=aux_lv_script_ui_load_with_apis(&runtime->engine,screen,
		runtime->xml,runtime->xml_length,"<package.xml>",runtime->css,
		runtime->css_length,"<package.css>",&host,&diag);
	if(!runtime->ui){
		if(diag.xml.error)
			fprintf(stderr,"apphost: view line %u: %s\n",diag.xml.line,diag.xml.message);
		runtime->failed=true;apphost_runtime_reset(runtime);return;
	}
	if (apphost_loop_init(runtime) < 0) {
		runtime->failed = true;
		apphost_runtime_reset(runtime);
		return;
	}
	(void)aux_lv_window_set_wake_fd(
		aux_lv_window_for_display(lv_obj_get_display(screen)), runtime->loop_fd);
	aux_lv_script_ui_set_wake(runtime->ui, apphost_wake, runtime);
	aux_lv_script_ui_set_reader(runtime->ui, apphost_read_file, runtime);
	/* First, so a library cannot take the place of the host's own calls. */
	if (script_add_app_apis(&runtime->engine, apphost_apis,
				 sizeof(apphost_apis) / sizeof(*apphost_apis), runtime) < 0) {
		runtime->failed = true;
		apphost_runtime_reset(runtime);
		return;
	}
	for (size_t i = 0; i < runtime->native_api_count; i++) {
		if (script_add_app_apis(&runtime->engine,
					runtime->native_apis[i].apis,
					runtime->native_apis[i].count,
					runtime->native_apis[i].data) < 0) {
			runtime->failed = true;
			apphost_runtime_reset(runtime);
			return;
		}
	}
	{
		const aux_lv_script_ui_property_source source={
			.alias="frameworkVersion",.path=PKGD_PATH,
			.name="FrameworkVersion",.type=AUX_LV_XML_SUBJECT_INT,
			.writer_uid=0,.check_writer=true,
		};
		if(aux_lv_script_ui_set_property_sources(runtime->ui,&source,1)<0){
			runtime->failed=true;apphost_runtime_reset(runtime);return;
		}
	}
	if(runtime->script_count){
		for(size_t index=0;index<runtime->script_count;index++){
			if (runtime->script_eng->eval(&runtime->engine,
				runtime->scripts[index].source,
				runtime->scripts[index].length,
				runtime->scripts[index].name, false) < 0) {
				runtime->failed=true;apphost_runtime_reset(runtime);return;
			}
		}
		if(rebuilding)apphost_event_log(runtime,"rebuild",NULL);
	} else if (runtime->script_eng->eval(&runtime->engine,
		runtime->script_source, runtime->script_length,
		runtime->script_name, false) < 0) {
		runtime->failed=true;apphost_runtime_reset(runtime);
	}else if(rebuilding)apphost_event_log(runtime,"rebuild",NULL);
	if(runtime->failed||!runtime->ui)return;
#if defined(AUXILIARYOS_APP_E2E_TEST)
	if (!rebuilding && apphost_e2e_run(runtime) < 0) {
		runtime->failed = true;
		apphost_runtime_reset(runtime);
		return;
	}
#endif
	/* Frame 1 renders unconditionally right after build; drop stale startup redraw. */
	(void)aux_lv_script_ui_take_redraw(runtime->ui);
	/* The new scripts listen now, and events dropped with the old ones come again. */
	apphost_watches_arm(runtime,true);
	apphost_wake(runtime);
}

static int apphost_turn(apphost_runtime *runtime)
{
	int dispatched;
	if(!runtime||runtime->failed||!runtime->ui||!runtime->engine.engine){
		errno=EIO;return -1;
	}
	apphost_native_dispatch(runtime);
	dispatched=aux_lv_script_ui_dispatch(runtime->ui,8);
	if(dispatched<0&&!aux_lv_script_ui_closed(runtime->ui))return -1;
	if(!aux_lv_script_ui_closed(runtime->ui)&&
		script_step(&runtime->engine, runtime->script_eng, 0, 8) < 0) {
		return -1;
	}
	if(aux_lv_script_ui_closed(runtime->ui)){
		apphost_report_close(runtime);
		aux_lv_app_request_quit();return 0;
	}
	if(aux_lv_script_ui_pending(runtime->ui))apphost_wake(runtime);
	else apphost_watches_arm(runtime,false);
	apphost_timer_arm(runtime);
	if (aux_lv_script_ui_take_redraw(runtime->ui))
		aux_lv_app_request_redraw();
	return 0;
}

static int apphost_tick(void *opaque)
{
	apphost_runtime *runtime = opaque;
	int result;
	if (runtime && runtime->ticking)
		return 0;
	if (runtime)
		runtime->ticking = true;
	result = apphost_turn(runtime);
	if (runtime)
		runtime->ticking = false;
	return result;
}

static int parse_fd(const char*text,int*result){
	char*end;unsigned long value;
	if(!text||!text[0]||text[0]=='-'){errno=EINVAL;return -1;}
	errno=0;value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>INT_MAX||value<3){errno=EINVAL;return -1;}
	*result=(int)value;return 0;
}

static int parse_output(const char*text,unsigned*result){
	char*end;unsigned long value;
	if(!text||text[0]<'0'||text[0]>'9'){errno=EINVAL;return -1;}
	errno=0;value=strtoul(text,&end,10);
	if(errno||*end||value>WINDOW_OUTPUT_INDEX_MAX){errno=EINVAL;return -1;}
	*result=(unsigned)value;return 0;
}

static int apphost_script_add(apphost_runtime*runtime,const char*id,
	const char*path){
	apphost_script*grown;
	if(!runtime||!id||!path||!id[0]||!path[0]||
		strlen(id)>=APPHOST_SCRIPT_NAME_MAX||!pkgd_path_valid(path)){
		errno=EINVAL;return -1;
	}
	if(runtime->script_count>=AUX_LV_XML_OBJECT_MAX){errno=E2BIG;return -1;}
	grown=realloc(runtime->scripts,
		(runtime->script_count+1U)*sizeof(*grown));
	if(!grown)return -1;
	runtime->scripts=grown;
	memset(runtime->scripts+runtime->script_count,0,sizeof(*grown));
	strcpy(runtime->scripts[runtime->script_count].name,id);
	strcpy(runtime->scripts[runtime->script_count].path,path);
	runtime->script_count++;
	return 0;
}

static int apphost_collect_scripts(mxml_node_t*node,apphost_runtime*runtime){
	if(!node)return 0;
	if(mxmlGetType(node)==MXML_ELEMENT&&
		!strcmp(mxmlGetElement(node),"Code")){
		const char*id=mxmlElementGetAttr(node,"id");
		const char*path=mxmlElementGetAttr(node,"src");
		const char*autorun=mxmlElementGetAttr(node,"autorun");
		if(autorun&&(!strcmp(autorun,"true")||!strcmp(autorun,"1"))&&
			apphost_script_add(runtime,id,path)<0)return -1;
	}
	for(mxml_node_t*child=mxmlGetFirstChild(node);child;
		child=mxmlGetNextSibling(child))
		if(apphost_collect_scripts(child,runtime)<0)return -1;
	return 0;
}

static int apphost_convert_attrs(mxml_node_t*node){
	const char*tag=mxmlGetElement(node);
	if(!tag)return 0;
	if(!strcmp(tag,"Label"))mxmlSetElement(node,"lv_label");
	else if(!strcmp(tag,"Button"))mxmlSetElement(node,"lv_button");
	else if(!strcmp(tag,"Wrapper")||!strcmp(tag,"Container"))
		mxmlSetElement(node,"lv_obj");
	for(int index=mxmlElementGetAttrCount(node)-1;index>=0;index--){
		const char*name=NULL,*value=mxmlElementGetAttrByIndex(node,index,&name);
		char key[80];
		if(!name||!value)continue;
		if(!strcmp(name,"id")){
			mxmlElementSetAttr(node,"name",value);
			mxmlElementDeleteAttr(node,name);
		}else if(!strncmp(name,"attr:",5)){
			const char*attribute=name+5;
			if(!strcmp(attribute,"center")&&
				(!strcmp(value,"true")||!strcmp(value,"1")))
				attribute="align",value="center";
			snprintf(key,sizeof(key),"%s",attribute);
			for(char*at=key;*at;at++)if(*at=='-')*at='_';
			mxmlElementSetAttr(node,key,value);
			mxmlElementDeleteAttr(node,name);
		}else if(!strncmp(name,"style:",6)){
			const char*style=name+6;
			if(!strcmp(style,"text-align"))style="text_align";
			else if(!strcmp(style,"bg-color"))style="bg_color";
			else if(!strcmp(style,"text-color"))style="text_color";
			else if(!strcmp(style,"border-width"))style="border_width";
			else if(!strcmp(style,"pad-all"))style="pad_all";
			else if(!strcmp(style,"pad-column"))style="pad_column";
			else if(!strcmp(style,"radius"))style="radius";
			snprintf(key,sizeof(key),"style_%s",style);
			for(char*at=key+6;*at;at++)if(*at=='-')*at='_';
			mxmlElementSetAttr(node,key,value);
			mxmlElementDeleteAttr(node,name);
		}
	}
	return 0;
}

static int apphost_convert_events(mxml_node_t*node){
	struct{char trigger[32];char callback[64];}events[8];
	unsigned count=0;
	for(int index=mxmlElementGetAttrCount(node)-1;index>=0;index--){
		const char*name=NULL,*value=mxmlElementGetAttrByIndex(node,index,&name);
		if(!name||!value||strncmp(name,"event:",6))continue;
		if(count>=ARRAY_SIZE(events)||strlen(name+6)>=sizeof(events[0].trigger)||
			strlen(value)>=sizeof(events[0].callback)){errno=E2BIG;return -1;}
		snprintf(events[count].trigger,sizeof(events[0].trigger),"%s",name+6);
		snprintf(events[count].callback,sizeof(events[0].callback),"%s",value);
		count++;mxmlElementDeleteAttr(node,name);
	}
	for(unsigned index=0;index<count;index++){
		mxml_node_t*event=mxmlNewElement(node,"lv_event-call_function");
		if(!event)return -1;
		mxmlElementSetAttr(event,"trigger",events[index].trigger);
		mxmlElementSetAttr(event,"callback",events[index].callback);
	}
	for(mxml_node_t*child=mxmlGetFirstChild(node);child;
		child=mxmlGetNextSibling(child))
		if(mxmlGetType(child)==MXML_ELEMENT&&apphost_convert_events(child)<0)return -1;
	return 0;
}

static int apphost_remove_legacy(mxml_node_t*parent){
	mxml_node_t*node,*next;
	for(node=mxmlGetFirstChild(parent);node;node=next){
		next=mxmlGetNextSibling(node);
		if(mxmlGetType(node)!=MXML_ELEMENT)continue;
		if(!strcmp(mxmlGetElement(node),"Code")||
			!strcmp(mxmlGetElement(node),"Style")){mxmlDelete(node);continue;}
		if(apphost_convert_attrs(node)<0||apphost_remove_legacy(node)<0)return -1;
	}
	return 0;
}

static int apphost_convert_layout(const char*source,size_t length,
	apphost_runtime*runtime,char**output,size_t*output_length){
	mxml_node_t*tree,*root,*view,*node,*next;
	char*text;
	if(!(tree=mxmlLoadString(NULL,source,MXML_OPAQUE_CALLBACK))){errno=EINVAL;return -1;}
	root=mxmlFindElement(tree,tree,"SimpleInitGUI",NULL,NULL,MXML_DESCEND_FIRST);
	if(!root||apphost_collect_scripts(root,runtime)<0){
		mxmlDelete(tree);if(!errno)errno=EINVAL;return -1;
	}
	mxmlSetElement(root,"component");
	mxmlElementDeleteAttr(root,"compatible");
	view=mxmlNewElement(root,"view");
	if(!view){mxmlDelete(tree);return -1;}
	mxmlElementSetAttr(view,"extends","lv_obj");
	mxmlElementSetAttr(view,"name","root");
	for(node=mxmlGetFirstChild(root);node&&node!=view;node=next){
		next=mxmlGetNextSibling(node);
		mxmlAdd(view,MXML_ADD_AFTER,MXML_ADD_TO_PARENT,node);
	}
	if(apphost_remove_legacy(view)<0||apphost_convert_events(view)<0){
		mxmlDelete(tree);return -1;
	}
	text=mxmlSaveAllocString(tree,NULL);
	mxmlDelete(tree);
	if(!text)return -1;
	if(strlen(text)>APPHOST_XML_MAX){free(text);errno=E2BIG;return -1;}
	*output=text;*output_length=strlen(text);
	(void)length;
	return 0;
}

static int apphost_load_script_bundle(zip_t*archive,apphost_script*script){
	if(read_bundle(archive,script->path,APPHOST_SCRIPT_MAX,
		&script->source,&script->length)<0)return -1;
	return 0;
}

static bool apphost_gui_group(void){
	gid_t groups[32];int count=getgroups(0,NULL);
	if(getegid()==WINDOW_GUI_CLIENT_GID)return true;
	if(count<0||count>(int)(sizeof(groups)/sizeof(*groups))){errno=EACCES;return false;}
	if(count&&getgroups(count,groups)<0){errno=EACCES;return false;}
	for(int i=0;i<count;i++)if(groups[i]==WINDOW_GUI_CLIENT_GID)return true;
	errno=EACCES;
	return false;
}

/* A package runs as its own user, or as the session's where pkgd started it so. */
static bool apphost_package_user(uid_t uid,gid_t gid,bool launched){
	uid_t session;gid_t group;
	if(uid>=PKGD_APP_UID_BASE&&uid<PKGD_APP_UID_END)return true;
	gui_session_app_ids(&session,&group);
	return launched&&uid==session&&gid==group;
}

static bool apphost_exec_ready(void){
	int error=0;
	if(write(4,&error,sizeof(error))!=sizeof(error))return false;
	close(4);
	return true;
}

static int load_activity(int root,const char*activity_id,apphost_runtime*runtime){
	char*manifest_text=NULL,*view_text=NULL,*layout_text=NULL,*converted=NULL;
	size_t manifest_length=0,view_length=0,layout_length=0,converted_length=0;
	int result=-1,saved;
	mxml_node_t*tree=NULL,*activity_node,*node;
	const char*legacy_path;
	zip_t*archive=open_bundle(root);
	if(!archive)return -1;
	if (read_bundle(archive, "/manifest.json", APPHOST_MANIFEST_MAX,
			&manifest_text, &manifest_length) < 0 ||
	    pkgd_manifest_parse_stored(&runtime->manifest, manifest_text,
				       manifest_length) < 0)
		goto done;
	if (strcmp(runtime->manifest.runtime_kind, "script")) {
		errno = ENOTSUP;
		goto done;
	}
	if (!strcmp(runtime->manifest.runtime_engine, "lua")) {
		runtime->script_eng = &script_lua;
	} else if (!strcmp(runtime->manifest.runtime_engine, "js") ||
		   !strcmp(runtime->manifest.runtime_engine, "javascript")) {
		runtime->script_eng = &script_js;
	} else {
		errno = ENOTSUP;
		goto done;
	}
	for(size_t i=0;i<runtime->manifest.activity_count;i++)
		if(!strcmp(runtime->manifest.activities[i].id,activity_id)){
			runtime->activity=runtime->manifest.activities[i];break;
		}
	if(!runtime->activity.id[0]||!runtime->activity.view[0]){errno=ENOENT;goto done;}
	if(read_bundle(archive,runtime->activity.view,APPHOST_XML_MAX,
		&view_text,&view_length)<0)goto done;
	/* Older packages describe the activity and its layout separately. */
	tree=mxmlLoadString(NULL,view_text,MXML_OPAQUE_CALLBACK);
	activity_node=tree?mxmlFindElement(tree,tree,"SimpleInitActivity",NULL,
		NULL,MXML_DESCEND_FIRST):NULL;
	if(activity_node){
		node=mxmlFindElement(activity_node,activity_node,"Name",NULL,NULL,
			MXML_DESCEND_FIRST);
		if(!node||!mxmlGetOpaque(node)||strcmp(mxmlGetOpaque(node),activity_id)){
			errno=ENOENT;goto done;
		}
		node=mxmlFindElement(activity_node,activity_node,"LayoutFile",NULL,
			NULL,MXML_DESCEND_FIRST);
		legacy_path=node?mxmlGetOpaque(node):NULL;
		if(!legacy_path||legacy_path[0]!='/'||!pkgd_path_valid(legacy_path)){
			errno=EINVAL;goto done;
		}
		if(read_bundle(archive,legacy_path,APPHOST_XML_MAX,&layout_text,
			&layout_length)<0||apphost_convert_layout(layout_text,layout_length,
			runtime,&converted,&converted_length)<0)goto done;
		runtime->xml=converted;runtime->xml_length=converted_length;converted=NULL;
		for(size_t index=0;index<runtime->script_count;index++)
			if(apphost_load_script_bundle(archive,runtime->scripts+index)<0)goto done;
	}else{
		runtime->xml=view_text;runtime->xml_length=view_length;view_text=NULL;
		if(!runtime->activity.script[0]){errno=EINVAL;goto done;}
		if(read_bundle(archive,runtime->activity.script,APPHOST_SCRIPT_MAX,
			&runtime->script_source,&runtime->script_length)<0)goto done;
	}
	if(runtime->activity.css[0]&&read_bundle(archive,runtime->activity.css,
		APPHOST_CSS_MAX,&runtime->css,&runtime->css_length)<0)goto done;
	if(runtime->css&&css_preflight(runtime->css,runtime->css_length)<0)goto done;
	if(runtime->activity.script[0]&&!runtime->script_count&&
		snprintf(runtime->script_name,sizeof(runtime->script_name),"%s",
		 runtime->activity.script)>=(int)sizeof(runtime->script_name)){
		errno=E2BIG;goto done;
	}
	result=0;
done:
	saved=errno;
	if(tree)mxmlDelete(tree);
	if (result < 0) {
		zip_discard(archive);
		archive = NULL;
	}
	else {
		runtime->archive = archive;
		archive = NULL;
	}
	free(manifest_text);free(view_text);free(layout_text);free(converted);
	if(result<0)apphost_cleanup(runtime);
	if (archive)
		zip_discard(archive);
	errno=saved;
	return result;
}

static int apphost_select_engine(apphost_runtime *runtime)
{
	if (strcmp(runtime->manifest.runtime_kind, "script")) {
		errno = ENOTSUP;
		return -1;
	}
	if (!strcmp(runtime->manifest.runtime_engine, "lua")) {
		runtime->script_eng = &script_lua;
		return 0;
	}
	if (!strcmp(runtime->manifest.runtime_engine, "js") ||
	    !strcmp(runtime->manifest.runtime_engine, "javascript")) {
		runtime->script_eng = &script_js;
		return 0;
	}
	errno = ENOTSUP;
	return -1;
}

/* Something may still call the script of a service or receiver. */
static bool apphost_busy(const apphost_runtime *runtime)
{
	if (runtime->engine.objects || runtime->engine.head ||
	    aux_lv_script_ui_pending(runtime->ui))
		return true;
	for (size_t i = 0; i < APPHOST_FD_WATCH_MAX; i++)
		if (runtime->watches[i].used)
			return true;
	for (size_t i = 0; i < APPHOST_WORK_MAX; i++)
		if (runtime->works[i].used)
			return true;
	return false;
}

/* The system's own apps keep the catalogs their programs had. */
static const char *apphost_domain(const char *id)
{
	static const char prefix[] = "org.auxiliaryos.";
	return !strncmp(id, prefix, sizeof(prefix) - 1U) ? id + sizeof(prefix) - 1U : id;
}

/* The package's /locale/LANG.mo files translate its own domain and no other. */
static void apphost_load_catalogs(apphost_runtime *runtime)
{
	static const char prefix[] = "locale/", suffix[] = ".mo";
	const char *domain = apphost_domain(runtime->manifest.id);
	zip_int64_t entries = zip_get_num_entries(runtime->archive, 0);
	size_t count = 0;
	for (zip_int64_t i = 0; i < entries && count < APPHOST_CATALOGS_MAX; i++) {
		const char *name = zip_get_name(runtime->archive, (zip_uint64_t)i, ZIP_FL_ENC_RAW);
		char path[PKGD_PATH_MAX], locale[64];
		size_t length = name ? strlen(name) : 0;
		char *data;
		if (length <= sizeof(prefix) + sizeof(suffix) - 2U ||
		    strncmp(name, prefix, sizeof(prefix) - 1U) ||
		    strcmp(name + length - (sizeof(suffix) - 1U), suffix))
			continue;
		length -= sizeof(prefix) + sizeof(suffix) - 2U;
		if (length >= sizeof(locale) ||
		    snprintf(path, sizeof(path), "/%s", name) >= (int)sizeof(path))
			continue;
		memcpy(locale, name + sizeof(prefix) - 1U, length);
		locale[length] = 0;
		count++;
		if (read_bundle_data(runtime->archive, path, APPHOST_CATALOG_MAX, &data, &length) < 0) {
			apphost_event_log(runtime, "catalog-dropped", path);
			continue;
		}
		if (gettext_add_catalog(domain, locale, data, length) < 0)
			apphost_event_log(runtime, "catalog-dropped", path);
		free(data);
	}
}

/* Before any code of the package runs, with a window or without. */
static void apphost_init_language(apphost_runtime *runtime)
{
	apphost_load_catalogs(runtime);
	gui_i18n_init(apphost_domain(runtime->manifest.id));
}

static int apphost_run_headless(
	int root, const char *entry_path, const char *package_id,
	const char *action, unsigned int idle_ms, apphost_runtime *runtime
)
{
	char *manifest_text = NULL;
	size_t manifest_len = 0, api_count = 0;
	zip_t *archive;
	const script_api *apis;
	aux_lv_script_ui_apis host;
	aux_lv_script_ui_diag diag = {0};
	struct timespec start_ts = {0};
	int rc = -1;

	archive = open_bundle(root);
	if (!archive)
		return -1;
	if (read_bundle(archive, "/manifest.json", APPHOST_MANIFEST_MAX,
			&manifest_text, &manifest_len) < 0 ||
	    pkgd_manifest_parse_stored(&runtime->manifest, manifest_text,
				       manifest_len) < 0)
		goto out;
	if (package_id && strcmp(package_id, runtime->manifest.id)) {
		errno = EACCES;
		goto out;
	}
	if (apphost_select_engine(runtime) < 0)
		goto out;
	if (read_bundle(archive, entry_path, APPHOST_SCRIPT_MAX,
			&runtime->script_source, &runtime->script_length) < 0)
		goto out;
	runtime->archive = archive;
	archive = NULL;
	apphost_init_language(runtime);
	{
		bool grant_notif = false, grant_clip = false;

		pkgd_apphost_read_grants(runtime->manifest.id,
					 &runtime->network,
					 &grant_notif, &grant_clip);
		if (pkgd_app_open(runtime->manifest.id, runtime->network,
				  runtime->allowed, &runtime->app) < 0)
			goto out;
		pkgd_app_set_permissions(runtime->app, grant_notif, grant_clip);
	}
	if (action && action[0])
		pkgd_app_set_intent_action(runtime->app, action);
	runtime->engine = (script) {.bus = -1, .restricted = true};
	runtime->ui_thread = pthread_self();
	runtime->ui_thread_set = true;
	if (!runtime->args)
		runtime->args = ipcbus_value_array();
	runtime->engine.import_script = apphost_import_script;
	runtime->engine.import_data = runtime;
	if (runtime->script_eng->init(&runtime->engine) < 0)
		goto out;
	apis = pkgd_app_api_table(&api_count);
	host = (aux_lv_script_ui_apis) {
		.apis = apis,
		.count = api_count,
		.data = runtime->app,
	};
	runtime->ui = aux_lv_script_ui_load_apis(&runtime->engine, &host,
						 &diag);
	if (!runtime->ui)
		goto out;
	if (snprintf(runtime->script_name, sizeof(runtime->script_name), "%s", entry_path) >=
	    (int)sizeof(runtime->script_name)) {
		errno = E2BIG;
		goto out;
	}
	if (apphost_loop_init(runtime) < 0)
		goto out;
	aux_lv_script_ui_set_wake(runtime->ui, apphost_wake, runtime);
	aux_lv_script_ui_set_reader(runtime->ui, apphost_read_file, runtime);
	if (script_add_app_apis(&runtime->engine, apphost_apis,
				 sizeof(apphost_apis) / sizeof(*apphost_apis), runtime) < 0)
		goto out;
	if (apphost_load_native_libs(root, runtime) < 0)
		goto out;
	if (runtime->script_eng->eval(&runtime->engine, runtime->script_source,
				      runtime->script_length, entry_path,
				      false) < 0)
		goto out;
	(void)clock_gettime(CLOCK_MONOTONIC, &start_ts);
	for (;;) {
		struct pollfd loop = {.fd = runtime->loop_fd, .events = POLLIN};
		int left = idle_ms ? apphost_time_left(&start_ts, (int64_t)idle_ms) : -1;

		if (!left)
			break;
		if (apphost_turn(runtime) < 0)
			goto out;
		if (aux_lv_script_ui_closed(runtime->ui) || !apphost_busy(runtime))
			break;
		if (poll(&loop, 1, left) < 0 && errno != EINTR)
			goto out;
	}
	rc = 0;
out:
	free(manifest_text);
	if (archive)
		zip_discard(archive);
	apphost_cleanup(runtime);
	return rc;
}

int main(int argc,char**argv){
	int root;struct stat st;uid_t uid,gid,supplied_uid=0,supplied_gid=0;
	const char*activity_id,*package_id=NULL,*allowed="";
	static apphost_runtime runtime={.engine={.bus=-1},.args_fd=-1};
	struct aux_lv_app_host host;int result;
	bool headless_service = argc == 10 && !strcmp(argv[1], "--service");
	bool headless_receiver = argc == 10 && !strcmp(argv[1], "--receiver");
	bool system_launch = argc > 1 && !strcmp(argv[1], "--system");
	int arg_off = system_launch ? 1 : 0;
	int eff_argc;
	unsigned output = 0;
	bool once = false;

	if (headless_service || headless_receiver) {
		char *end;
		unsigned long idle_ms = 5000;

		if (parse_fd(argv[2], &root) < 0)
			return 2;
		if (!pkgd_identifier_valid(argv[4]))
			return 2;
		errno = 0;
		supplied_uid = strtoul(argv[6], &end, 10);
		if (errno || *end || supplied_uid > UINT_MAX)
			return 2;
		errno = 0;
		supplied_gid = strtoul(argv[7], &end, 10);
		if (errno || *end || supplied_gid > UINT_MAX)
			return 2;
		uid = getuid();
		gid = getgid();
		if (!apphost_package_user(uid, gid, true) ||
		    geteuid() != uid || getegid() != gid ||
		    supplied_uid != uid || supplied_gid != gid)
			return 1;
		if (fstat(root, &st) < 0 || !S_ISDIR(st.st_mode) ||
		    st.st_uid != 0)
			return 1;
		if (!apphost_exec_ready())
			return 1;
		if (strlen(argv[8]) >= sizeof(runtime.allowed))
			return 1;
		strcpy(runtime.allowed, argv[8]);
		if (headless_service) {
			idle_ms = strtoul(argv[9], &end, 10);
			if (!idle_ms || idle_ms > 60000)
				idle_ms = 5000;
		}
		result = apphost_run_headless(
			root, argv[3], argv[4],
			headless_receiver ? argv[9] : NULL,
			(unsigned int)idle_ms, &runtime
		);
		if (runtime.abandoned)
			_exit(result < 0 ? 1 : 0);
		return result < 0 ? 1 : 0;
	}
	/* The first other argument is a number, never an option. */
	for (; argc > arg_off + 1; arg_off++) {
		if (!strcmp(argv[arg_off + 1], "--once")) {
			once = true;
		} else if (!strcmp(argv[arg_off + 1], "--display") && argc > arg_off + 2) {
			if (parse_output(argv[++arg_off + 1], &output) < 0)
				goto usage;
		} else {
			break;
		}
	}
	eff_argc = argc - arg_off;
	if (eff_argc != 8 && (eff_argc != 3 || system_launch)) {
	usage:
		fprintf(stderr, "Usage: apphost [--display INDEX] [--once] ROOT_FD ACTIVITY_ID\n");
		return 2;
	}
	if (parse_fd(argv[1 + arg_off], &root) < 0)
		return 2;
	activity_id = eff_argc == 8 ? argv[4 + arg_off] : argv[2 + arg_off];
	if (!pkgd_identifier_valid(activity_id))
		return 2;
	if (eff_argc == 8) {
		char *end;

		errno = 0;
		supplied_uid = strtoul(argv[5 + arg_off], &end, 10);
		if (errno || *end || supplied_uid > UINT_MAX)
			return 2;
		errno = 0;
		supplied_gid = strtoul(argv[6 + arg_off], &end, 10);
		if (errno || *end || supplied_gid > UINT_MAX)
			return 2;
		if (!pkgd_identifier_valid(argv[3 + arg_off]))
			return 2;
		package_id = argv[3 + arg_off];
		allowed = argv[7 + arg_off];
	}
	uid = getuid();
	gid = getgid();
	if (system_launch) {
		if (uid != 0 || geteuid() != 0 || gid != 0 || getegid() != 0 ||
		    supplied_uid != 0 || supplied_gid != 0 ||
		    !apphost_gui_group()) {
			fprintf(stderr, "apphost: system identity rejected\n");
			return 1;
		}
		runtime.system_mode = true;
	} else if (!apphost_package_user(uid, gid, eff_argc == 8) ||
		   geteuid() != uid || getegid() != gid ||
		   (eff_argc == 8 && (supplied_uid != uid ||
				      supplied_gid != gid)) ||
		   !apphost_gui_group()) {
		fprintf(stderr, "apphost: identity rejected\n");
		return 1;
	}
	if(fstat(root,&st)<0||!S_ISDIR(st.st_mode)||st.st_uid!=0){
		fprintf(stderr,"apphost: bundle root rejected: %s\n",strerror(errno));
		return 1;
	}
	if (eff_argc == 8 && !apphost_exec_ready())
		return 1;
	if (eff_argc == 8)
		apphost_args_open(&runtime);
	if(load_activity(root,activity_id,&runtime)<0){
		fprintf(stderr,"apphost: activity load failed: %s\n",strerror(errno));
		return 1;
	}
	{
		bool grant_notif = runtime.system_mode;
		bool grant_clip = runtime.system_mode;

		if (eff_argc == 8) {
			if (strcmp(package_id, runtime.manifest.id)) {
				fprintf(stderr, "apphost: package identity mismatch\n");
				apphost_cleanup(&runtime);
				return 1;
			}
			if (runtime.system_mode) {
				runtime.network = true;
			} else {
				pkgd_apphost_read_grants(runtime.manifest.id,
							 &runtime.network,
							 &grant_notif,
							 &grant_clip);
			}
			if (strlen(allowed) >= sizeof(runtime.allowed)) {
				apphost_cleanup(&runtime);
				errno = E2BIG;
				fprintf(stderr, "apphost: allowed address list is too long\n");
				return 1;
			}
			strcpy(runtime.allowed, allowed);
		}
		if (pkgd_app_open(runtime.manifest.id, runtime.network,
				  runtime.allowed, &runtime.app) < 0) {
			fprintf(stderr, "apphost: package API setup failed: %s\n",
				strerror(errno));
			apphost_cleanup(&runtime);
			return 1;
		}
		pkgd_app_set_activity(runtime.app, runtime.activity.id,
				      runtime.activity.launcher ||
				      runtime.manifest.activity_count == 1,
				      runtime.activity.state_schema);
		if (eff_argc == 8)
			pkgd_app_set_permissions(runtime.app, grant_notif,
						 grant_clip);
	}
	apphost_init_language(&runtime);
	if (apphost_load_native_libs(root, &runtime) < 0) {
		fprintf(stderr, "apphost: native libs load failed: %s\n",
			strerror(errno));
		apphost_cleanup(&runtime);
		return 1;
	}
	host=(struct aux_lv_app_host){
		.title=runtime.manifest.name[0]?runtime.manifest.name:runtime.manifest.id,
		.application=runtime.manifest.id,
		.domain=apphost_domain(runtime.manifest.id),
		.back=apphost_back,.close_request=apphost_close_request,
		.build=apphost_build,.event=apphost_event,.present=apphost_present,
		.tick=apphost_tick,.tick_hidden=true,.cleanup=apphost_cleanup,
		.activity_changed=apphost_activity,.opaque=&runtime,
		.output=output,.once=once,
	};
	result=apphost_run_window(&host,&runtime.activity);
	apphost_cleanup(&runtime);
	if(result<0)fprintf(stderr,"apphost: window failed: %s\n",strerror(errno));
	/* The work left behind still runs the library's code. */
	if(runtime.abandoned)_exit(result<0?1:result);
	return result<0?1:result;
}
