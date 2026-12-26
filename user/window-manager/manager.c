/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wm-private.h"
#include"../atomic-write.h"
#include<adb/service.h>
#include<aux-log.h>
#include<gui/activity.h>
#include<gui/bus.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/session.h>
#include<gui/theme.h>
#include<conf.h>
#include<errno.h>
#include<fcntl.h>
#include<ipcbus.h>
#include<linux/input-event-codes.h>
#include<linux/posix_acl_xattr.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/pidfd.h>
#include<sys/prctl.h>
#include<sys/stat.h>
#include<task-role.h>

static bool wm_supervisor_lock_target(
	wm_state*state,const ipcbus_message*message,uint32_t id,uint64_t birth,
	gui_window_manager_window*window
);

#define WM_CHROME_BUTTON_WIDTH shell_prefs_px(28U)
#define WM_CHROME_BUTTON_HEIGHT shell_prefs_px(28U)
#define WM_CHROME_BUTTON_STEP ((int32_t)shell_prefs_px(30U))
#define WM_CHROME_TITLE_RESERVE shell_prefs_px(104U)
#define WM_OUTPUT_CLAIM_RELEASED 0x1U
#define WM_OUTPUT_COMMIT_DONE 0x2U
#define WM_OUTPUT_FIRMWARE_RETIRED 0x4U
#define WM_OUTPUT_ALL_EVENTS \
	(WM_OUTPUT_CLAIM_RELEASED|WM_OUTPUT_COMMIT_DONE|WM_OUTPUT_FIRMWARE_RETIRED)
#define WM_HANDHELD_PAUSE_STORE_MAGIC 0x57504c31U
#define WM_HANDHELD_PAUSE_STORE_VERSION 3U
#define WM_HANDHELD_PAUSE_STORE_PATH "/run/auxiliaryos/handheld-pauses-%u"
#define WM_HANDHELD_PAUSE_STORE_DIR "/run/auxiliaryos"


struct wm_handheld_pause_store{
	uint32_t magic;
	uint32_t version;
	uint32_t output;
	uint32_t count;
	struct wm_handheld_pause entries[WM_HANDHELD_PAUSE_MAX];
};

uint64_t wm_now_ms(void);
static int wm_manager_set_desktop(wm_state*state,uint32_t id,uint32_t desktop_id);
static int wm_build_chrome(wm_state*state,wm_frame*frame);
static void wm_cursor_close(wm_state*state);
static int wm_apply_dpi(wm_state*state);
static int wm_sync_activity(wm_state*state);
static void wm_restyle_all_chrome(wm_state*state);
static int wm_frame_close(wm_state*state,const wm_frame*frame);
static void wm_pin_target(wm_state*state,const gui_window_manager_window*window);
static int wm_manager_move_ref(wm_state*state,wm_window_ref target,int64_t x,int64_t y);
static int wm_manager_move_ref_deferred(
	wm_state*state,wm_window_ref target,int64_t x,int64_t y,bool defer
);
static int wm_manager_resize_ref(wm_state*state,wm_window_ref target,uint32_t width,uint32_t height);
static int wm_manager_set_border_ref(wm_state*state,wm_window_ref target,uint32_t width,uint32_t argb);
static int wm_manager_set_visible_ref(wm_state*state,wm_window_ref target,bool visible);
static int wm_manager_set_desktop_ref(wm_state*state,wm_window_ref target,uint32_t desktop_id);
static void wm_destroy_frame(wm_state*state,wm_frame*frame);
static int wm_apply_mobile_inset(
	wm_state*state,const gui_window_manager_window*window
);
static bool wm_transitions_enabled(const wm_state*state);
static void wm_transition_finish(wm_state*state,bool force);
static void wm_transition_start_open(wm_state*state,const gui_window_manager_window*window);
static bool wm_transition_start_close(wm_state*state,const gui_window_manager_window*window);
static bool wm_transition_start_close_to(
	wm_state*state,const gui_window_manager_window*window,
	bool recents,int64_t target_x,int64_t target_y,uint32_t target_w,uint32_t target_h
);
static void wm_transition_step(wm_state*state);
static void wm_lock_left(wm_state*state);

static bool wm_target_gone(int error){
	return error==ESTALE||error==ENOENT;
}

int wm_handheld_pause_intent_next(
	uint32_t intent,bool signal_done,uint32_t*next
){
	if(!next){errno=EINVAL;return -1;}
	switch(intent){
	case 0:
		if(signal_done){errno=EINVAL;return -1;}
		*next=WM_HANDHELD_PAUSE_INTENT_PAUSE_PENDING;
		return 0;
	case WM_HANDHELD_PAUSE_INTENT_PAUSE_PENDING:
		*next=signal_done?WM_HANDHELD_PAUSE_INTENT_PAUSED:intent;
		return 0;
	case WM_HANDHELD_PAUSE_INTENT_PAUSED:
		*next=signal_done?intent:WM_HANDHELD_PAUSE_INTENT_RESUME_PENDING;
		return 0;
	case WM_HANDHELD_PAUSE_INTENT_RESUME_PENDING:
		*next=signal_done?0:intent;
		return 0;
	default:errno=EINVAL;return -1;
	}
}

bool wm_handheld_pause_recovery_keep(
	uint32_t intent,bool acknowledged,bool shell_live
){
	return shell_live&&
		acknowledged&&intent==WM_HANDHELD_PAUSE_INTENT_PAUSED;
}


static int wm_handheld_pause_path(
	const wm_state*state,char*path,size_t size
){
	int length;
	if(!state||!path||!size){errno=EINVAL;return -1;}
	length=snprintf(path,size,WM_HANDHELD_PAUSE_STORE_PATH,state->output);
	if(length<0||(size_t)length>=size){errno=ENAMETOOLONG;return -1;}
	return 0;
}

int wm_handheld_pause_process_starttime(pid_t pid,uint64_t*starttime){
	ipcbus_result result={0};
	char path[64];
	int bus;
	int64_t value;
	if(pid<=0||!starttime){errno=EINVAL;return -1;}
	if(task_lookup_path(pid,path,sizeof(path))<0)return -1;
	if((bus=ipcbus_create())<0)return -1;
	if(ipcbus_read_property(bus,path,"Identity",&result)<0){
		int saved=errno;ipcbus_destroy(bus);errno=saved;return -1;
	}
	if(!ipcbus_view_int(ipcbus_view_get(result.value,"start_ns"),&value)||value<0){
		ipcbus_result_release(bus,&result);ipcbus_destroy(bus);errno=EPROTO;return -1;
	}
	*starttime=(uint64_t)value/10000000ULL;
	ipcbus_result_release(bus,&result);ipcbus_destroy(bus);
	return 0;
}

int wm_handheld_pause_group_for(
	pid_t owner_pid,pid_t shell_pid,pid_t*process_group
){
	pid_t group,shell_group,manager_group,session,owner_session,shell_session;
	if(owner_pid<=0||shell_pid<=0||!process_group){errno=EINVAL;return -1;}
	session=getsid(0);
	if(session<0)return -1;
	owner_session=getsid(owner_pid);
	if(owner_session<0)return -1;
	shell_session=getsid(shell_pid);
	if(shell_session<0)return -1;
	if(owner_session!=session||shell_session!=session){errno=EPERM;return -1;}
	group=getpgid(owner_pid);
	if(group<0)return -1;
	if(group<=1){errno=EPERM;return -1;}
	shell_group=getpgid(shell_pid);
	if(shell_group<0)return -1;
	if(shell_group<=1){errno=EPERM;return -1;}
	manager_group=getpgrp();
	if(group==shell_group||group==manager_group){errno=EPERM;return -1;}
	*process_group=group;
	return 0;
}

static int wm_handheld_pause_persist(const wm_state*state){
	struct wm_handheld_pause_store store={
		.magic=WM_HANDHELD_PAUSE_STORE_MAGIC,
		.version=WM_HANDHELD_PAUSE_STORE_VERSION,
		.output=state?state->output:0,
	};
	char path[96];
	size_t size;
	if(!state){errno=EINVAL;return -1;}
	/* esysmgr keeps a delegated manager's pauses. */
	if(state->trust.delegated)return 0;
	if(wm_handheld_pause_path(state,path,sizeof(path))<0)return -1;
	if(!state->handheld_pause_count){
		if(unlink(path)<0&&errno!=ENOENT)return -1;
		return 0;
	}
	if(mkdir(WM_HANDHELD_PAUSE_STORE_DIR,0755)<0&&errno!=EEXIST)return -1;
	store.count=(uint32_t)state->handheld_pause_count;
	memcpy(store.entries,state->handheld_pauses,
		state->handheld_pause_count*sizeof(store.entries[0]));
	size=offsetof(struct wm_handheld_pause_store,entries)+
		state->handheld_pause_count*sizeof(store.entries[0]);
	return user_atomic_write(path,&store,size);
}

void wm_handheld_pause_recover(wm_state*state){
	struct wm_handheld_pause_store store={0};
	struct stat info;
	char path[96];
	size_t used=0;
	int fd,saved;
	if(!state||wm_handheld_pause_path(state,path,sizeof(path))<0)return;
	if((fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW))<0){
		/* A delegated manager has no lease to read, and is not yet known as one here. */
		if(errno!=ENOENT&&errno!=EACCES)aux_log(AUX_LOG_WARN,"window-manager",
			"read handheld pause lease: %s",strerror(errno));
		state->handheld_pause_persistence_loaded=true;
		return;
	}
	if(fstat(fd,&info)<0||!S_ISREG(info.st_mode)||
		info.st_size<0||(size_t)info.st_size>sizeof(store)){
		saved=errno?:EINVAL;
		(void)close(fd);
		aux_log(AUX_LOG_WARN,"window-manager","discarding invalid handheld pause lease");
		(void)unlink(path);
		errno=saved;
		state->handheld_pause_persistence_loaded=true;
		return;
	}
	while(used<(size_t)info.st_size){
		ssize_t got=read(fd,(char*)&store+used,(size_t)info.st_size-used);
		if(got<0&&errno==EINTR)continue;
		if(got<=0)break;
		used+=(size_t)got;
	}
	saved=errno;
	(void)close(fd);
	errno=saved;
	if(used!=(size_t)info.st_size||used<offsetof(struct wm_handheld_pause_store,entries)||
		store.magic!=WM_HANDHELD_PAUSE_STORE_MAGIC||
		store.version!=WM_HANDHELD_PAUSE_STORE_VERSION||
		store.output!=state->output||store.count>WM_HANDHELD_PAUSE_MAX||
		used!=offsetof(struct wm_handheld_pause_store,entries)+
			store.count*sizeof(store.entries[0])){
		aux_log(AUX_LOG_WARN,"window-manager","discarding invalid handheld pause lease");
		(void)unlink(path);
		state->handheld_pause_persistence_loaded=true;
		return;
	}
	state->handheld_pause_persistence_loaded=true;
	for(uint32_t index=0;index<store.count;index++){
		struct wm_handheld_pause entry=store.entries[index];
		uint64_t starttime;
		bool keep;
		pid_t group,verified_group;
		bool owner_live=wm_handheld_pause_process_starttime(entry.owner_pid,&starttime)==0;
		bool shell_live=state->shell_window_id&&
			entry.shell_id==state->shell_window_id&&
			entry.shell_birth==state->shell_window_birth&&
			entry.shell_owner_pid==state->shell_owner_pid;
		if(entry.process_group<=1||entry.owner_pid<=0)continue;
		if(wm_handheld_pause_group_for(
			entry.owner_pid,entry.shell_owner_pid,&verified_group
		)<0||verified_group!=entry.process_group)continue;
		if(owner_live&&starttime!=entry.owner_starttime)continue;
		if(owner_live&&(group=getpgid(entry.owner_pid))!=entry.process_group)continue;
		if(owner_live&&entry.shell_owner_pid>0&&
			getpgid(entry.shell_owner_pid)==entry.process_group)continue;
		keep=wm_handheld_pause_recovery_keep(
			entry.intent,entry.acknowledged,shell_live
		);
		if(shell_live&&entry.intent==WM_HANDHELD_PAUSE_INTENT_RESUME_PENDING)
			keep=!entry.acknowledged;
		if(!keep){
			if(kill(-entry.process_group,SIGCONT)<0&&errno!=ESRCH)
				aux_log(AUX_LOG_WARN,"window-manager","resume recovered pause lease: %s",strerror(errno));
			continue;
		}
		if(kill(-entry.process_group,SIGSTOP)<0){
			if(errno!=ESRCH)aux_log(AUX_LOG_WARN,"window-manager",
				"retain recovered pause lease: %s",strerror(errno));
			continue;
		}
		if(state->handheld_pause_count<WM_HANDHELD_PAUSE_MAX)
			state->handheld_pauses[state->handheld_pause_count++]=entry;
	}
	if(wm_handheld_pause_persist(state)<0)
		aux_log(AUX_LOG_WARN,"window-manager","update recovered pause lease: %s",strerror(errno));
}

static bool wm_ref_equal(wm_window_ref first,wm_window_ref second){
	return first.id&&first.birth&&first.id==second.id&&first.birth==second.birth;
}

static bool wm_ref_removed(wm_window_ref ref,wm_window_ref removed){
	return ref.id==removed.id&&(!removed.birth||ref.birth==removed.birth);
}

static int wm_manager_query_ref(
	wm_state*state,wm_window_ref target,gui_window_manager_window*window
){
	uint32_t id=state->manager.manager_target_id;
	uint64_t birth=state->manager.manager_target_birth;
	int result;
	state->manager.manager_target_id=target.id;
	state->manager.manager_target_birth=target.birth;
	if(!target.birth)state->manager.manager_target_id=0;
	result=gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,target.id,0,window
	);
	state->manager.manager_target_id=id;
	state->manager.manager_target_birth=birth;
	if(result<0)return -1;
	if(target.birth&&window->birth!=target.birth){errno=ESTALE;return -1;}
	return 0;
}
/*
 * Frame chrome has no wm_state at hand in every helper, so the Material
 * scheme of the saved theme is kept here and refreshed whenever the shell
 * preferences are reloaded.
 */
static aux_m3_scheme wm_chrome_m3;
static bool wm_chrome_m3_ready;

static const aux_m3_scheme*wm_chrome_scheme(void){
	if(!wm_chrome_m3_ready){
		shell_prefs prefs;
		shell_prefs_init(&prefs);
		(void)shell_prefs_load(&prefs,NULL);
		aux_m3_scheme_for(&wm_chrome_m3,prefs.theme);
		wm_chrome_m3_ready=true;
	}
	return &wm_chrome_m3;
}

/* The frame wears one surface: the titlebar, and the client's border in the same colour. */
static lv_color_t wm_chrome_surface(bool focused){
	const aux_m3_scheme*scheme=wm_chrome_scheme();
	return focused?scheme->surface_container_high:scheme->surface_container;
}

static uint32_t wm_border_argb(bool focused){
	return UINT32_C(0xff000000)|(lv_color_to_u32(wm_chrome_surface(focused))&UINT32_C(0x00ffffff));
}
static int wm_present_frame_chrome(wm_frame*frame);
static bool wm_lock_screen_visible(wm_state*state);

void wm_navigation_publish_edge(
	wm_state*state,uint32_t action,uint32_t window_id,uint32_t edge
){
	if(!state)return;
	state->navigation_action=action;
	state->navigation_window=window_id;
	state->navigation_edge=edge;
	state->navigation_revision++;
	if(!state->navigation_revision)state->navigation_revision++;
	state->changes|=WM_CHANGE_LAUNCHER;
}

void wm_navigation_publish(wm_state*state,uint32_t action,uint32_t window_id){
	wm_navigation_publish_edge(state,action,window_id,0);
}

static int wm_handheld_pause_find(
	const wm_state*state,uint32_t id,uint64_t birth
){
	if(!state)return -1;
	for(size_t index=0;index<state->handheld_pause_count;index++)
		if(state->handheld_pauses[index].window_id==id&&
			state->handheld_pauses[index].birth==birth)return (int)index;
	return -1;
}

static int wm_handheld_pause_find_id(const wm_state*state,uint32_t id){
	if(!state)return -1;
	for(size_t index=0;index<state->handheld_pause_count;index++)
		if(state->handheld_pauses[index].window_id==id)return (int)index;
	return -1;
}

/*
 * esysmgr starts apps in sessions of their own. A delegated manager may signal
 * none of them, and a root one only its own session's groups.
 */
static bool wm_handheld_pause_brokered(const wm_state*state,pid_t owner_pid){
	return state->trust.delegated||getsid(owner_pid)!=getsid(0);
}

/*
 * With a process_group, signal it. Without, esysmgr stops and continues the app,
 * and resumes it should this manager end.
 */
static int wm_handheld_pause_signal(
	const wm_state*state,pid_t owner_pid,uint64_t starttime,pid_t process_group,int signal_number
){
	ipcbus_writer writer;
	ipcbus_result reply={.timeout_ms=2000};
	int bus,result;
	if(process_group)return kill(-process_group,signal_number);
	if((bus=ipcbus_create())<0)return -1;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"pid");ipcbus_write_int(&writer,owner_pid);
	ipcbus_write_key(&writer,"starttime");ipcbus_write_int(&writer,(int64_t)starttime);
	ipcbus_write_key(&writer,"pause");ipcbus_write_bool(&writer,signal_number==SIGSTOP);
	if(!state->trust.delegated){
		char display[16];
		(void)snprintf(display,sizeof(display),"%u",state->output);
		ipcbus_write_key(&writer,"display");ipcbus_write_string(&writer,display);
	}
	ipcbus_write_map_end(&writer);
	result=ipcbus_call_method_writer(bus,"/system/esysmgr","PauseDelegated",&writer,&reply);
	if(result>=0&&reply.status<0)errno=-reply.status,result=-1;
	else if(result>0)result=0;
	ipcbus_result_release(bus,&reply);
	ipcbus_writer_fini(&writer);
	int saved=errno;
	(void)ipcbus_destroy(bus);
	errno=saved;
	return result;
}

/*
 * 0 once the entry can be dropped. One esysmgr paused is kept when the resume
 * may not have happened, for a later resume to try again; ESRCH and EPERM say
 * esysmgr holds no such app any more.
 */
static int wm_handheld_pause_release_entry(
	const wm_state*state,const struct wm_handheld_pause*entry
){
	if(!entry||entry->process_group==1||entry->process_group<0)return 0;
	if(!wm_handheld_pause_signal(
		state,entry->owner_pid,entry->owner_starttime,entry->process_group,SIGCONT
	))return 0;
	return !entry->process_group&&errno!=ESRCH&&errno!=EPERM?-1:0;
}

static void wm_handheld_pause_remove(wm_state*state,size_t index,bool resume){
	struct wm_handheld_pause entry;
	if(!state||index>=state->handheld_pause_count)return;
	entry=state->handheld_pauses[index];
	if(resume){
		entry.intent=WM_HANDHELD_PAUSE_INTENT_RESUME_PENDING;
		entry.acknowledged=false;
		state->handheld_pauses[index]=entry;
		if(wm_handheld_pause_persist(state)<0){
			aux_log(AUX_LOG_WARN,"window-manager","journal pause resume: %s",strerror(errno));
			return;
		}
		if(wm_handheld_pause_release_entry(state,&entry)<0){
			aux_log(AUX_LOG_WARN,"window-manager","resume paused app: %s",strerror(errno));
			return;
		}
	}
	state->handheld_pauses[index]=state->handheld_pauses[
		--state->handheld_pause_count
	];
	if(state->handheld_pause_persistence_loaded&&
		wm_handheld_pause_persist(state)<0)
		aux_log(AUX_LOG_WARN,"window-manager","update handheld pause lease: %s",strerror(errno));
}

static int wm_handheld_pause_begin_resume(
	wm_state*state,size_t index,uint32_t generation
){
	struct wm_handheld_pause*entry;
	if(!state||index>=state->handheld_pause_count){errno=ENOENT;return -1;}
	entry=&state->handheld_pauses[index];
	entry->intent=WM_HANDHELD_PAUSE_INTENT_RESUME_PENDING;
	entry->generation=generation;
	entry->acknowledged=false;
	if(wm_handheld_pause_persist(state)<0)return -1;
	return wm_handheld_pause_release_entry(state,entry);
}

void wm_handheld_pause_release_all(wm_state*state){
	if(!state)return;
	/* From the end, so each is tried once: a removal moves an already tried one down. */
	for(size_t index=state->handheld_pause_count;index--;)
		wm_handheld_pause_remove(state,index,true);
	if(state->handheld_pause_persistence_loaded&&
		wm_handheld_pause_persist(state)<0)
		aux_log(AUX_LOG_WARN,"window-manager","clear handheld pause lease: %s",strerror(errno));
}

static void wm_handheld_pause_check_window(
	wm_state*state,uint32_t id,uint64_t birth,int32_t owner,bool visible
){
	int index=wm_handheld_pause_find(state,id,birth);
	if(index<0)return;
	if(!visible||owner!=state->handheld_pauses[index].owner_pid)
		wm_handheld_pause_remove(state,(size_t)index,true);
}

void wm_handheld_pause_reconcile(
	wm_state*state,const gui_window_manager_window*windows,uint32_t count
){
	if(!state)return;
	for(size_t index=0;index<state->handheld_pause_count;){
		const struct wm_handheld_pause*pause=&state->handheld_pauses[index];
		bool present=false;
		for(uint32_t window=0;window<count;window++)
			if(windows[window].id==pause->window_id&&
				windows[window].birth==pause->birth&&
				windows[window].owner_pid==pause->owner_pid&&
				(windows[window].flags&WINDOW_STATE_VISIBLE)){
				present=true;
				break;
			}
		if(!state->shell_window_id||pause->shell_id!=state->shell_window_id||
			pause->shell_birth!=state->shell_window_birth||
			pause->shell_owner_pid!=state->shell_owner_pid)
			present=false;
		if(present){index++;continue;}
		size_t before=state->handheld_pause_count;
		wm_handheld_pause_remove(state,index,true);
		/* Kept for a later resume: go on to the next one. */
		if(state->handheld_pause_count==before)index++;
	}
}

void wm_state_note_activity(
	wm_state*state,const struct window_event*event
){
	uint64_t timestamp_ms;
	bool touch;
	if(!state||!event||!(event->flags&WINDOW_EVENT_GLOBAL)||
		(event->flags&WINDOW_EVENT_GESTURE_REPLAY)||
		!gui_window_event_is_activity(event))return;
	/*
	 * A finger on the screen makes a focused text field want the on-screen
	 * keyboard, on a desktop too; a key from a keyboard or a click puts it
	 * away. Keys the on-screen keyboard injects come from no device at all.
	 */
	touch=state->touch_typing;
	if(event->type==WINDOW_EVENT_TOUCH_DOWN||event->type==WINDOW_EVENT_STYLUS_DOWN)
		touch=true;
	else if(event->type==WINDOW_EVENT_DEVICE_INPUT&&
		event->input.source_kind==WINDOW_INPUT_SOURCE_TOUCHSCREEN&&
		gui_window_event_is_activity(event))touch=true;
	else if(event->input.input_value&&(
		(event->type==WINDOW_EVENT_KEYBOARD_KEY&&event->input.source_kind==WINDOW_INPUT_SOURCE_KEYBOARD)||
		event->type==WINDOW_EVENT_POINTER_BUTTON
	))touch=false;
	if(touch!=state->touch_typing){
		state->touch_typing=touch;
		state->changes|=WM_CHANGE_IME;
	}
	timestamp_ms=gui_window_event_activity_ms(event);
	if(!timestamp_ms)timestamp_ms=wm_now_ms();
	state->last_activity_ms=gui_activity_merge(
		state->last_activity_ms,timestamp_ms
	);
	state->activity_events++;
}

int wm_frame_reserve(wm_state*state,size_t needed){
	size_t old_capacity,next_capacity;
	wm_frame**frames;
	if(!state){errno=EINVAL;return -1;}
	if(needed<=state->frame_capacity)return 0;
	old_capacity=state->frame_capacity;
	next_capacity=old_capacity?old_capacity:WM_INITIAL_FRAME_CAPACITY;
	while(next_capacity<needed){
		if(next_capacity>SIZE_MAX/2U){
			next_capacity=needed;
			break;
		}
		next_capacity*=2U;
	}
	if(next_capacity>SIZE_MAX/sizeof(*frames)){
		errno=EOVERFLOW;
		return -1;
	}
	frames=realloc(state->frames,next_capacity*sizeof(*frames));
	if(!frames)return -1;
	memset(
		frames+old_capacity,0,
		(next_capacity-old_capacity)*sizeof(*frames)
	);
	state->frames=frames;
	state->frame_capacity=next_capacity;
	return 0;
}

static wm_frame*wm_find_client(wm_state*state,uint32_t client_id){
	for(size_t index=0;index<state->frame_count;index++)
		if(state->frames[index]&&state->frames[index]->alive&&
			state->frames[index]->client_id==client_id)
			return state->frames[index];
	return NULL;
}

static wm_frame*wm_find_frame(wm_state*state,uint32_t id){
	wm_frame*frame=wm_find_client(state,id);
	if(frame)return frame;
	for(size_t index=0;index<state->frame_count;index++)
		if(state->frames[index]&&state->frames[index]->alive&&
			state->frames[index]->frame_id==id)
			return state->frames[index];
	return NULL;
}

static struct wm_configuration_entry*wm_configuration_find(
	wm_state*state,uint32_t id
){
	if(!state||!id)return NULL;
	for(size_t index=0;index<state->configuration_count;index++)
		if(state->configurations[index].id==id)return &state->configurations[index];
	return NULL;
}

static int wm_configuration_reserve(wm_state*state,size_t needed){
	struct wm_configuration_entry*entries;
	size_t capacity;
	if(needed<=state->configuration_capacity)return 0;
	capacity=state->configuration_capacity?state->configuration_capacity*2U:8U;
	while(capacity<needed){
		if(capacity>SIZE_MAX/2U){capacity=needed;break;}
		capacity*=2U;
	}
	if(capacity>SIZE_MAX/sizeof(*entries)){errno=EOVERFLOW;return -1;}
	entries=realloc(state->configurations,capacity*sizeof(*entries));
	if(!entries)return -1;
	memset(entries+state->configuration_capacity,0,
		(capacity-state->configuration_capacity)*sizeof(*entries));
	state->configurations=entries;
	state->configuration_capacity=capacity;
	return 0;
}

static void wm_configuration_remove(wm_state*state,uint32_t id){
	struct wm_configuration_entry*entry;
	if(!(entry=wm_configuration_find(state,id)))return;
	gui_window_configuration_close(&entry->bus);
	*entry=state->configurations[--state->configuration_count];
}

static void wm_configuration_clear(wm_state*state){
	if(!state)return;
	while(state->configuration_count)
		gui_window_configuration_close(
			&state->configurations[--state->configuration_count].bus
		);
	free(state->configurations);
	state->configurations=NULL;
	state->configuration_capacity=0;
}

static bool wm_is_fullscreen(const wm_state*state,wm_window_ref target);
static int wm_transient_index(const wm_state*state,wm_window_ref target);

static int wm_configuration_value(
	wm_state*state,const gui_window_manager_window*window,
	gui_window_configuration*configuration
){
	gui_layout_metrics metrics;
	const char*desktop;
	uint32_t dpi;
	if(!state||!window||!configuration||!window->width||!window->height){
		errno=EINVAL;
		return -1;
	}
	dpi=state->prefs.dpi?:SHELL_PREFS_DPI_DEFAULT;
	/* Keep the published surface bounds current; IME and transient geometry
	 * must never be replaced by the persistent mobile work area. */
	uint32_t content_width=window->width;
	uint32_t content_height=window->height;
	uint32_t layout_width=content_width;
	uint32_t layout_height=content_height;
	if(state->mobile_layout&&!wm_tablet_window_framed(state,window->id)&&
		!(window->flags&WINDOW_STATE_MANAGER)&&
		!wm_is_shell_chrome(window)&&!wm_is_fullscreen(state,(wm_window_ref){window->id,window->birth})&&
		wm_transient_index(state,(wm_window_ref){window->id,window->birth})<0){
		uint32_t persistent_bottom=state->nav_h;
		if(state->output_width)layout_width=state->output_width;
		if(state->output_height>state->status_h+persistent_bottom)
			layout_height=state->output_height-state->status_h-persistent_bottom;
	}
	if(gui_layout_measure(layout_width,layout_height,dpi,&metrics)<0)return -1;
	desktop=state->form_factor==GUI_FORM_FACTOR_TV?"tv":
		state->tablet_layout?"tablet":state->mobile_layout?"phone":"desktop";
	*configuration=(gui_window_configuration){
		.output_generation=state->output_generation,
		.x=window->x,.y=window->y,
		.width=window->width,.height=window->height,
		.content_width=content_width,.content_height=content_height,
		.width_dp=metrics.width_dp,.height_dp=metrics.height_dp,
		.width_class=metrics.width_class,.height_class=metrics.height_class,
		.dpi=dpi,
		.rotation=state->rotation,
	};
	snprintf(configuration->desktop_type,
		sizeof(configuration->desktop_type),"%s",desktop);
	if(window->width==window->height)
		snprintf(configuration->orientation,sizeof(configuration->orientation),"square");
	else if(window->width>window->height)
		snprintf(configuration->orientation,sizeof(configuration->orientation),"landscape");
	else snprintf(configuration->orientation,sizeof(configuration->orientation),"portrait");
	snprintf(configuration->posture,sizeof(configuration->posture),"%s",
		gui_fold_posture_name(wm_fold_selected_posture(state)));
	snprintf(configuration->input,sizeof(configuration->input),"%s",
		state->touch_typing?"touch":state->keyboards?"keyboard":"pointer");
	return 0;
}

static int wm_configuration_update(
	wm_state*state,const gui_window_manager_window*window
){
	struct wm_configuration_entry*entry;
	gui_window_configuration configuration;
	char path[WM_BUS_PATH_MAX+32U];
	int length;
	if(!state||!window||!window->id||
		(window->flags&WINDOW_STATE_MANAGER))return 0;
	if(wm_configuration_value(state,window,&configuration)<0)return -1;
	entry=wm_configuration_find(state,window->id);
	if(entry){
		gui_window_configuration old=entry->bus.current;
		old.revision=0;
		configuration.revision=0;
		if(gui_window_configuration_equal(&old,&configuration)){
			if(!entry->bus.event_pending)return 0;
			configuration.revision=entry->bus.current.revision;
			return gui_window_configuration_publish(&entry->bus,&configuration);
		}
		configuration.revision=++state->configuration_revision;
		return gui_window_configuration_publish(&entry->bus,&configuration);
	}
	if(wm_configuration_reserve(state,state->configuration_count+1U)<0)return -1;
	entry=&state->configurations[state->configuration_count];
	length=snprintf(path,sizeof(path),WM_BUS_PREFIX "%u/windows/%u",
		state->output,window->id);
	if(length<0||(size_t)length>=sizeof(path)){
		errno=ENAMETOOLONG;
		return -1;
	}
	configuration.revision=++state->configuration_revision;
	if(gui_window_configuration_publish_init(
		&entry->bus,state->bus,path,&configuration
	)<0)return -1;
	if((window->owner_uid||window->owner_gid)&&
		gui_window_configuration_set_access(
			/* The manager's effective group is its shell role. */
			&entry->bus,window->owner_uid,(uint32_t)getegid()
		)<0){
		int saved=errno;
		gui_window_configuration_close(&entry->bus);
		errno=saved;
		return -1;
	}
	entry->id=window->id;
	state->configuration_count++;
	return 0;
}

static int wm_configuration_sync(
	wm_state*state,const gui_window_manager_window*windows,uint32_t count
){
	for(size_t index=0;index<state->configuration_count;){
		bool present=false;
		for(uint32_t window_index=0;window_index<count;window_index++)
			if(windows[window_index].id==state->configurations[index].id){
				present=true;break;
			}
		if(present)index++;
		else wm_configuration_remove(state,state->configurations[index].id);
	}
	for(uint32_t index=0;index<count;index++){
		if(wm_configuration_update(state,&windows[index])<0){
			struct wm_configuration_entry*entry=wm_configuration_find(
				state,windows[index].id
			);
			/* A property commit is usable even when event delivery is retrying. */
			if(!entry||!entry->bus.event_pending)return -1;
		}
	}
	return 0;
}

int wm_configuration_test_update(
	wm_state*state,const gui_window_manager_window*window
){
	return wm_configuration_update(state,window);
}

void wm_configuration_test_clear(wm_state*state){
	wm_configuration_clear(state);
}

static bool wm_window_list_has_ref(
	const gui_window_manager_window*windows,uint32_t count,wm_window_ref ref
){
	if(!ref.id||!ref.birth)return false;
	for(uint32_t index=0;index<count;index++)
		if(windows[index].id==ref.id&&windows[index].birth==ref.birth)return true;
	return false;
}

static int wm_minimized_index(const wm_state*state,wm_window_ref ref){
	for(size_t index=0;state&&index<state->minimized_count;index++)
		if(wm_ref_equal(state->minimized_refs[index],ref))return (int)index;
	return -1;
}

static bool wm_minimized_contains(const wm_state*state,wm_window_ref ref){
	return wm_minimized_index(state,ref)>=0;
}

static int wm_minimized_add(wm_state*state,wm_window_ref ref){
	if(!state){errno=EINVAL;return -1;}
	if(!ref.id||!ref.birth){errno=EINVAL;return -1;}
	if(wm_minimized_contains(state,ref))return 0;
	if(state->minimized_count>=WM_MINIMIZED_MAX){errno=ENOSPC;return -1;}
	state->minimized_refs[state->minimized_count++]=ref;
	return 0;
}

static bool wm_minimized_remove(wm_state*state,wm_window_ref ref){
	int index=wm_minimized_index(state,ref);
	if(index<0)return false;
	state->minimized_refs[index]=state->minimized_refs[--state->minimized_count];
	return true;
}

static int wm_minimize_window(wm_state*state,uint32_t id){
	gui_window_manager_window window;
	if(!state){errno=EINVAL;return -1;}
	if(gui_window_client_manager_window(&state->manager,WINDOW_QUERY_BY_ID,0,id,0,&window)<0)return -1;
	wm_window_ref ref={id,window.birth};
	if(wm_minimized_contains(state,ref))
		return wm_manager_set_visible(state,id,false);
	if(wm_minimized_add(state,ref)<0)return -1;
	if(wm_manager_set_visible(state,id,false)<0){
		int saved=errno;
		(void)wm_minimized_remove(state,ref);
		errno=saved;
		return -1;
	}
	return 0;
}

int wm_reveal_window(wm_state*state,uint32_t id,uint32_t capability,wm_reveal*before){
	gui_window_manager_window window;
	uint32_t flags;
	wm_frame*frame;
	*before=(wm_reveal){0};
	/* One on its way out is still seen: what counts is what becomes of it. */
	if(state->transition.active&&state->transition.target.id==id)wm_transition_finish(state,true);
	if(gui_window_client_manager_window(&state->manager,WINDOW_QUERY_BY_ID,0,id,0,&window)<0)return -1;
	if(!wm_list_window(state,&window,false,&flags)||id==state->shell_window_id||
		id==state->apps_launcher_id||id==state->ime_window_id){errno=ENOENT;return -1;}
	if((window.capabilities&capability)!=capability){errno=ENOTSUP;return -1;}
	*before=(wm_reveal){
		.window={id,window.birth},
		.hidden=!(flags&WINDOW_STATE_VISIBLE),
		.minimized=(flags&WM_WINDOW_FLAG_MINIMIZED)!=0,
	};
	if((frame=wm_find_frame(state,id)))return wm_frame_restore(state,frame);
	if(before->hidden&&wm_manager_set_visible(state,id,true)<0)return -1;
	(void)wm_minimized_remove(state,before->window);
	if(before->hidden&&window.activity&&!window_activity_draws(window.activity))
		(void)wm_sync_activity(state);
	return 0;
}

void wm_reveal_undo(wm_state*state,const wm_reveal*before){
	int saved=errno;
	wm_frame*frame;
	if(before->window.id){
		if((frame=wm_find_frame(state,before->window.id))){
			if(before->hidden)(void)wm_frame_set_visible(state,frame,false);
			frame->minimized=before->minimized;
		}else{
			if(before->hidden)(void)wm_manager_set_visible(state,before->window.id,false);
			if(before->minimized)(void)wm_minimized_add(state,before->window);
		}
	}
	errno=saved;
}

static int wm_restore_or_minimize_window(wm_state*state,uint32_t id){
	gui_window_manager_window window;
	bool was_visible;
	if(!state){errno=EINVAL;return -1;}
	if(gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,id,0,&window
	)<0)return -1;
	wm_window_ref ref={id,window.birth};
	if(wm_minimized_contains(state,ref)){
		if(wm_manager_set_visible(state,id,true)<0)return -1;
		if(wm_manager_activate(state,id,true)<0){
			int saved=errno;
			(void)wm_manager_set_visible(state,id,false);
			errno=saved;
			return -1;
		}
		(void)wm_minimized_remove(state,ref);
		return WM_RESTORE_RESULT_RESTORED;
	}
	was_visible=(window.flags&WINDOW_STATE_VISIBLE)!=0;
	if(window.flags&WINDOW_STATE_FOCUSED){
		if(wm_minimized_add(state,ref)<0)return -1;
		if(wm_manager_set_visible(state,id,false)<0){
			int saved=errno;
			(void)wm_minimized_remove(state,ref);
			errno=saved;
			return -1;
		}
		return WM_RESTORE_RESULT_MINIMIZED;
	}
	if(!was_visible&&wm_manager_set_visible(state,id,true)<0)return -1;
	if(wm_manager_activate(state,id,true)<0){
		int saved=errno;
		if(!was_visible)(void)wm_manager_set_visible(state,id,false);
		errno=saved;
		return -1;
	}
	return WM_RESTORE_RESULT_RESTORED;
}

int wm_dispatch_frame_request(wm_state*state,uint32_t type,uint32_t id){
	wm_frame*frame;
	if(!state){errno=EINVAL;return -1;}
	if(type<WM_FRAME_REQUEST_MINIMIZE||type>WM_FRAME_REQUEST_RESTORE_OR_MINIMIZE){
		errno=EINVAL;
		return -1;
	}
	if(!(frame=wm_find_frame(state,id))){
		/* A phone's windows have no frame: one minimized plays its close animation first. */
		if(type==WM_FRAME_REQUEST_MINIMIZE&&state->mobile_layout){
			gui_window_manager_window window;
			if(wm_transitions_enabled(state)&&
				gui_window_client_manager_window(
					&state->manager,WINDOW_QUERY_BY_ID,0,id,0,&window
				)==0&&wm_transition_start_close(state,&window))
				return 0;
			return wm_manager_set_visible(state,id,false);
		}
		if(type==WM_FRAME_REQUEST_MINIMIZE)return wm_minimize_window(state,id);
		if(type==WM_FRAME_REQUEST_RESTORE_OR_MINIMIZE)
			return wm_restore_or_minimize_window(state,id);
		errno=ENOENT;
		return -1;
	}
	if(type==WM_FRAME_REQUEST_MINIMIZE)return wm_frame_minimize(state,frame);
	if(type==WM_FRAME_REQUEST_TOGGLE_MAXIMIZE)return wm_frame_toggle_maximize(state,frame);
	if(type==WM_FRAME_REQUEST_RESTORE_OR_MINIMIZE)
		return wm_frame_restore_or_minimize(state,frame);
	switch(type){
	case WM_FRAME_REQUEST_SNAP_LEFT:
		return wm_frame_toggle_snap(state,frame,WM_FRAME_SNAP_LEFT);
	case WM_FRAME_REQUEST_SNAP_RIGHT:
		return wm_frame_toggle_snap(state,frame,WM_FRAME_SNAP_RIGHT);
	case WM_FRAME_REQUEST_SNAP_TOP_LEFT:
		return wm_frame_toggle_snap(state,frame,WM_FRAME_SNAP_TOP_LEFT);
	case WM_FRAME_REQUEST_SNAP_TOP_RIGHT:
		return wm_frame_toggle_snap(state,frame,WM_FRAME_SNAP_TOP_RIGHT);
	case WM_FRAME_REQUEST_SNAP_BOTTOM_LEFT:
		return wm_frame_toggle_snap(state,frame,WM_FRAME_SNAP_BOTTOM_LEFT);
	case WM_FRAME_REQUEST_SNAP_BOTTOM_RIGHT:
		return wm_frame_toggle_snap(state,frame,WM_FRAME_SNAP_BOTTOM_RIGHT);
	default:
		errno=EINVAL;
		return -1;
	}
}

int wm_authorize_window_request(
	wm_state*state,int32_t owner_pid,const ipcbus_message*message
){
	gui_window_manager_window shell;
	if(!state||!message){errno=EINVAL;return -1;}
	if(owner_pid==message->tgid||message->tgid==(int32_t)getpid())return 0;
	/* The attached shell keeps its authority while its surface does not cover the output. */
	if(wm_trust_shell(state,message))return 0;
	if(!state->shell_window_id||gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,state->shell_window_id,0,&shell
	)<0){
		errno=EPERM;
		return -1;
	}
	if(shell.owner_pid==message->tgid)return 0;
	errno=EPERM;
	return -1;
}

static bool wm_frame_request_authorized(
	wm_state*state,const wm_frame*frame,const ipcbus_message*message
){
	if(!state||!frame||!message)return false;
	return wm_authorize_window_request(state,frame->owner_pid,message)==0;
}

int wm_dispatch_frame_request_as(
	wm_state*state,uint32_t type,uint32_t id,const ipcbus_message*message
){
	wm_frame*frame;
	gui_window_manager_window window;
	if(!state||!message){errno=EINVAL;return -1;}
	frame=wm_find_frame(state,id);
	if(!frame&&type==WM_FRAME_REQUEST_MINIMIZE&&state->mobile_layout){
		if(gui_window_client_manager_window(
			&state->manager,WINDOW_QUERY_BY_ID,0,id,0,&window
		)<0)return -1;
		if(wm_authorize_window_request(state,window.owner_pid,message)<0)return -1;
		return wm_dispatch_frame_request(state,type,id);
	}
	if(!frame){errno=ENOENT;return -1;}
	if(!wm_frame_request_authorized(state,frame,message)){
		errno=EPERM;
		return -1;
	}
	return wm_dispatch_frame_request(state,type,id);
}

static int wm_cycle_frame(wm_state*state,const wm_frame*current){
	size_t start=state->frame_count;
	for(size_t index=0;index<state->frame_count;index++)
		if(state->frames[index]==current){start=index;break;}
	if(start>=state->frame_count)return 0;
	for(size_t step=1;step<=state->frame_count;step++){
		wm_frame*next=state->frames[(start+step)%state->frame_count];
		if(!next||next==current||!next->alive||!next->visible||next->minimized)
			continue;
		if(wm_manager_activate(state,next->client_id,true)<0)return -1;
		if(wm_restack_frame(state,next)==0)
			state->raised_focus_id=next->client_id;
		return 0;
	}
	return 0;
}

/*
 * The shell only receives key events while it holds keyboard focus, so its
 * window shortcuts stop working the moment an application is focused. Run the
 * window ones here, where every key arrives as a global copy, and act only
 * when a managed client is focused so a shortcut is never handled twice.
 */
/*
 * Desktop switching belongs to the manager, not the shell: the shortcut has to
 * work while any window is focused, and the shell only ever saw its own keys.
 *
 * The compositor hands desktops back in its own order, which is not the order
 * the shell labels its tabs in - the shell sorts them by id. Sorting here too
 * is what makes Meta+2 land on the desktop labelled 2 rather than on whichever
 * one the compositor happens to enumerate second.
 */
static int wm_desktop_list(
	wm_state*state,uint32_t*ids,unsigned capacity,unsigned*count,unsigned*active
){
	gui_window_desktop desktop;
	unsigned found=0,current=0;
	for(unsigned probe=0;found<capacity;probe++){
		if(gui_window_client_desktop_get_index(
			&state->manager,probe,&desktop
		)<0){
			if(errno==ENOENT)break;
			return -1;
		}
		if(desktop.active)current=desktop.id;
		ids[found++]=desktop.id;
	}
	for(unsigned index=1;index<found;index++){
		uint32_t key=ids[index];
		unsigned position=index;
		while(position&&ids[position-1U]>key)
			ids[position]=ids[position-1U],position--;
		ids[position]=key;
	}
	*count=found;
	*active=0;
	for(unsigned index=0;index<found;index++)
		if(ids[index]==current)*active=index;
	return 0;
}

static int wm_activate_desktop_index(wm_state*state,unsigned index){
	uint32_t ids[WM_DESKTOP_LIST_MAX];
	unsigned count=0,active=0;
	if(wm_desktop_list(state,ids,WM_DESKTOP_LIST_MAX,&count,&active)<0)return -1;
	if(index>=count||index==active)return 0;
	return gui_window_client_desktop_activate(&state->manager,ids[index]);
}

static int wm_cycle_desktop(wm_state*state,bool forward){
	uint32_t ids[WM_DESKTOP_LIST_MAX];
	unsigned count=0,active=0;
	if(wm_desktop_list(state,ids,WM_DESKTOP_LIST_MAX,&count,&active)<0)return -1;
	if(count<2U)return 0;
	active=forward?(active+1U)%count:(active+count-1U)%count;
	return gui_window_client_desktop_activate(&state->manager,ids[active]);
}

/*
 * A maximised window hides the dock, which leaves the applications out of
 * reach. Pushing the pointer against the bottom edge asks the shell for its
 * launcher - the same applications, on a surface that floats above the
 * maximised window. The request is armed once per approach so holding the
 * pointer there does not toggle it repeatedly.
 */
void wm_note_bottom_edge(wm_state*state,int64_t global_y){
	bool inside;
	if(!state||!state->output_height)return;
	if(state->kiosk.active||state->locked||state->output_locked)return;
	inside=global_y>=(int64_t)state->output_height-WM_BOTTOM_EDGE_REVEAL;
	if(!inside){
		state->bottom_edge_armed=true;
		return;
	}
	if(!state->bottom_edge_armed)return;
	state->bottom_edge_armed=false;
	for(size_t index=0;index<state->frame_count;index++){
		const wm_frame*frame=state->frames[index];
		if(!frame||!frame->alive||!frame->visible||!frame->maximized)continue;
		wm_navigation_publish(state,WM_NAV_ACTION_HOME,0);
		state->changes|=WM_CHANGE_LAUNCHER;
		return;
	}
}

static int wm_target_focus_serial(wm_state*state,uint32_t id,uint64_t*serial);
static void wm_switch_application(wm_state*state,uint32_t focused);
static void wm_close_application(wm_state*state,uint32_t focused);

int wm_handle_global_key(wm_state*state,const struct window_event*event){
	wm_frame*frame;
	uint16_t code;
	if(!state||!event){errno=EINVAL;return -1;}
	code=(uint16_t)event->input.input_code;
	switch(code){
	case KEY_LEFTALT:
	case KEY_RIGHTALT:
		state->alt_pressed=event->input.input_value!=0;
		if(!state->alt_pressed)state->switch_count=0;
		return 0;
	case KEY_LEFTMETA:
	case KEY_RIGHTMETA:
		state->meta_pressed=event->input.input_value!=0;
		return 0;
	case KEY_LEFTCTRL:
	case KEY_RIGHTCTRL:
		state->ctrl_pressed=event->input.input_value!=0;
		return 0;
	default:break;
	}
	if(state->kiosk.active||state->locked||state->output_locked)return 0;
	if(event->input.input_value!=1)return 0;
	if(state->modal_id)return 0;
	if(wm_effective_mode(state)==SHELL_PREFS_MODE_WATCH&&state->shell_window_id){
		gui_watch_focus_action action;
		uint64_t focus_serial;
		if(gui_watch_focus_action_for_key(
			state->prefs.watch_input,(uint16_t)code,event->input.input_value,&action
		)==0&&action!=GUI_WATCH_FOCUS_NONE){
			if(wm_target_focus_serial(state,state->shell_window_id,&focus_serial)<0)return 0;
			(void)gui_window_client_manager_inject_key(
				&state->manager,state->shell_window_id,focus_serial,code,true,++state->cookie
			);
			(void)gui_window_client_manager_inject_key(
				&state->manager,state->shell_window_id,focus_serial,code,false,++state->cookie
			);
			return 0;
		}
	}
	/* Switching desktops does not depend on which window has focus. */
	if(state->meta_pressed&&code>=KEY_1&&code<=KEY_8)
		return wm_activate_desktop_index(state,(unsigned)(code-KEY_1));
	if(state->ctrl_pressed&&state->alt_pressed&&
		(code==KEY_LEFT||code==KEY_RIGHT))
		return wm_cycle_desktop(state,code==KEY_RIGHT);
	/*
	 * The launcher belongs to the shell, which only sees keys while it holds
	 * focus. Count the request here instead and tell the subscribers; the
	 * shell reads the count from the activity status.
	 */
	/* A remote's Home is the only way back from a television's one task. */
	if(code==KEY_MENU||(code==KEY_SPACE&&state->meta_pressed)||
		(code==KEY_HOMEPAGE&&state->form_factor==GUI_FORM_FACTOR_TV)){
		wm_navigation_publish(state,WM_NAV_ACTION_HOME,0);
		state->changes|=WM_CHANGE_LAUNCHER;
		return 0;
	}
	if(!(event->flags&WINDOW_EVENT_HAS_TARGET))return 0;
	frame=wm_find_client(state,event->window_id);
	/* An application without a frame can be left and closed all the same. */
	if(state->mobile_layout&&code==KEY_TAB&&state->alt_pressed){
		wm_switch_application(state,event->window_id);
		return 0;
	}
	if(state->mobile_layout&&!frame&&code==KEY_Q&&state->meta_pressed){
		wm_close_application(state,event->window_id);
		return 0;
	}
	if(wm_tablet_unframed(state)&&state->meta_pressed&&
		(code==KEY_LEFT||code==KEY_RIGHT||code==KEY_UP||code==KEY_DOWN)){
		if(event->window_id!=state->shell_window_id&&wm_tablet_key(state,event->window_id,code)<0)
			aux_log(AUX_LOG_WARN,"window-manager","place window %u by key: %s",event->window_id,strerror(errno));
		return 0;
	}
	if(!frame)return 0;
	if(code==KEY_TAB&&state->alt_pressed)return wm_cycle_frame(state,frame);
	if(!state->meta_pressed)return 0;
	if(!wm_state_allows_frames(state)&&(code==KEY_LEFT||code==KEY_RIGHT||
		code==KEY_UP||code==KEY_DOWN))return 0;
	switch(code){
	case KEY_Q:
		return wm_frame_close(state,frame);
	case KEY_LEFT:return wm_frame_toggle_snap(state,frame,WM_FRAME_SNAP_LEFT);
	case KEY_RIGHT:return wm_frame_toggle_snap(state,frame,WM_FRAME_SNAP_RIGHT);
	case KEY_UP:
		if(frame->snap==WM_FRAME_SNAP_LEFT)
			return wm_frame_toggle_snap(state,frame,WM_FRAME_SNAP_TOP_LEFT);
		if(frame->snap==WM_FRAME_SNAP_RIGHT)
			return wm_frame_toggle_snap(state,frame,WM_FRAME_SNAP_TOP_RIGHT);
		return wm_frame_toggle_maximize(state,frame);
	case KEY_DOWN:
		if(frame->snap==WM_FRAME_SNAP_LEFT)
			return wm_frame_toggle_snap(state,frame,WM_FRAME_SNAP_BOTTOM_LEFT);
		if(frame->snap==WM_FRAME_SNAP_RIGHT)
			return wm_frame_toggle_snap(state,frame,WM_FRAME_SNAP_BOTTOM_RIGHT);
		return wm_frame_restore_or_minimize(state,frame);
	default:return 0;
	}
}

int wm_watch_route_axis(wm_state*state,const struct window_event*event){
	gui_watch_focus_action action;
	uint16_t code;
	uint64_t focus_serial;
	if(!state||!event||wm_effective_mode(state)!=SHELL_PREFS_MODE_WATCH||
		!state->shell_window_id)return 0;
	if(gui_watch_focus_action_for_axis(
		state->prefs.watch_input,(uint16_t)event->input.input_code,
		event->input.input_value,&action
	)<0||action==GUI_WATCH_FOCUS_NONE)return 0;
	if(wm_target_focus_serial(state,state->shell_window_id,&focus_serial)<0)return 0;
	code=action==GUI_WATCH_FOCUS_PREVIOUS?KEY_UP:KEY_DOWN;
	if(gui_window_client_manager_inject_key(
		&state->manager,state->shell_window_id,focus_serial,code,true,++state->cookie
	)<0||gui_window_client_manager_inject_key(
		&state->manager,state->shell_window_id,focus_serial,code,false,++state->cookie
	)<0)return -1;
	return 1;
}

bool wm_is_frame_window(const wm_state*state,uint32_t id){
	for(size_t index=0;index<state->frame_count;index++)
		if(state->frames[index]&&state->frames[index]->alive&&
			state->frames[index]->frame_id==id)return true;
	return false;
}

static bool wm_is_fullscreen(const wm_state*state,wm_window_ref target){
	for(size_t index=0;index<state->fullscreen_count;index++)
		if(wm_ref_equal(state->fullscreen_refs[index],target))return true;
	return false;
}

bool wm_window_is_fullscreen(const wm_state*state,uint32_t id,uint64_t birth){
	if(!state||!id)return false;
	return wm_is_fullscreen(state,(wm_window_ref){id,birth});
}

int wm_exit_fullscreen_window(wm_state*state,uint32_t id){
	gui_window_manager_window window;
	bool found=false;
	if(!state||!id||(state->kiosk.active&&state->kiosk.window_id==id))return 0;
	for(size_t index=0;index<state->fullscreen_count;){
		if(state->fullscreen_refs[index].id==id){
			state->fullscreen_refs[index]=state->fullscreen_refs[--state->fullscreen_count];
			found=true;
		}else index++;
	}
	if(!found)return 0;
	if(gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,id,0,&window
	)==0){
		(void)wm_apply_mobile_inset(state,&window);
	}
	(void)wm_gesture_apply_regions(state);
	state->changes|=WM_CHANGE_WINDOWS;
	return 1;
}

bool wm_state_cutout_extended(const wm_state*state,uint32_t id){
	for(size_t index=0;state&&index<state->cutout_extend_count;index++)
		if(state->cutout_extend_ids[index]==id)return true;
	return false;
}

/* This process's own windows: its frames, previews and cursor. */
static bool wm_is_manager_window(const gui_window_manager_window*window,const char*title){
	return (!window->owner_uid||window->owner_pid==getpid()||(window->flags&WINDOW_STATE_MANAGER))&&
		!strcmp(window->title,title);
}

/* The titles that mark system chrome, each only from who puts up such a window. */
static bool wm_has_chrome_title(const gui_window_manager_window*window){
	static const char*const system[]={
		"System request","Notifications","Lock Screen","Apps Launcher","Quick Settings","Session","FPS Counter","Boot Menu",
	};
	for(size_t index=0;index<sizeof(system)/sizeof(*system);index++)
		if(wm_is_system_window(window,system[index]))return true;
	return wm_is_manager_window(window,WM_RESIZE_PREVIEW_TITLE)||
		wm_is_manager_window(window,"Pointer Cursor");
}

bool wm_is_shell_chrome(const gui_window_manager_window*window){
	if(!window)return false;
	return window->role==WINDOW_ROLE_SHELL||window->role==WINDOW_ROLE_IME||
		wm_is_manager_window(window,"Window Frame")||wm_is_manager_window(window,"Kiosk Cover")||
		wm_has_chrome_title(window);
}

/* The kernel grants the shell role to the session's services alone; a title by itself is anyone's. */
bool wm_is_system_window(const gui_window_manager_window*window,const char*title){
	return window&&(window->role==WINDOW_ROLE_SHELL||!window->owner_uid)&&!strcmp(window->title,title);
}

/* A lock screen the user has unlocked, still seen on its way out. */
static bool wm_window_leaving(const wm_state*state,const gui_window_manager_window*window){
	return state->lock_leaving.id==window->id&&state->lock_leaving.birth==window->birth;
}

/* A shown lock screen or boot menu, which keeps the focus and input from what is behind it. */
bool wm_window_holds_screen(const wm_state*state,const gui_window_manager_window*window){
	return window&&(window->flags&WINDOW_STATE_VISIBLE)&&!wm_window_leaving(state,window)&&
		(wm_is_system_window(window,"Lock Screen")||wm_is_system_window(window,"Boot Menu"));
}

bool wm_send_input_authorized(
	const gui_window_manager_window*shell,pid_t caller_tgid,uint8_t caller_role
){
	return shell&&shell->id&&caller_tgid>0&&caller_role==AUX_ROLE_SERVICE&&
		shell->owner_pid==caller_tgid&&
		shell->role==WINDOW_ROLE_SHELL&&shell->birth&&
		(shell->flags&WINDOW_STATE_VISIBLE)&&
		!strcmp(shell->title,"Desktop Shell");
}

static bool wm_touchpad_input_authorized(
	const wm_state*state,const gui_window_manager_window*shell,
	const ipcbus_message*message
){
	/* A phone shell is a trusted service broker, but does not own this WM's shell. */
	if(!state||!shell||!message||!shell->id||!shell->birth||
		!(shell->flags&WINDOW_STATE_VISIBLE)||shell->role!=WINDOW_ROLE_SHELL||
		strcmp(shell->title,"Desktop Shell"))return false;
	if(wm_trust_shell((wm_state*)state,message))return true;
	if(wm_send_input_authorized(shell,message->tgid,message->role))return true;
	if(wm_trust_touchpad(state,message))return true;
	return false;
}

/* What moves windows about or takes their input does nothing behind a lock, a system modal or a kiosk. */
static int wm_desktop_refusal(const wm_state*state){
	if(state->locked||state->output_locked||state->modal_id)return EBUSY;
	return state->kiosk.active?EPERM:0;
}

/* Under one of those, what it rests on is not to be hidden, shown or robbed of input either. */
static int wm_window_refusal(const wm_state*state,uint32_t id){
	int refused=wm_desktop_refusal(state);
	if(id==state->modal_id||id==state->lock_id||id==state->ime_window_id||
		(state->kiosk_cover&&id==aux_lv_window_id(state->kiosk_cover))||
		(state->kiosk.active&&(id==state->kiosk.window_id||id==state->shell_window_id)))return refused;
	return 0;
}

/* A grabbed touchpad reaches no seat, so none is left grabbed once the desktop is restricted. */
static void wm_touchpad_forget(struct wm_touchpad_grab*grab){
	if(grab->held)close(grab->pidfd);
	*grab=(struct wm_touchpad_grab){0};
}

static int wm_touchpad_set(wm_state*state,const struct wm_touchpad_grab*grab,bool grabbed){
	return gui_window_client_manager_touchpad(
		&state->manager,grab->bustype,grab->vendor,grab->product,grab->version,grabbed
	);
}

/* Let go in the kernel, the record kept for when the restriction ends. One which fails is tried again. */
static void wm_touchpad_suspend(wm_state*state){
	for(size_t index=0;index<WM_TOUCHPAD_GRAB_MAX;index++){
		struct wm_touchpad_grab*grab=&state->touchpad_grabs[index];
		if(!grab->held||grab->suspended)continue;
		if(!wm_touchpad_set(state,grab,false))grab->suspended=true;
		else if(errno==ENOENT)wm_touchpad_forget(grab);
		else aux_log(AUX_LOG_WARN,"window-manager","release the touchpad: %s",strerror(errno));
	}
}

void wm_touchpad_sync(wm_state*state){
	if(wm_desktop_refusal(state)){wm_touchpad_suspend(state);return;}
	for(size_t index=0;index<WM_TOUCHPAD_GRAB_MAX;index++){
		struct wm_touchpad_grab*grab=&state->touchpad_grabs[index];
		if(!grab->held||!grab->suspended)continue;
		/* One which cannot be taken yet is tried again at the next event. */
		if(!wm_pidfd_alive(grab->pidfd))wm_touchpad_forget(grab);
		else if(!wm_touchpad_set(state,grab,true))grab->suspended=false;
		else if(errno==ENOENT)wm_touchpad_forget(grab);
	}
}

static struct wm_touchpad_grab*wm_touchpad_find(
	wm_state*state,uint32_t bustype,uint32_t vendor,uint32_t product,uint32_t version
){
	for(size_t index=0;index<WM_TOUCHPAD_GRAB_MAX;index++){
		struct wm_touchpad_grab*grab=&state->touchpad_grabs[index];
		if(grab->held&&grab->bustype==bustype&&grab->vendor==vendor&&
			grab->product==product&&grab->version==version)return grab;
	}
	return NULL;
}

bool wm_is_global_chrome(const gui_window_manager_window*window){
	if(!window)return false;
	return window->role==WINDOW_ROLE_SHELL||window->role==WINDOW_ROLE_IME||wm_has_chrome_title(window);
}

#define WM_KIOSK_COVER_TITLE "Kiosk Cover"

static bool wm_is_desktop_shell_surface(
	const wm_state*state,const gui_window_manager_window*window
);

/* A black surface of the manager's own: it stays whatever becomes of the shell or the program. */
static void wm_kiosk_cover_close(wm_state*state){
	if(state->kiosk_cover)aux_lv_window_destroy(state->kiosk_cover);
	state->kiosk_cover=NULL;
}

/*
 * Made while a kiosk is on, and anew for an output of another size or a surface
 * which is gone, before the old one goes. It counts only once it is shown.
 */
static int wm_kiosk_cover_sync(wm_state*state){
	gui_window_info info;
	if(!state->kiosk.active){wm_kiosk_cover_close(state);return 0;}
	if(state->kiosk_cover&&state->kiosk_cover_width==state->output_width&&
		state->kiosk_cover_height==state->output_height&&
		!gui_window_client_get_info(aux_lv_window_client(state->kiosk_cover),&info))return 0;
	const struct aux_lv_window_create options={
		.output=state->output,.width=state->output_width,.height=state->output_height,
		.dpi=state->prefs.dpi,.title=WM_KIOSK_COVER_TITLE,
		.disable_keypad=true,.disable_cursor=true,.no_keyboard_focus=true,
	};
	aux_lv_window*cover=aux_lv_window_create(&options);
	if(!cover)return -1;
	lv_obj_t*screen=(lv_obj_t*)aux_lv_window_screen(cover);
	if(screen){
		lv_obj_set_style_bg_color(screen,lv_color_black(),0);
		lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
	}
	/* Drawn and sent now: nothing may wait for the next turn of the loop behind an uncovered output. */
	lv_refr_now(aux_lv_window_display(cover));
	/* The old one, of whatever size, goes only once the new one is shown and on top. */
	if(aux_lv_window_present_full(cover)<0||gui_window_client_restack(
		aux_lv_window_client(cover),WINDOW_RESTACK_RAISE,++state->cookie
	)<0){
		int saved=errno;
		aux_lv_window_destroy(cover);
		errno=saved;
		return -1;
	}
	wm_kiosk_cover_close(state);
	state->kiosk_cover=cover;
	state->kiosk_cover_width=state->output_width;
	state->kiosk_cover_height=state->output_height;
	return 0;
}

static int wm_manager_restack(wm_state*state,uint32_t id);

/* The cover is raised, then what is to be seen over it. */
static int wm_kiosk_stack(wm_state*state){
	uint32_t above=state->kiosk.window_id?:state->kiosk_shows_shell?state->shell_window_id:0;
	if(gui_window_client_restack(
		aux_lv_window_client(state->kiosk_cover),WINDOW_RESTACK_RAISE,++state->cookie
	)<0)return -1;
	/* What does not come over the cover is merely not seen. */
	if(above)(void)wm_manager_restack(state,above);
	return 0;
}

static bool wm_kiosk_window_allowed(
	const wm_state*state,const gui_window_manager_window*window
){
	if(!state||!state->kiosk.active||!window)return true;
	if(wm_kiosk_policy_allows(&state->kiosk,window->id,window->birth)||
		(window->flags&WINDOW_STATE_MANAGER)||wm_is_manager_window(window,WM_KIOSK_COVER_TITLE)||
		wm_is_manager_window(window,"Pointer Cursor"))return true;
	/* With no program yet, only its shell's report may be over the cover. */
	if(!state->kiosk.window_id)
		return state->kiosk_shows_shell&&wm_is_desktop_shell_surface(state,window);
	/* The focused kiosk app may still use the system keyboard. */
	return window->role==WINDOW_ROLE_IME;
}

/* Another client may have the id of the kiosk window by now, so its birth is looked at. */
bool wm_kiosk_takes_input(wm_state*state,uint32_t id){
	gui_window_manager_window window;
	if(!state||!state->kiosk.active||!id||id==WINDOW_UAPI_ID_AUTO)return true;
	return gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,id,0,&window
	)==0&&wm_kiosk_window_allowed(state,&window);
}

static bool wm_kiosk_allows_window(wm_state*state,uint32_t id){
	gui_window_manager_window window;
	if(!state||!state->kiosk.active)return true;
	return id==state->kiosk.window_id&&gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,id,0,&window
	)==0&&wm_kiosk_policy_allows(&state->kiosk,window.id,window.birth);
}

static void wm_kiosk_record_hidden(
	wm_state*state,wm_window_ref target,bool visible,bool fullscreen
){
	if(!state||!target.id||!target.birth||!state->kiosk_hidden)return;
	if(state->kiosk_hidden_count>=state->kiosk_hidden_capacity)return;
	for(size_t index=0;index<state->kiosk_hidden_count;index++)
		if(wm_ref_equal(state->kiosk_hidden[index].target,target))return;
	state->kiosk_hidden[state->kiosk_hidden_count++]=(struct wm_kiosk_hidden_window){
		.target=target,.visible=visible,.fullscreen=fullscreen,
	};
}

static bool wm_is_desktop_shell_surface(
	const wm_state*state,const gui_window_manager_window*window
){
	return state&&window&&window->role==WINDOW_ROLE_SHELL&&
		!strcmp(window->title,"Desktop Shell")&&
		window->x==0&&window->y==0&&window->width==state->output_width&&
		window->height==state->output_height;
}

static int wm_select_shell_window(
	wm_state*state,uint32_t window_id,int32_t owner_pid,uint64_t birth,bool shown
){
	if(!state){errno=EINVAL;return -1;}
	if(state->shell_window_id==window_id&&state->shell_owner_pid==owner_pid&&
		state->shell_window_birth==birth&&state->shell_window_shown==shown)return 0;
	if(wm_state_reset_workarea(state)<0)return -1;
	state->shell_window_id=window_id;
	state->shell_owner_pid=window_id?owner_pid:0;
	state->shell_window_birth=window_id?birth:0;
	state->shell_window_role=window_id?WINDOW_ROLE_SHELL:WINDOW_ROLE_NONE;
	state->shell_window_shown=window_id&&shown;
	return 0;
}

static bool wm_ime_wanted(const wm_state*state){
	return state->ime_visible&&(state->ime_requested||!state->keyboards);
}

static bool wm_ime_visible_now(const wm_state*state){
	if(!wm_ime_wanted(state))return false;
	/* Hold IME reveal until an open zoom targeting the same window lands. */
	if(state->transition.active&&!state->transition.closing&&
		state->transition.target.id==state->ime_target&&
		state->transition.target.birth==state->ime_target_birth)
		return false;
	return true;
}

/* The identity, not the title: a title is translated, and the program's to change. */
static bool wm_window_is_terminal(const gui_window_manager_window *window)
{
	static const char *const terminals[] = {
		"terminal", "org.auxiliaryos.terminal", "uefi-shell",
	};

	if (!window)
		return false;
	for (size_t index = 0; index < sizeof(terminals) / sizeof(*terminals); index++)
		if (!strcmp(window->application, terminals[index]))
			return true;
	return false;
}

static uint32_t wm_ime_height_for(const wm_state *state, bool terminal)
{
	uint32_t dp = terminal ? 266U : 228U;
	uint32_t h;

	if (!state)
		return 0;
	/* The shell sizes a television's keyboard at its ten-foot density. */
	h = shell_prefs_scale(dp, state->form_factor == GUI_FORM_FACTOR_TV ?
				  wm_tv_ui_dpi(state) : state->prefs.dpi);
	if (state->output_height && h > (state->output_height * 42U) / 100U)
		h = (state->output_height * 42U) / 100U;
	return h;
}

/* Whether the shell is not told the form factor of a panel, see wm_fold_publish, and goes by its shape. */
static bool wm_shell_untold(const wm_state*state){
	return state->fold_property<0&&!state->hinge_path[0]&&(!state->display_info.touch||
		(state->output_features&WINDOW_FEATURE_EXTERNAL_OUTPUT)||(!state->display_info.physical_size&&
		state->display_info.firmware_form_factor==WINDOW_FORM_FACTOR_UNKNOWN));
}

/* The desktop layout comes back: the windows there are get frames now, but are not new. */
static void wm_note_unframed(wm_state*state){
	gui_window_manager_status status;
	gui_window_manager_window window;
	if(gui_window_client_manager_status(&state->manager,&status)<0)return;
	for(uint32_t index=0;index<status.window_count;index++)
		if(gui_window_client_manager_window(&state->manager,0,index,0,0,&window)==0&&
			window.birth>state->unframed_birth)state->unframed_birth=window.birth;
}

static void wm_recompute_layout(wm_state*state){
	gui_display_info info;
	gui_watch_display watch_display;
	shell_prefs_mode mode;
	uint32_t status,nav,gap;
	shell_prefs prefs;
	bool unframed;
	if(!state)return;
	unframed=state->mobile_layout;
	mode=state->mode_set?state->output_mode:state->prefs.mode;
	prefs=state->prefs;
	if(shell_prefs_mode_is_car(mode)&&prefs.dpi<160U)prefs.dpi=160U;
	state->watch_policy=(gui_watch_policy){0};
	if(mode==SHELL_PREFS_MODE_WATCH){
		watch_display=(gui_watch_display){
			.width=state->output_width,.height=state->output_height,
			.dpi=state->prefs.dpi,.shape=state->prefs.watch_shape,
			.input=state->prefs.watch_input,
		};
		(void)gui_watch_policy_prepare(
			&watch_display,&(gui_rect){
				.width=state->output_width,.height=state->output_height,
			},state->output_generation,&state->watch_policy
		);
	}
	info=state->display_info;
	info.width=state->output_width;
	info.height=state->output_height;
	info.dpi=state->output_dpi;
	info.posture=state->hinge_selection;
	state->display_info=info;
	state->form_factor=gui_form_factor_select(
		gui_tv_resolve_mode(mode,state->output_features,info.firmware_form_factor),
		&state->display_info
	);
	gui_form_factor_policy_init(&state->form_policy,state->form_factor);
	/* Without decorations one task fills the screen at a time; a television has no bars either. */
	state->mobile_layout=!state->form_policy.decorations;
	state->tablet_layout=state->form_factor==GUI_FORM_FACTOR_TABLET;
	/* Under a shell that shows its desktop there, a window without a frame could not be closed. */
	if(state->tablet_layout&&mode==SHELL_PREFS_MODE_AUTO&&wm_shell_untold(state)&&
		!shell_prefs_mode_is_mobile(mode,state->output_width,state->output_height))
		state->mobile_layout=false;
	if(unframed&&!state->mobile_layout)wm_note_unframed(state);
	if(!state->tablet_layout)
		for(size_t index=0;index<state->frame_count;index++)
			if(state->frames[index])state->frames[index]->floating=false;
	if(state->form_factor==GUI_FORM_FACTOR_TV){
		state->status_h=state->nav_h=0;
		state->status_chrome_h=state->nav_chrome_h=0;
		state->ime_h=wm_ime_wanted(state)?
			wm_ime_height_for(state,state->ime_terminal):0;
	}else if(state->mobile_layout||state->tablet_layout){
		status=shell_prefs_scale(WM_MOBILE_STATUS_HEIGHT_BASE,prefs.dpi);
		nav=prefs.nav==SHELL_PREFS_NAV_GESTURES?
			shell_prefs_scale(8,prefs.dpi):
			shell_prefs_scale(WM_MOBILE_NAV_HEIGHT_BASE,prefs.dpi);
		gap=shell_prefs_scale(4,prefs.dpi);
		state->status_chrome_h=status;
		state->nav_chrome_h=nav;
		if(state->safe_area_published){
			uint32_t safe_status = state->safe_top ? state->safe_top + gap : 0;
			uint32_t safe_nav = state->safe_bottom ? state->safe_bottom + gap : 0;

			state->status_h = status > safe_status ? status : safe_status;
			state->nav_h = nav > safe_nav ? nav : safe_nav;
		}else{
			shell_prefs_safe_area(
				&prefs,state->output_width,state->output_height,
				state->rotation,&state->status_h,&state->nav_h
			);
		}
		if(state->status_h+state->nav_h>=state->output_height){
			state->status_h=state->output_height/5;
			state->nav_h=state->output_height/6;
		}
		if (wm_ime_wanted(state)) {
			state->ime_h = wm_ime_height_for(state, state->ime_terminal);
		} else {
			state->ime_h = 0;
		}
	}else{
		state->status_h=0;
		state->nav_h=0;
		state->status_chrome_h=0;
		state->nav_chrome_h=0;
		state->ime_h=0;
	}
	wm_tablet_split_reconcile(state);
}

static bool wm_eink_mode(const wm_state*state){
	return state&&wm_effective_mode(state)==SHELL_PREFS_MODE_EINK;
}

static void wm_apply_eink_window_policy(wm_state*state,aux_lv_window*window){
	bool eink=wm_eink_mode(state);
	if(!window)return;
	if(aux_lv_window_set_eink_policy(window,eink)<0)return;
	aux_lv_window_set_disable_animations(window,eink);
	aux_lv_window_set_present_interval(window,eink?1000U/1U:0U);
}

int wm_state_reload_prefs(wm_state*state){
	bool was_mobile;
	if(!state){errno=EINVAL;return -1;}
	was_mobile=state->mobile_layout;
	wm_gesture_abort(state);
	if(shell_prefs_load(&state->prefs,NULL)<0&&errno!=ENOENT)return -1;
	state->configured_dpi=state->prefs.dpi;
	state->prefs.dpi=shell_prefs_resolve_dpi(state->configured_dpi,state->output_dpi);
	aux_m3_scheme_for(&wm_chrome_m3,state->prefs.theme);
	wm_chrome_m3_ready=true;
	wm_state_apply_layout(state);
	if(was_mobile&&(!state->mobile_layout||state->prefs.nav!=SHELL_PREFS_NAV_GESTURES)&&
		wm_gesture_clear_layout(state)<0)return -1;
	if(wm_gesture_apply_config(state)<0)return -1;
	if(state->manager.manager_claimed&&wm_gesture_apply_regions(state)<0)return -1;
	return 0;
}

void wm_state_apply_layout(wm_state*state){
	if(!state)return;
	if(shell_prefs_ui_dpi()!=state->prefs.dpi){
		shell_prefs_set_ui_dpi(state->prefs.dpi);
		(void)wm_apply_dpi(state);
	}
	wm_recompute_layout(state);
	if(state->resize_preview_window){
		if(wm_eink_mode(state)){
				(void)aux_lv_window_set_eink_policy(state->resize_preview_window,true);
			aux_lv_window_set_disable_animations(state->resize_preview_window,true);
			aux_lv_window_set_present_interval(state->resize_preview_window,1000U);
		}else{
				(void)aux_lv_window_set_eink_policy(state->resize_preview_window,false);
			aux_lv_window_set_disable_animations(state->resize_preview_window,false);
			aux_lv_window_set_present_interval(state->resize_preview_window,0U);
		}
	}
	for(size_t index=0;index<state->frame_count;index++)
		if(state->frames[index])wm_apply_eink_window_policy(
			state,state->frames[index]->window
		);
}

bool wm_watch_app_fullscreen_allowed(
	const wm_state*state,bool system_surface
){
	if(!state)return false;
	return wm_effective_mode(state)!=SHELL_PREFS_MODE_WATCH||
		(system_surface&&state->modal_id!=0);
}

int wm_watch_surface_rect(const wm_state*state,gui_rect*rect){
	if(!state||!rect){errno=EINVAL;return -1;}
	if(wm_effective_mode(state)!=SHELL_PREFS_MODE_WATCH||!state->watch_policy.valid){
		errno=ENOTSUP;
		return -1;
	}
	*rect=state->watch_policy.layout.content;
	return 0;
}

bool wm_watch_point_allowed(const wm_state*state,int64_t x,int64_t y){
	gui_rect rect;
	int64_t dx,dy,radius;
	if(!state||wm_effective_mode(state)!=SHELL_PREFS_MODE_WATCH)return true;
	if(wm_watch_surface_rect(state,&rect)<0)return false;
	if(!(x>=rect.x&&y>=rect.y&&
		x<(int64_t)rect.x+(int64_t)rect.width&&
		y<(int64_t)rect.y+(int64_t)rect.height))return false;
	if(!state->watch_policy.layout.round_clip)return true;
	radius=(int64_t)rect.width/2;
	dx=x-(int64_t)rect.x-radius;
	dy=y-(int64_t)rect.y-radius;
	return dx*dx+dy*dy<radius*radius;
}

static int wm_manager_restack(wm_state*state,uint32_t id);

static void wm_ime_clear_target(wm_state*state){
	if(!state)return;
	state->ime_visible=false;
	state->ime_requested=false;
	state->ime_target_active=false;
	state->ime_focus_active=false;
	state->changes|=WM_CHANGE_IME;
	wm_recompute_layout(state);
}

void wm_ime_sync_focus(
	wm_state*state,uint32_t previous_ime_window_id,
	uint32_t focused_id,bool focused_ime_window
){
	if(!state||!state->ime_target_active||!state->ime_visible||
		focused_id==state->ime_target||focused_ime_window||
		(state->ime_target == state->shell_window_id && !focused_id) ||
		(previous_ime_window_id&&focused_id==previous_ime_window_id))return;
	wm_ime_clear_target(state);
}

int wm_state_set_safe_area(wm_state*state,const gui_safe_insets*insets){
	gui_safe_insets old;
	bool old_published;
	if(!state||!insets){errno=EINVAL;return -1;}
	if((uint64_t)insets->left+insets->right>=state->output_width||
		(uint64_t)insets->top+insets->bottom>=state->output_height){
		errno=ENOSPC;
		return -1;
	}
	if(state->safe_area_published&&
		state->safe_left==insets->left&&state->safe_top==insets->top&&
		state->safe_right==insets->right&&state->safe_bottom==insets->bottom)
		return 0;
	old=(gui_safe_insets){
		.left=state->safe_left,.top=state->safe_top,
		.right=state->safe_right,.bottom=state->safe_bottom,
	};
	old_published=state->safe_area_published;
	state->safe_area_published=true;
	state->safe_left=insets->left;
	state->safe_top=insets->top;
	state->safe_right=insets->right;
	state->safe_bottom=insets->bottom;
	wm_recompute_layout(state);
	if(wm_sync_all(state)<0){
		int saved=errno;
		state->safe_area_published=old_published;
		state->safe_left=old.left;
		state->safe_top=old.top;
		state->safe_right=old.right;
		state->safe_bottom=old.bottom;
		wm_recompute_layout(state);
		(void)wm_sync_all(state);
		errno=saved;
		return -1;
	}
	state->changes|=WM_CHANGE_SAFEAREA;
	return 0;
}

int wm_state_set_cutout_extend(wm_state*state,uint32_t id,bool extend){
	bool current;
	if(!state||!id){errno=EINVAL;return -1;}
	current=wm_state_cutout_extended(state,id);
	if(current==extend)return 0;
	if(extend){
		if(state->cutout_extend_count>=WM_CUTOUT_EXTEND_MAX){errno=ENOSPC;return -1;}
		state->cutout_extend_ids[state->cutout_extend_count++]=id;
	}else for(size_t index=0;index<state->cutout_extend_count;index++)
		if(state->cutout_extend_ids[index]==id){
			state->cutout_extend_ids[index]=
				state->cutout_extend_ids[--state->cutout_extend_count];
			break;
		}
	return wm_sync_all(state);
}

static int wm_transient_index(const wm_state*state,wm_window_ref target){
	for(size_t index=0;state&&index<state->transient_count;index++)
		if(wm_ref_equal(state->transients[index].child,target))return (int)index;
	return -1;
}

static wm_window_ref wm_transient_immediate_modal_child(
	const wm_state*state,wm_window_ref parent
){
	for(size_t index=state?state->transient_count:0;index>0;index--){
		const struct wm_transient*entry=&state->transients[index-1U];
		if(wm_ref_equal(entry->parent,parent)&&entry->modal)return entry->child;
	}
	return (wm_window_ref){0};
}

wm_window_ref wm_state_transient_modal_leaf(const wm_state*state,wm_window_ref parent){
	wm_window_ref child;
	bool found=false;
	for(unsigned depth=0;depth<WM_TRANSIENT_MAX;depth++){
		child=wm_transient_immediate_modal_child(state,parent);
		if(!child.id)return found?parent:(wm_window_ref){0};
		found=true;
		parent=child;
	}
	return (wm_window_ref){0};
}

void wm_state_transient_position(
	int64_t parent_x,int64_t parent_y,uint32_t parent_width,uint32_t parent_height,
	uint32_t child_width,uint32_t child_height,int64_t*x,int64_t*y
){
	if(x)*x=parent_x+((int64_t)parent_width-child_width)/2;
	if(y)*y=parent_y+((int64_t)parent_height-child_height)/2;
}

static int wm_transient_restack_chain(wm_state*state,wm_window_ref parent){
	for(unsigned depth=0;depth<WM_TRANSIENT_MAX;depth++){
		wm_window_ref child=wm_transient_immediate_modal_child(state,parent);
		if(!child.id)return 0;
		if(wm_manager_restack_ref(state,child)<0&&errno!=ENOENT&&errno!=EBUSY&&errno!=EAGAIN)return -1;
		parent=child;
	}
	errno=ELOOP;return -1;
}

static void wm_state_transient_remove_ref(wm_state*state,wm_window_ref target){
	wm_window_ref removed[WM_TRANSIENT_MAX+1U];
	size_t removed_count=1;
	if(!state)return;
	removed[0]=target;
	for(size_t pass=0;pass<state->transient_count;pass++){
		bool changed=false;
		for(size_t i=0;i<state->transient_count;i++){
			const struct wm_transient*entry=&state->transients[i];
			bool known=false;
			for(size_t j=0;j<removed_count;j++)if(wm_ref_removed(entry->child,removed[j]))known=true;
			if(known)continue;
			for(size_t j=0;j<removed_count;j++)if(wm_ref_removed(entry->parent,removed[j])){
				if(removed_count<WM_TRANSIENT_MAX+1U)removed[removed_count++]=entry->child;
				changed=true;break;
			}
		}
		if(!changed)break;
	}
	for(size_t i=0;i<state->transient_count;){
		bool remove=false;
		for(size_t j=0;j<removed_count;j++)
			if(wm_ref_removed(state->transients[i].child,removed[j]))remove=true;
		if(!remove){i++;continue;}
		state->transients[i]=state->transients[--state->transient_count];
	}
}

void wm_state_transient_remove(wm_state*state,uint32_t id){
	wm_state_transient_remove_ref(state,(wm_window_ref){.id=id});
}

void wm_state_forget_window(wm_state*state,wm_window_ref target){
	bool fullscreen_changed=false;
	if(!state||!target.id)return;
	(void)wm_minimized_remove(state,target);
	wm_state_transient_remove_ref(state,target);
	for(size_t index=0;index<state->fullscreen_count;)
		if(wm_ref_removed(state->fullscreen_refs[index],target)){
			state->fullscreen_refs[index]=state->fullscreen_refs[--state->fullscreen_count];
			fullscreen_changed=true;
		}else index++;
	if(fullscreen_changed&&state->running)(void)wm_gesture_apply_regions(state);
	if(wm_ref_removed((wm_window_ref){state->ime_target,state->ime_target_birth},target)){
		state->ime_target=0;
		state->ime_target_birth=0;
		wm_ime_clear_target(state);
	}
	if(wm_ref_removed((wm_window_ref){state->ime_last_target,state->ime_last_birth},target))
		state->ime_last_target=0,state->ime_last_birth=0;
}

static int wm_transient_recenter_depth(wm_state*state,wm_window_ref parent_ref,unsigned depth){
	gui_window_manager_window parent;
	if(depth>=WM_TRANSIENT_MAX){errno=ELOOP;return -1;}
	if(wm_manager_query_ref(state,parent_ref,&parent)<0)return errno==ENOENT?0:-1;
	for(size_t index=0;index<state->transient_count;index++){
		const struct wm_transient*entry=&state->transients[index];
		gui_window_manager_window child;
		int64_t x,y;
		if(!wm_ref_equal(entry->parent,parent_ref))continue;
		if(wm_manager_query_ref(state,entry->child,&child)<0){
			if(errno==ENOENT||errno==ESTALE)continue;
			return -1;
		}
		if(entry->fill_parent&&(child.width!=parent.width||child.height!=parent.height)){
			if(wm_manager_resize_ref(state,entry->child,parent.width,parent.height)<0)return -1;
			child.width=parent.width,child.height=parent.height;
		}
		wm_state_transient_position(
			parent.x,parent.y,parent.width,parent.height,child.width,child.height,&x,&y
		);
		if((child.x!=x||child.y!=y)&&wm_manager_move_ref(state,entry->child,x,y)<0&&
			errno!=ENOENT&&errno!=EBUSY&&errno!=EAGAIN)return -1;
		if(child.z<=parent.z&&wm_manager_restack_ref(state,entry->child)<0&&
			errno!=ENOENT&&errno!=EBUSY&&errno!=EAGAIN)return -1;
		if(wm_transient_recenter_depth(state,entry->child,depth+1U)<0)return -1;
	}
	return 0;
}

static int wm_transient_recenter(wm_state*state,wm_window_ref parent_ref){
	return wm_transient_recenter_depth(state,parent_ref,0);
}

static int wm_transient_recenter_all(wm_state*state){
	for(size_t i=0;i<state->transient_count;i++){
		wm_window_ref parent=state->transients[i].parent;
		bool child_parent=false;
		for(size_t j=0;j<state->transient_count;j++)
			if(wm_ref_equal(state->transients[j].child,parent))child_parent=true;
		if(child_parent)continue;
		if(wm_transient_recenter(state,parent)<0&&errno!=ENOENT)return -1;
	}
	return 0;
}

static bool wm_should_decorate(const wm_state*state,const gui_window_manager_window*window);

static int wm_prepare_output_reflow(wm_state*state){
	if(!state)return -1;
	/* A fullscreen reference can outlive its removal event; discard only an exact stale ref. */
	for(size_t index=0;index<state->fullscreen_count;){
		gui_window_manager_window window;
		wm_window_ref target=state->fullscreen_refs[index];
		if(wm_manager_query_ref(state,target,&window)==0){
			index++;
			continue;
		}
		if(!wm_target_gone(errno))return -1;
		wm_state_forget_window(state,target);
	}
	/* Mobile output sync removes desktop chrome; do not ask workarea reflow to fit it. */
	if(!wm_state_allows_frames(state))return 0;
	for(size_t index=0;index<state->frame_count;index++){
		wm_frame*frame=state->frames[index];
		gui_window_manager_window window;
		wm_window_ref target;
		if(!frame||!frame->alive)continue;
		target=(wm_window_ref){frame->client_id,frame->client_birth};
		if(wm_manager_query_ref(state,target,&window)==0){
			frame->leaving=!wm_should_decorate(state,&window);
			continue;
		}
		if(!wm_target_gone(errno))return -1;
		wm_destroy_frame(state,frame);
		wm_state_forget_window(state,target);
		index--;
	}
	return 0;
}

int wm_refresh_output(wm_state*state){
	gui_window_caps caps;
	uint32_t output_dpi=0;
	uint64_t now=wm_now_ms();
	bool was_mobile=state->mobile_layout||state->tablet_layout;
	uint32_t old_width,old_height,old_width_mm,old_height_mm;
	uint32_t old_dpi,old_prefs_dpi,old_features,old_rotation;
	uint64_t old_generation;
	bool old_mobile,old_tabletop;
	gui_form_factor old_factor;
	gui_display_info old_display_info;
	if(now<state->output_check_ms)return 0;
	state->output_check_ms=now+250U;
	if(gui_window_client_get_caps(&state->manager,&caps)<0)return -1;
	if(gui_window_caps_dpi(&caps,&output_dpi)<0)output_dpi=0;
	if(caps.output_generation==state->output_generation&&
		caps.width==state->output_width&&caps.height==state->output_height&&
		caps.rotation==state->rotation&&
		output_dpi==state->output_dpi&&caps.width_mm==state->output_width_mm&&
		caps.height_mm==state->output_height_mm&&
		caps.features==state->output_features)return 0;
	old_width=state->output_width;
	old_height=state->output_height;
	old_generation=state->output_generation;
	old_dpi=state->output_dpi;
	old_prefs_dpi=state->prefs.dpi;
	old_width_mm=state->output_width_mm;
	old_height_mm=state->output_height_mm;
	old_features=state->output_features;
	old_mobile=state->mobile_layout;
	old_display_info=state->display_info;
	old_factor=state->form_factor;
	old_rotation=state->rotation;
	old_tabletop=wm_fold_tabletop_active(state);
	state->output_generation=caps.output_generation;
	wm_gesture_abort(state);
	state->output_width=caps.width,state->output_height=caps.height;
	state->rotation=caps.rotation;
	/* A device standing half folded has its hinge across the panes only one way round. */
	if(old_tabletop!=wm_fold_tabletop_active(state))state->arrange_fold=!old_tabletop;
	state->output_dpi=output_dpi;
	state->output_width_mm=caps.width_mm;
	state->output_height_mm=caps.height_mm;
	state->prefs.dpi=shell_prefs_resolve_dpi(state->configured_dpi,state->output_dpi);
	state->output_features=caps.features;
	(void)gui_form_factor_display_info(&state->display_info,&caps);
	wm_state_apply_layout(state);
	if(was_mobile&&!state->mobile_layout&&!state->tablet_layout&&
		wm_gesture_clear_layout(state)<0)goto restore_output;
	/* A failure must not leave these facts as seen, or the retry finds nothing changed. */
	if(wm_gesture_apply_config(state)<0)goto restore_output;
	if(state->manager.manager_claimed&&wm_gesture_apply_regions(state)<0)goto restore_output;
	/* A docked or undocked tablet changes what its frames look like. */
	if(old_factor!=state->form_factor)wm_restyle_all_chrome(state);
	state->changes|=WM_CHANGE_WINDOWS;
	state->output_reflow_pending=old_width&&old_height&&
		(old_width!=state->output_width||old_height!=state->output_height);
	if(old_width&&old_height&&
		(old_width!=state->output_width||old_height!=state->output_height)){
		if(wm_prepare_output_reflow(state)<0)goto restore_output;
		if(wm_state_allows_frames(state)&&wm_state_reflow_output(state)<0)goto restore_output;
		for(size_t index=0;index<state->fullscreen_count;index++){
			wm_window_ref target=state->fullscreen_refs[index];
			if(wm_manager_resize_ref(
				state,target,state->output_width,state->output_height
			)<0||wm_manager_move_ref(state,target,0,0)<0){
				if(wm_target_gone(errno)){
					wm_state_forget_window(state,target);
					index--;
					continue;
				}
				goto restore_output;
			}
		}
	}
	if(wm_sync_all(state)<0)return -1;
	state->output_reflow_pending=false;
	return wm_transient_recenter_all(state);
restore_output:
	state->output_width=old_width;
	state->output_height=old_height;
	state->rotation=old_rotation;
	state->output_width_mm=old_width_mm;
	state->output_height_mm=old_height_mm;
	state->output_generation=old_generation;
	state->output_dpi=old_dpi;
	state->output_features=old_features;
	state->display_info=old_display_info;
	state->prefs.dpi=old_prefs_dpi;
	state->mobile_layout=old_mobile;
	wm_recompute_layout(state);
	return -1;
}

static int wm_transient_follow_parent(wm_state*state,wm_window_ref parent_ref,unsigned depth){
	gui_window_manager_window parent;
	if(depth>=WM_TRANSIENT_MAX){errno=ELOOP;return -1;}
	if(wm_manager_query_ref(state,parent_ref,&parent)<0)
		return errno==ENOENT?0:-1;
	for(size_t i=0;i<state->transient_count;i++){
		wm_window_ref child_ref=state->transients[i].child;
		if(!wm_ref_equal(state->transients[i].parent,parent_ref))continue;
		gui_window_manager_window child;
		if(wm_manager_query_ref(state,child_ref,&child)<0){
			if(errno==ENOENT||errno==ESTALE)continue;
			return -1;
		}
		if(child.desktop_id!=parent.desktop_id&&wm_manager_set_desktop_ref(
			state,child_ref,parent.desktop_id
		)<0)return -1;
		if(((child.flags&WINDOW_STATE_VISIBLE)!=0)!=((parent.flags&WINDOW_STATE_VISIBLE)!=0)&&
			wm_manager_set_visible_ref(state,child_ref,(parent.flags&WINDOW_STATE_VISIBLE)!=0)<0)return -1;
		if(wm_transient_follow_parent(state,child_ref,depth+1U)<0)return -1;
	}
	return 0;
}

static bool wm_should_decorate(
	const wm_state*state,const gui_window_manager_window*window
){
	gui_window_manager_window minimum;
	if(!window||(window->flags&(WINDOW_STATE_MANAGER|WINDOW_STATE_NO_INPUT)))return false;
	if(wm_transient_index(state,(wm_window_ref){window->id,window->birth})>=0)return false;
	if(wm_is_frame_window(state,window->id))return false;
	if(wm_is_shell_chrome(window)||wm_is_fullscreen(state,(wm_window_ref){window->id,window->birth}))return false;
	if(state->mobile_layout&&!wm_tablet_window_framed(state,window->id))return false;
	if(!wm_frame_size_allows_decoration(window->width,window->height))return false;
	minimum=*window;
	minimum.width=WM_MIN_CLIENT_WIDTH;
	minimum.height=WM_MIN_CLIENT_HEIGHT;
	return wm_frame_decoration_fits(state,&minimum);
}

bool wm_list_window(
	wm_state*state,const gui_window_manager_window*window,bool system,
	uint32_t*flags
){
	const wm_frame*owner;
	uint32_t result;
	if(!state||!window)return false;
	if(!system&&wm_transient_index(state,(wm_window_ref){window->id,window->birth})>=0)return false;
	if(window->flags&WINDOW_STATE_MANAGER)return false;
	if(wm_is_frame_window(state,window->id))return false;
	if(!system&&wm_is_shell_chrome(window))return false;
	result=window->flags;
	owner=wm_find_frame(state,window->id);
	if(owner&&owner->maximized)result|=WM_WINDOW_FLAG_MAXIMIZED;
	if(owner&&owner->snap!=WM_FRAME_SNAP_NONE)result|=WM_WINDOW_FLAG_SNAPPED;
	if((owner&&owner->minimized)||wm_minimized_contains(state,(wm_window_ref){window->id,window->birth}))
		result|=WM_WINDOW_FLAG_MINIMIZED;
	if(flags)*flags=result;
	return true;
}

static int wm_manager_set_border(
	wm_state*state,uint32_t id,uint32_t width,uint32_t argb
);

int wm_safe_area_window_geometry(
	const wm_state*state,const gui_window_manager_window*window,bool fullscreen,
	wm_frame_geometry*geometry
){
	uint32_t left,right,top,bottom;
	bool extend;
	if(!state||!window||!geometry){errno=EINVAL;return -1;}
	if(wm_is_shell_chrome(window)||(window->flags&WINDOW_STATE_MANAGER))return 1;
	if(!fullscreen&&((!state->mobile_layout&&!state->tablet_layout)||wm_transient_index(
		state,(wm_window_ref){window->id,window->birth}
	)>=0))
		return 1;
	extend=wm_state_cutout_extended(state,window->id);
	left=0,right=state->output_width,top=0,bottom=state->output_height;
	if(fullscreen){
		if(!extend){
			left=state->safe_left;
			top=state->safe_top;
			right=state->output_width>state->safe_right?
				state->output_width-state->safe_right:0;
			bottom=state->output_height>state->safe_bottom?
				state->output_height-state->safe_bottom:0;
		}
	}else{
		uint32_t chrome_top=extend?state->status_chrome_h:state->status_h;
		uint32_t chrome_bottom=extend?state->nav_chrome_h:state->nav_h;
		if(!extend){
			left=state->safe_left;
			right=state->output_width>state->safe_right?
				state->output_width-state->safe_right:0;
		}
		top=chrome_top;
		bottom=state->output_height>chrome_bottom+state->ime_h?
			state->output_height-chrome_bottom-state->ime_h:0;
		if(top<state->safe_top&&!extend)top=state->safe_top;
		if(!extend&&state->output_height>state->safe_bottom&&
			bottom>state->output_height-state->safe_bottom)
			bottom=state->output_height-state->safe_bottom;
	}
	if(right<=left||bottom<=top)return 1;
	*geometry=(wm_frame_geometry){
		.x=left,.y=top,.width=right-left,.height=bottom-top,
	};
	if(!fullscreen&&state->form_factor==GUI_FORM_FACTOR_TV)
		wm_tv_clip_geometry(state,geometry);
	return 0;
}

static bool wm_window_presized_for_ime(const wm_state *state,
				       const gui_window_manager_window *window,
				       const wm_frame_geometry *target)
{
	uint32_t ime_h;

	if (!state || !window || !target || !state->mobile_layout)
		return false;
	if (state->ime_visible || state->keyboards)
		return false;
	ime_h = wm_ime_height_for(state, wm_window_is_terminal(window));
	if (!ime_h || target->height <= ime_h)
		return false;
	return window->x == target->x && window->y == target->y &&
	       window->width == target->width &&
	       window->height == target->height - ime_h;
}

static int wm_apply_mobile_inset(
	wm_state*state,const gui_window_manager_window*window
){
	wm_gesture_extra*extra=state?state->gesture_extra:NULL;
	wm_frame_geometry target;
	wm_window_ref ref;
	bool fullscreen,resized;
	int r;
	if(!state||!window)return 0;
	if(window->flags&WINDOW_STATE_NO_INPUT)return 0;
	ref=(wm_window_ref){window->id,window->birth};
	fullscreen=wm_is_fullscreen(state,ref);
	if((r=wm_safe_area_window_geometry(state,window,fullscreen,&target))!=0)
		return r<0?-1:0;
	/*
	 * Application surfaces take exactly their allocated rectangle. Shell
	 * chrome places itself, and a transient stays with the parent it belongs to
	 * instead of being reanchored to the output.
	 */
	if(extra&&(extra->split_ids[0]||extra->split_ids[1])){
		uint32_t half=target.width/2U;
		if(window->id==extra->split_ids[0]){
			target.width=half;
		}else if(window->id==extra->split_ids[1]){
			target.x+=(int32_t)half;
			target.width-=half;
		}
	}else if(extra&&window->id==extra->float_id){
		target=extra->float_geometry;
	}
	if(state->transition.active&&
		state->transition.target.id==window->id&&
		state->transition.target.birth==window->birth){
		if(!state->transition.closing){
			state->transition.end_x=target.x;
			state->transition.end_y=target.y;
			if(target.width&&target.height){
				state->transition.end_w=target.width;
				state->transition.end_h=target.height;
			}
		}
		return 0;
	}
	if (!(window->flags & WINDOW_STATE_VISIBLE) && !window->frame &&
	    wm_window_presized_for_ime(state, window, &target))
		target.height = window->height;
	resized=window->width!=target.width||window->height!=target.height;
	/*
	 * An application in a call of its own refuses for a moment, which must not
	 * fail its Show. The window may close in that time and its id go to another.
	 */
	if(window->border_width&&wm_manager_set_border_ref(state,ref,0,0)<0)return -1;
	if(resized&&wm_manager_resize_ref(state,ref,target.width,target.height)<0)return -1;
	if((window->x!=target.x||window->y!=target.y)&&
		wm_manager_move_ref(state,ref,target.x,target.y)<0)return -1;
	return 0;
}

static int wm_show_desktop_target(
	wm_state*state,bool recents,int64_t target_x,int64_t target_y,
	uint32_t target_w,uint32_t target_h
){
	gui_window_manager_status status;
	gui_window_manager_window window,top_app={0};
	wm_window_ref*hide_refs=NULL;
	size_t hide_count=0;
	bool have_top_app=false;
	wm_frame*frame;
	int r=0;
	if(state->locked||state->modal_id)return 0;
	if(state->kiosk.active){errno=EPERM;return -1;}
	if(gui_window_client_manager_status(&state->manager,&status)<0)return -1;
	if(status.window_count){
		hide_refs=malloc(status.window_count*sizeof(*hide_refs));
		if(!hide_refs){errno=ENOMEM;return -1;}
	}
	/* Collect all visible targets before mutating visibility, which bumps generation. */
	for(uint32_t index=0;index<status.window_count;index++){
		if(gui_window_client_manager_window(
			&state->manager,0,index,0,status.generation,&window
		)<0)continue;
		if(!(window.flags&WINDOW_STATE_VISIBLE))continue;
		if(window.role==WINDOW_ROLE_IME){
			hide_refs[hide_count++]=(wm_window_ref){window.id,window.birth};
			continue;
		}
		if(wm_is_shell_chrome(&window)||(window.flags&WINDOW_STATE_MANAGER))continue;
		if(wm_is_frame_window(state,window.id))continue;
		if(wm_transitions_enabled(state)&&!wm_find_frame(state,window.id)){
			if(!have_top_app||window.z>=top_app.z){
				if(have_top_app)
					hide_refs[hide_count++]=(wm_window_ref){top_app.id,top_app.birth};
				top_app=window;
				have_top_app=true;
				continue;
			}
		}
		hide_refs[hide_count++]=(wm_window_ref){window.id,window.birth};
	}
	for(size_t index=0;index<hide_count;index++){
		frame=wm_find_frame(state,hide_refs[index].id);
		if(frame){
			if(wm_frame_set_visible(state,frame,false)<0&&errno!=ENOENT){r=-1;break;}
		}else if(wm_manager_set_visible_ref(state,hide_refs[index],false)<0&&
			!wm_target_gone(errno)){
			r=-1;
			break;
		}
	}
	free(hide_refs);
	if(r<0)return -1;
	if(have_top_app&&!wm_transition_start_close_to(
		state,&top_app,recents,target_x,target_y,target_w,target_h
	)){
		wm_window_ref top_ref={top_app.id,top_app.birth};
		if(wm_manager_set_visible_ref(state,top_ref,false)<0&&!wm_target_gone(errno))
			return -1;
		state->scene_dirty = true;
		(void)wm_scene_publish(state);
	}
	if(state->ime_visible||state->ime_target||state->ime_target_active||
		state->ime_focus_active||state->ime_h){
		state->ime_visible=false;
		state->ime_target=0;
		state->ime_target_birth=0;
		state->ime_target_active=false;
		state->ime_focus_active=false;
		state->ime_requested=false;
		state->changes|=WM_CHANGE_IME;
		wm_recompute_layout(state);
		wm_ime_request_test_hook(state->ime_requested);
		wm_bus_ime_update(state);
	}
	return 0;
}

static int wm_target_focus_serial(wm_state*state,uint32_t id,uint64_t*serial){
	gui_window_manager_status status;
	if(gui_window_client_manager_status(&state->manager,&status)<0)return -1;
	if(!status.focus_serial||status.focused_id==WINDOW_UAPI_ID_AUTO){errno=ENOENT;return -1;}
	if(id&&status.focused_id!=id){errno=ESTALE;return -1;}
	*serial=status.focus_serial;
	return 0;
	}

static int wm_show_desktop(wm_state*state){
	return wm_show_desktop_target(state,false,0,0,0,0);
}

static int wm_inject_key(wm_state*state,uint32_t keycode,bool pressed){
	gui_window_manager_status status;
	wm_window_ref target={0};
	gui_window_manager_window window;
	uint64_t focus_serial;
	if(state->ime_target_active)target=(wm_window_ref){state->ime_target,state->ime_target_birth};
	/* Only the focused window can be given a key; the shell's is the answer when nothing is. */
	if(!target.id){
		if(gui_window_client_manager_status(&state->manager,&status)<0)return -1;
		target.id=status.focused_id!=WINDOW_UAPI_ID_AUTO&&status.focused_id?status.focused_id:
			state->shell_window_id;
	}
	if(target.id&&!target.birth&&wm_manager_query_ref(state,target,&window)==0)
		target.birth=window.birth;
	if(!target.id||!target.birth){errno=ENOENT;return -1;}
	if(wm_target_focus_serial(state,target.id,&focus_serial)<0)return -1;
	state->manager.manager_target_id=target.id;
	state->manager.manager_target_birth=target.birth;
	return gui_window_client_manager_inject_key(
		&state->manager,target.id,focus_serial,keycode,pressed,++state->cookie
	);
}

static wm_state*wm_frame_state(wm_frame*frame){
	lv_obj_t*screen;
	if(!frame||!frame->alive||!frame->window)return NULL;
	screen=(lv_obj_t*)aux_lv_window_screen(frame->window);
	return screen?lv_obj_get_user_data(screen):NULL;
}

static void wm_close_clicked(lv_event_t*event){
	wm_frame*frame=lv_event_get_user_data(event);
	wm_state*state=wm_frame_state(frame);
	if(!state)return;
	(void)wm_frame_close(state,frame);
}

/*
 * Closes a window, or asks it to. The display has no time for that while it
 * tells the window of its input, such as the very key that is to close it.
 */
static int wm_manager_close(wm_state*state,uint32_t id,bool ask){
	unsigned spins=0;
	int r;
	for(;;){
		r=ask?gui_window_client_manager_request_close(&state->manager,id):
			gui_window_client_manager_close_window(&state->manager,id);
		if(!r||(errno!=EBUSY&&errno!=EAGAIN)||spins>=40U)return r;
		wm_sleep_ms(1);
		spins++;
	}
}

static int wm_frame_close(wm_state*state,const wm_frame*frame){
	uint32_t id=state->manager.manager_target_id;
	uint64_t birth=state->manager.manager_target_birth;
	int r;
	if(!frame->client_birth){errno=ESTALE;return -1;}
	state->manager.manager_target_id=frame->client_id;
	state->manager.manager_target_birth=frame->client_birth;
	/* Nobody would see the question of a window that is not on the screen. */
	r=wm_manager_close(state,frame->client_id,frame->visible&&!frame->minimized);
	state->manager.manager_target_id=id;
	state->manager.manager_target_birth=birth;
	return r;
}

static void wm_minimize_clicked(lv_event_t*event){
	wm_frame*frame=lv_event_get_user_data(event);
	wm_state*state=wm_frame_state(frame);
	if(state)(void)wm_frame_minimize(state,frame);
}

static void wm_maximize_clicked(lv_event_t*event){
	wm_frame*frame=lv_event_get_user_data(event);
	wm_state*state=wm_frame_state(frame);
	if(state)(void)wm_frame_toggle_maximize(state,frame);
}

static void wm_frame_drag_event(lv_event_t*event){
	wm_frame*frame=lv_event_get_user_data(event);
	wm_state*state;
	lv_event_code_t code=lv_event_get_code(event);
	int32_t lx,ly;
	int64_t gx,gy;
	uint32_t frame_width,region;
	if(!frame||!frame->alive||!frame->window)return;
	state=wm_frame_state(frame);
	if(!state)return;
	if(code==LV_EVENT_CLICKED){
		if(!frame->drag_moved&&wm_frame_title_click(frame,wm_now_ms()))
			(void)wm_frame_toggle_maximize(state,frame);
		frame->drag_moved=false;
		return;
	}
	if(code==LV_EVENT_PRESS_LOST){
		if(frame->resizing)wm_border_resize_cancel(state,UINT32_MAX);
		frame->pressing=false;
		frame->dragging=false;
		frame->resizing=false;
		frame->drag_moved=false;
		return;
	}
	if(code!=LV_EVENT_PRESSED&&code!=LV_EVENT_PRESSING&&
		code!=LV_EVENT_RELEASED)return;
	aux_lv_window_get_pointer(frame->window,&lx,&ly,NULL);
	/*
	 * The drag moves this window, so events already queued carry positions
	 * local to where it was; adding them to the new origin made it jump.
	 */
	if(!aux_lv_window_get_global_pointer(frame->window,&gx,&gy)){
		gx=frame->client_x+(int64_t)lx;
		gy=frame->client_y-(int64_t)WM_TITLEBAR_CLIENT_OFFSET+(int64_t)ly;
	}
	if(code==LV_EVENT_RELEASED){
		if(frame->resizing){
			(void)wm_border_resize_update(state,UINT32_MAX,gx,gy);
			(void)wm_border_resize_end(state,UINT32_MAX);
			frame->pressing=false;
			frame->resizing=false;
			frame->drag_moved=true;
			return;
		}
		if(frame->dragging&&frame->drag_moved){
			wm_frame_geometry target;
			int64_t nx=frame->drag_origin_x+(gx-frame->drag_pointer_x);
			int64_t ny=frame->drag_origin_y+(gy-frame->drag_pointer_y);
			if(wm_frame_move_geometry(state,frame,nx,ny,&target)==0)
				(void)wm_move_frame(state,frame,target.x,target.y);
		}
		frame->pressing=false;
		frame->dragging=false;
		if(frame->drag_moved)(void)wm_frame_snap_at_edge(state,frame,gx,gy);
		return;
	}
	if(code==LV_EVENT_PRESSED){
		gui_window_manager_status status;
		if(frame->pressing)return;
		frame_width=wm_frame_outer_width(frame);
		/*
		 * The top-edge grip belongs at the top edge. It used to sit on the
		 * bottom third of the titlebar, right where a window is grabbed to
		 * move it, so most drags started a resize instead.
		 */
		if(!frame->maximized&&ly>=0&&
			ly<(int32_t)WM_TITLEBAR_RESIZE_HIT_HEIGHT&&frame_width){
			region=WINDOW_INPUT_REGION_BORDER_TOP;
			if(lx<(int32_t)WM_RESIZE_HIT_WIDTH)
				region|=WINDOW_INPUT_REGION_BORDER_LEFT;
			else if(lx>=(int32_t)frame_width-(int32_t)WM_RESIZE_HIT_WIDTH)
				region|=WINDOW_INPUT_REGION_BORDER_RIGHT;
			if(wm_border_resize_begin(
				state,frame,region,UINT32_MAX,gx,gy
			)<0)return;
			if(state->border_drag.active&&
				state->border_drag.client_id==frame->client_id){
				frame->pressing=true;
				frame->resizing=true;
				frame->drag_moved=true;
				return;
			}
		}
		frame->pressing=true;
		frame->dragging=!frame->maximized&&frame->snap==WM_FRAME_SNAP_NONE;
		frame->drag_moved=false;
		/* The titlebar takes no keyboard: pressing it hands the keyboard to its window. */
		if(wm_restack_frame(state,frame)==0&&
			wm_manager_activate(state,frame->client_id,false)==0&&
			gui_window_client_manager_status(&state->manager,&status)==0&&
			status.focused_id&&status.focused_id!=WINDOW_UAPI_ID_AUTO)
			state->raised_focus_id=status.focused_id;
		frame->drag_pointer_x=gx;
		frame->drag_pointer_y=gy;
		frame->drag_origin_x=frame->client_x;
		frame->drag_origin_y=frame->client_y;
		return;
	}
	if(frame->resizing){
		(void)wm_border_resize_update(state,UINT32_MAX,gx,gy);
		return;
	}
	if(!frame->dragging&&(frame->maximized||frame->snap!=WM_FRAME_SNAP_NONE)&&
		(gx!=frame->drag_pointer_x||gy!=frame->drag_pointer_y)){
		if(wm_frame_restore_placement(state,frame)<0)return;
		frame->dragging=true;
		frame->drag_moved=true;
		frame->drag_origin_x=frame->client_x;
		frame->drag_origin_y=frame->client_y;
	}
	if(frame->dragging){
		wm_frame_geometry target;
		int64_t nx=frame->drag_origin_x+(gx-frame->drag_pointer_x);
		int64_t ny=frame->drag_origin_y+(gy-frame->drag_pointer_y);
		/*
		 * Move the window itself rather than an outline. Compositing a
		 * damage rectangle now costs a millisecond or two, and the outline
		 * had to be erased and repainted over every window below it on each
		 * motion, which read as the whole desktop flickering.
		 */
		if((nx!=frame->client_x||ny!=frame->client_y)&&
			wm_frame_move_geometry(state,frame,nx,ny,&target)==0){
			frame->drag_moved=true;
			(void)wm_move_frame(state,frame,target.x,target.y);
		}
	}
}

/* The drawn controls follow the titlebar text colour, focused or not. */
static void wm_style_glyph_boxes(lv_obj_t*button,lv_color_t color){
	uint32_t count=button?lv_obj_get_child_count(button):0;
	for(uint32_t index=0;index<count;index++){
		lv_obj_t*box=lv_obj_get_child(button,index);
		if(!box)continue;
		lv_obj_set_style_bg_color(box,color,0);
		lv_obj_set_style_border_color(box,color,0);
	}
}

/*
 * The window controls are Material icon buttons: a round layer of the glyph's
 * colour shows under the pointer, and close fills with the error colour.
 */
static void wm_style_chrome_button(lv_obj_t*button,lv_color_t glyph,bool close_button){
	const aux_m3_scheme*scheme=wm_chrome_scheme();
	lv_color_t layer=close_button?scheme->error:glyph;
	lv_color_t hovered_glyph=close_button?scheme->on_error:glyph;
	if(!button)return;
	lv_obj_set_style_radius(button,LV_RADIUS_CIRCLE,0);
	lv_obj_set_style_bg_opa(button,LV_OPA_TRANSP,0);
	lv_obj_set_style_text_color(button,glyph,0);
	lv_obj_set_style_bg_color(button,layer,LV_STATE_HOVERED);
	lv_obj_set_style_bg_opa(button,close_button?LV_OPA_COVER:LV_OPA_10,LV_STATE_HOVERED);
	lv_obj_set_style_text_color(button,hovered_glyph,LV_STATE_HOVERED);
	lv_obj_set_style_bg_color(button,layer,LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(button,close_button?LV_OPA_80:LV_OPA_20,LV_STATE_PRESSED);
	lv_obj_set_style_text_color(button,hovered_glyph,LV_STATE_PRESSED);
	lv_obj_set_style_outline_color(button,scheme->primary,LV_STATE_FOCUS_KEY);
	wm_style_glyph_boxes(button,glyph);
}

static int wm_present_frame_chrome(wm_frame*frame){
	const aux_m3_scheme*scheme=wm_chrome_scheme();
	lv_obj_t*screen;
	lv_display_t*display;
	lv_color_t surface,text;
	if(!frame||!frame->window){errno=EINVAL;return -1;}
	screen=(lv_obj_t*)aux_lv_window_screen(frame->window);
	display=screen?lv_obj_get_display(screen):NULL;
	if(!screen||!display||!frame->title_bar||!frame->title_cap||
		!frame->title_body){errno=EINVAL;return -1;}
	/* Focus shows as a raised surface and stronger text, not as a coloured outline. */
	surface=wm_chrome_surface(frame->focused);
	text=frame->focused?scheme->on_surface:scheme->on_surface_variant;
	lv_obj_set_style_bg_color(frame->title_cap,surface,0);
	lv_obj_set_style_bg_color(frame->title_body,surface,0);
	lv_obj_set_style_border_color(frame->title_cap,surface,0);
	lv_obj_set_style_border_color(frame->title_body,surface,0);
	lv_obj_set_style_text_color(frame->title_label,text,0);
	wm_style_chrome_button(frame->minimize_btn,text,false);
	wm_style_chrome_button(frame->maximize_btn,text,false);
	wm_style_chrome_button(frame->close_btn,text,true);
	lv_obj_invalidate(screen);
	lv_refr_now(display);
	return aux_lv_window_present(frame->window);
}

/* Repaint every frame, and the border its client wears, after the shell palette changes. */
static void wm_restyle_all_chrome(wm_state*state){
	if(!state)return;
	for(size_t index=0;index<state->frame_count;index++){
		wm_frame*frame=state->frames[index];
		if(!frame||!frame->alive||!frame->title_cap||!frame->title_body)continue;
		wm_style_chrome_surfaces(frame->title_cap,frame->title_body);
		(void)wm_manager_set_border(
			state,frame->client_id,frame->client_border_width,wm_border_argb(frame->focused)
		);
		frame->chrome_pending=true;
	}
}

void wm_style_chrome_surfaces(lv_obj_t*cap,lv_obj_t*body){
	lv_color_t surface,border;
	if(!cap||!body)return;
	surface=wm_chrome_surface(false);
	border=surface;
	lv_obj_set_style_bg_color(cap,surface,0);
	lv_obj_set_style_bg_opa(cap,LV_OPA_COVER,0);
	lv_obj_set_style_border_color(cap,border,0);
	lv_obj_set_style_border_width(cap,WM_BORDER_WIDTH,0);
	lv_obj_set_style_border_side(
		cap,LV_BORDER_SIDE_TOP|LV_BORDER_SIDE_LEFT|LV_BORDER_SIDE_RIGHT,0
	);
	lv_obj_set_style_radius(cap,WM_TITLEBAR_RADIUS,0);
	lv_obj_set_style_shadow_width(cap,0,0);
	lv_obj_set_style_pad_all(cap,0,0);
	lv_obj_set_style_bg_color(body,surface,0);
	lv_obj_set_style_bg_opa(body,LV_OPA_COVER,0);
	lv_obj_set_style_border_color(body,border,0);
	lv_obj_set_style_border_width(body,WM_BORDER_WIDTH,0);
	lv_obj_set_style_border_side(
		body,LV_BORDER_SIDE_LEFT|LV_BORDER_SIDE_RIGHT,0
	);
	lv_obj_set_style_radius(body,0,0);
	lv_obj_set_style_shadow_width(body,0,0);
	lv_obj_set_style_pad_all(body,0,0);
}

static unsigned wm_chrome_button_kind(
	const wm_frame*frame,const lv_obj_t*target
){
	if(!frame||!target)return 0;
	if(target==frame->minimize_btn)return 1U;
	if(target==frame->maximize_btn)return 2U;
	if(target==frame->close_btn)return 3U;
	return 0;
}

static void wm_chrome_button_event(lv_event_t*event){
	wm_frame*frame=lv_event_get_user_data(event);
	lv_obj_t*target=lv_event_get_target(event);
	lv_event_code_t code=lv_event_get_code(event);
	unsigned button;
	if(!frame||!frame->alive)return;
	button=wm_chrome_button_kind(frame,target);
	if(!button)return;
	if(code==LV_EVENT_HOVER_OVER)frame->hovered_button=button;
	else if(code==LV_EVENT_HOVER_LEAVE){
		if(frame->hovered_button!=button)return;
		frame->hovered_button=0;
	}else if(code==LV_EVENT_PRESSED)frame->pressed_button=button;
	else if(code==LV_EVENT_RELEASED||code==LV_EVENT_PRESS_LOST){
		if(frame->pressed_button!=button)return;
		frame->pressed_button=0;
	}else return;
	frame->chrome_pending=true;
}

void wm_update_chrome_layout(wm_frame*frame){
	uint32_t frame_w,title_w,reserve=WM_CHROME_TITLE_RESERVE;
	if(!frame)return;
	if(!(frame_w=wm_frame_outer_width(frame)))return;
	if(frame->app_icon)reserve+=WM_ICON_DEFAULT_SIZE+WM_PX(6U);
	if(frame->title_bar)lv_obj_set_width(frame->title_bar,(int32_t)frame_w);
	if(frame->title_cap)lv_obj_set_width(frame->title_cap,(int32_t)frame_w);
	if(frame->title_body)lv_obj_set_width(frame->title_body,(int32_t)frame_w);
	title_w=frame_w>reserve?frame_w-reserve:WM_PX(8U);
	if(frame->title_label)aux_lv_label_setup_ttf(
		frame->title_label,aux_lv_font_normal(),(int32_t)title_w,
		frame->title[0]?frame->title:"Window"
	);
	if(frame->minimize_btn)
		lv_obj_align(frame->minimize_btn,LV_ALIGN_RIGHT_MID,-WM_CHROME_BUTTON_STEP*2,0);
	if(frame->maximize_btn)
		lv_obj_align(frame->maximize_btn,LV_ALIGN_RIGHT_MID,-WM_CHROME_BUTTON_STEP,0);
	if(frame->close_btn)lv_obj_align(frame->close_btn,LV_ALIGN_RIGHT_MID,0,0);
	if(frame->maximize_back){
		if(frame->maximized)lv_obj_remove_flag(
			frame->maximize_back,LV_OBJ_FLAG_HIDDEN
		);
		else lv_obj_add_flag(frame->maximize_back,LV_OBJ_FLAG_HIDDEN);
	}
	if(frame->maximize_label){
		lv_obj_set_size(
			frame->maximize_label,frame->maximized?WM_PX(8U):WM_PX(10U),
			frame->maximized?WM_PX(8U):WM_PX(10U)
		);
		lv_obj_align(
			frame->maximize_label,LV_ALIGN_CENTER,frame->maximized?-WM_PX(2U):0,
			frame->maximized?WM_PX(2U):0
		);
	}
	/* Chrome is refreshed explicitly after batched geometry changes. */
	if(frame->title_bar)lv_obj_update_layout(frame->title_bar);
}

static int wm_flush_frame_chrome(wm_frame*frame){
	if(!frame||!frame->chrome_pending)return 0;
	if(aux_lv_window_dispatch(frame->window)<0)return -1;
	wm_update_chrome_layout(frame);
	if(wm_present_frame_chrome(frame)<0)return -1;
	frame->chrome_pending=false;
	return 0;
}

/*
 * The window controls are drawn from plain boxes rather than font symbols: the
 * symbol font only had a filled square for maximise and a document glyph for
 * restore, which read as unrelated pictures instead of window controls.
 */
static lv_obj_t*wm_create_glyph_box(
	lv_obj_t*parent,int32_t width,int32_t height,int32_t x,int32_t y,
	bool filled,lv_color_t color
){
	lv_obj_t*box=lv_obj_create(parent);
	if(!box)return NULL;
	lv_obj_remove_flag(box,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_size(box,width,height);
	lv_obj_align(box,LV_ALIGN_CENTER,x,y);
	lv_obj_set_style_pad_all(box,0,0);
	lv_obj_set_style_radius(box,WM_PX(1U),0);
	lv_obj_set_style_shadow_width(box,0,0);
	lv_obj_set_style_bg_opa(box,filled?LV_OPA_COVER:LV_OPA_TRANSP,0);
	lv_obj_set_style_bg_color(box,color,0);
	lv_obj_set_style_border_color(box,color,0);
	lv_obj_set_style_border_width(box,filled?0:WM_PX(1U),0);
	return box;
}

static lv_obj_t*wm_create_chrome_button(
	lv_obj_t*bar,wm_frame*frame,const char*symbol,int32_t offset,
	lv_event_cb_t clicked,bool close_button,lv_obj_t**label_result
){
	lv_obj_t*button,*label;
	if(!bar||!frame||!clicked)return NULL;
	button=lv_button_create(bar);
	if(!button)return NULL;
	lv_obj_set_size(
		button,(int32_t)WM_CHROME_BUTTON_WIDTH,
		(int32_t)WM_CHROME_BUTTON_HEIGHT
	);
	lv_obj_set_style_pad_all(button,0,0);
	lv_obj_set_style_border_width(button,0,0);
	lv_obj_set_style_shadow_width(button,0,0);
	lv_obj_set_style_outline_width(button,WM_PX(2U),LV_STATE_FOCUS_KEY);
	wm_style_chrome_button(button,wm_chrome_scheme()->on_surface,close_button);
	lv_obj_remove_flag(button,LV_OBJ_FLAG_EVENT_BUBBLE);
	lv_obj_align(button,LV_ALIGN_RIGHT_MID,offset,0);
	lv_obj_add_event_cb(button,clicked,LV_EVENT_CLICKED,frame);
	lv_obj_add_event_cb(button,wm_chrome_button_event,LV_EVENT_PRESSED,frame);
	lv_obj_add_event_cb(button,wm_chrome_button_event,LV_EVENT_RELEASED,frame);
	lv_obj_add_event_cb(button,wm_chrome_button_event,LV_EVENT_PRESS_LOST,frame);
	lv_obj_add_event_cb(button,wm_chrome_button_event,LV_EVENT_HOVER_OVER,frame);
	lv_obj_add_event_cb(button,wm_chrome_button_event,LV_EVENT_HOVER_LEAVE,frame);
	if(!symbol){
		if(label_result)*label_result=NULL;
		return button;
	}
	label=lv_label_create(button);
	if(!label){
		lv_obj_delete(button);
		return NULL;
	}
	aux_lv_label_setup_ttf(
		label,aux_lv_font_normal(),(int32_t)WM_CHROME_BUTTON_WIDTH,symbol
	);
	/* The label spans the whole button, so the glyph must be centred inside it too. */
	lv_obj_set_style_text_align(label,LV_TEXT_ALIGN_CENTER,0);
	lv_obj_center(label);
	if(label_result)*label_result=label;
	return button;
}

static int wm_build_chrome(wm_state*state,wm_frame*frame){
	lv_obj_t*screen=(lv_obj_t*)aux_lv_window_screen(frame->window);
	lv_obj_t*bar,*cap,*body,*label,*minimize_btn;
	lv_obj_t*maximize_btn,*maximize_label,*close_btn;
	uint32_t frame_w,title_w;
	if(!screen){errno=EINVAL;return -1;}
	lv_obj_set_user_data(screen,state);
	/*
	 * A titlebar drag chains to the screen. Restoring a maximised window
	 * shrinks the screen before the chrome is laid out again, and the wider
	 * chrome would let that drag scroll it, leaving the titlebar drawn shifted.
	 */
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_style_bg_opa(screen,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(screen,0,0);
	lv_obj_set_style_pad_all(screen,0,0);
	if(!(frame_w=wm_frame_outer_width(frame))){errno=EOVERFLOW;return -1;}
	title_w=frame_w>WM_CHROME_TITLE_RESERVE?
		frame_w-WM_CHROME_TITLE_RESERVE:WM_PX(8U);
	cap=lv_obj_create(screen);
	lv_obj_set_size(cap,(int32_t)frame_w,(int32_t)WM_TITLEBAR_CAP_HEIGHT);
	lv_obj_align(cap,LV_ALIGN_TOP_LEFT,0,0);
	lv_obj_remove_flag(cap,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
	body=lv_obj_create(screen);
	lv_obj_set_size(
		body,(int32_t)frame_w,
		(int32_t)(WM_TITLEBAR_HEIGHT-WM_TITLEBAR_RADIUS)
	);
	lv_obj_align(body,LV_ALIGN_TOP_LEFT,0,(int32_t)WM_TITLEBAR_RADIUS);
	lv_obj_remove_flag(body,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
	wm_style_chrome_surfaces(cap,body);
	bar=lv_obj_create(screen);
	lv_obj_set_size(bar,(int32_t)frame_w,(int32_t)WM_TITLEBAR_HEIGHT);
	lv_obj_align(bar,LV_ALIGN_TOP_LEFT,0,0);
	lv_obj_remove_flag(bar,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(bar,LV_OBJ_FLAG_PRESS_LOCK);
	lv_obj_set_style_bg_opa(bar,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(bar,0,0);
	lv_obj_set_style_radius(bar,0,0);
	lv_obj_set_style_shadow_width(bar,0,0);
	lv_obj_set_style_pad_all(bar,WM_PX(3U),0);
	lv_obj_set_style_pad_left(bar,WM_PX(8U),0);
	lv_obj_add_event_cb(bar,wm_frame_drag_event,LV_EVENT_PRESSED,frame);
	lv_obj_add_event_cb(bar,wm_frame_drag_event,LV_EVENT_PRESSING,frame);
	lv_obj_add_event_cb(bar,wm_frame_drag_event,LV_EVENT_RELEASED,frame);
	lv_obj_add_event_cb(bar,wm_frame_drag_event,LV_EVENT_PRESS_LOST,frame);
	lv_obj_add_event_cb(bar,wm_frame_drag_event,LV_EVENT_CLICKED,frame);
	{
		/* The application's own icon marks the window it belongs to. */
		char name[WM_ICON_NAME_MAX];
		const lv_image_dsc_t*icon=wm_icon_pool_descriptor(
			gui_icon_name_for_pid(frame->owner_pid,name,sizeof(name)),
			WM_ICON_DEFAULT_SIZE
		);
		frame->app_icon=NULL;
		if(icon){
			lv_obj_t*image=lv_image_create(bar);
			if(image){
				lv_image_set_src(image,icon);
				lv_obj_set_size(
					image,(int32_t)WM_ICON_DEFAULT_SIZE,
					(int32_t)WM_ICON_DEFAULT_SIZE
				);
				lv_obj_align(image,LV_ALIGN_LEFT_MID,0,0);
				lv_obj_remove_flag(image,LV_OBJ_FLAG_CLICKABLE);
				lv_obj_add_flag(image,LV_OBJ_FLAG_EVENT_BUBBLE);
				frame->app_icon=image;
			}
		}
	}
	label=lv_label_create(bar);
	lv_obj_align(
		label,LV_ALIGN_LEFT_MID,
		frame->app_icon?(int32_t)WM_ICON_DEFAULT_SIZE+WM_PX(6U):0,0
	);
	lv_obj_set_style_text_color(
		label,wm_chrome_scheme()->on_surface,0
	);
	aux_lv_label_setup_ttf(
		label,aux_lv_font_normal(),(int32_t)title_w,
		frame->title[0]?frame->title:"Window"
	);
	minimize_btn=wm_create_chrome_button(
		bar,frame,NULL,-WM_CHROME_BUTTON_STEP*2,
		wm_minimize_clicked,false,NULL
	);
	maximize_label=NULL;
	maximize_btn=wm_create_chrome_button(
		bar,frame,NULL,-WM_CHROME_BUTTON_STEP,
		wm_maximize_clicked,false,NULL
	);
	close_btn=wm_create_chrome_button(
		bar,frame,LV_SYMBOL_CLOSE,0,wm_close_clicked,true,NULL
	);
	if(!minimize_btn||!maximize_btn||!close_btn){errno=ENOMEM;return -1;}
	{
		lv_color_t glyph=wm_chrome_scheme()->on_surface;
		/* Minimise is a bar, restore is a square behind a square. */
		if(!wm_create_glyph_box(minimize_btn,WM_PX(10U),WM_PX(2U),0,WM_PX(4U),true,glyph)){
			errno=ENOMEM;
			return -1;
		}
		frame->maximize_back=wm_create_glyph_box(
			maximize_btn,WM_PX(8U),WM_PX(8U),WM_PX(2U),-WM_PX(2U),false,glyph
		);
		maximize_label=wm_create_glyph_box(
			maximize_btn,WM_PX(10U),WM_PX(10U),0,0,false,glyph
		);
		if(!frame->maximize_back||!maximize_label){errno=ENOMEM;return -1;}
		lv_obj_add_flag(frame->maximize_back,LV_OBJ_FLAG_HIDDEN);
	}
	frame->title_bar=bar;
	frame->title_cap=cap;
	frame->title_body=body;
	frame->title_label=label;
	frame->minimize_btn=minimize_btn;
	frame->maximize_btn=maximize_btn;
	frame->maximize_label=maximize_label;
	frame->close_btn=close_btn;
	wm_update_chrome_layout(frame);
	return wm_present_frame_chrome(frame);
}

static int wm_sync_client_into_frame(
	wm_state*state,wm_frame*frame,const gui_window_manager_window*client
){
	wm_frame_geometry target;
	int64_t fx,fy;
	uint32_t fw,fh;
	gui_window_manager_window frame_info;
	int r;
	bool have_frame=false;
	if(!client){errno=EINVAL;return -1;}
	target=(wm_frame_geometry){client->x,client->y,client->width,client->height};
	if(state->output_reflow_pending&&
		(frame->maximized||frame->snap!=WM_FRAME_SNAP_NONE))
		target=(wm_frame_geometry){
			frame->client_x,frame->client_y,frame->client_width,frame->client_height
		};
	{
		wm_frame bounded=*frame;
		bounded.client_border_width=client->border_width;
		if(wm_frame_constrain_observed_geometry(
			state,&bounded,&target
		)<0)return -1;
		bounded.client_width=target.width;
		if(!(fw=wm_frame_outer_width(&bounded))){errno=EOVERFLOW;return -1;}
	}
	fh=WM_TITLEBAR_HEIGHT;
	fx=target.x;
	fy=target.y-(int64_t)WM_TITLEBAR_CLIENT_OFFSET;
	r=gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,frame->frame_id,0,&frame_info
	);
	if(r<0)return -1;
	have_frame=true;
	if(!have_frame||frame_info.desktop_id!=client->desktop_id)
		if(wm_manager_set_desktop(state,frame->frame_id,client->desktop_id)<0)return -1;
	if(!have_frame||frame_info.x!=fx||frame_info.y!=fy)
		if(wm_manager_move(state,frame->frame_id,fx,fy)<0)return -1;
	if(!have_frame||frame_info.width!=fw||frame_info.height!=fh)
		if(wm_manager_resize(state,frame->frame_id,fw,fh)<0)return -1;
	if(((frame_info.flags&WINDOW_STATE_VISIBLE)!=0)!=
		((client->flags&WINDOW_STATE_VISIBLE)!=0))
		if(wm_manager_set_visible(
			state,frame->frame_id,(client->flags&WINDOW_STATE_VISIBLE)!=0
		)<0)return -1;
	if(client->width!=target.width||client->height!=target.height)
		if(wm_manager_resize(
			state,frame->client_id,target.width,target.height
		)<0)return -1;
	if(client->x!=target.x||client->y!=target.y)
		if(wm_manager_move(
			state,frame->client_id,target.x,target.y
		)<0)return -1;
	return 0;
}

typedef struct wm_manager_scope{
	uint32_t id;
	uint64_t birth;
}wm_manager_scope;

static wm_manager_scope wm_manager_scope_begin_ref(wm_state*state,wm_window_ref target){
	gui_window_client*manager=&state->manager;
	wm_manager_scope saved={manager->manager_target_id,manager->manager_target_birth};
	if(target.id&&target.birth){
		manager->manager_target_id=target.id;
		manager->manager_target_birth=target.birth;
		return saved;
	}
	if(saved.id!=target.id||!saved.birth||
		(target.birth&&saved.birth!=target.birth)){
		wm_frame*frame=wm_find_frame(state,target.id);
		if(frame&&!target.birth){
			uint64_t birth=target.id==frame->client_id?frame->client_birth:frame->frame_birth;
			if(birth){
				manager->manager_target_id=target.id;
				manager->manager_target_birth=birth;
			}
		}else if(frame&&target.id==frame->client_id&&frame->client_birth==target.birth){
			manager->manager_target_id=target.id;
			manager->manager_target_birth=target.birth;
		}else if(frame&&target.id==frame->frame_id&&frame->frame_birth==target.birth){
			manager->manager_target_id=target.id;
			manager->manager_target_birth=target.birth;
		}else{
			wm_pin_target(state,NULL);
		}
	}
	return saved;
}

static wm_manager_scope wm_manager_scope_begin(wm_state*state,uint32_t id){
	return wm_manager_scope_begin_ref(state,(wm_window_ref){id,0});
}

static int wm_manager_scope_end(wm_state*state,wm_manager_scope saved,int result){
	state->manager.manager_target_id=saved.id;
	state->manager.manager_target_birth=saved.birth;
	return result;
}

int wm_manager_move(wm_state*state,uint32_t id,int64_t x,int64_t y){
	return wm_manager_move_deferred(state,id,x,y,false);
}

static int wm_manager_move_ref_deferred(
	wm_state*state,wm_window_ref target,int64_t x,int64_t y,bool defer
){
	wm_manager_scope saved=wm_manager_scope_begin_ref(state,target);
	unsigned spins=0;
	int r;
	for(;;){
		r=gui_window_client_manager_move_deferred(
			&state->manager,target.id,x,y,++state->cookie,defer
		);
		if(!r||(errno!=EBUSY&&errno!=EAGAIN)||spins>=40U)return wm_manager_scope_end(state,saved,r);
		wm_sleep_ms(1);
		spins++;
	}
}

static int wm_manager_move_ref(wm_state*state,wm_window_ref target,int64_t x,int64_t y){
	return wm_manager_move_ref_deferred(state,target,x,y,false);
}

int wm_manager_move_deferred(
	wm_state*state,uint32_t id,int64_t x,int64_t y,bool defer
){
	wm_manager_scope saved=wm_manager_scope_begin(state,id);
	unsigned spins=0;
	int r;
	for(;;){
		r=gui_window_client_manager_move_deferred(
			&state->manager,id,x,y,++state->cookie,defer
		);
		if(!r||(errno!=EBUSY&&errno!=EAGAIN)||spins>=40U)return wm_manager_scope_end(state,saved,r);
		wm_sleep_ms(1);
		spins++;
	}
}

static int wm_manager_resize_ref(wm_state*state,wm_window_ref target,uint32_t width,uint32_t height){
	wm_manager_scope saved=wm_manager_scope_begin_ref(state,target);
	unsigned spins=0;
	int r;
	for(;;){
		r=gui_window_client_manager_resize(
			&state->manager,target.id,width,height,++state->cookie
		);
		if(!r||(errno!=EBUSY&&errno!=EAGAIN)||spins>=40U)return wm_manager_scope_end(state,saved,r);
		wm_sleep_ms(1);
		spins++;
	}
}

int wm_manager_resize(wm_state*state,uint32_t id,uint32_t width,uint32_t height){
	wm_manager_scope saved=wm_manager_scope_begin(state,id);
	unsigned spins=0;
	int r;
	for(;;){
		r=gui_window_client_manager_resize(
			&state->manager,id,width,height,++state->cookie
		);
		if(!r||(errno!=EBUSY&&errno!=EAGAIN)||spins>=40U)return wm_manager_scope_end(state,saved,r);
		wm_sleep_ms(1);
		spins++;
	}
}

int wm_manager_set_opacity(wm_state*state,uint32_t id,uint8_t opacity){
	unsigned spins=0;
	int r;
	for(;;){
		r=gui_window_client_manager_set_opacity(
			&state->manager,id,opacity,++state->cookie
		);
		if(!r||(errno!=EBUSY&&errno!=EAGAIN)||spins>=40U)return r;
		wm_sleep_ms(1);
		spins++;
	}
}

static bool wm_motion_enabled(const wm_state*state){
	return state->mobile_layout&&state->running&&!state->once&&
		!wm_eink_mode(state)&&!state->kiosk.active&&state->output_height>0;
}

static bool wm_transitions_enabled(const wm_state*state){
	return state&&!state->locked&&wm_motion_enabled(state);
}

static bool wm_transition_eligible_window(
	wm_state*state,const gui_window_manager_window*window
){
	if(!wm_transitions_enabled(state)||!window)return false;
	if(wm_is_shell_chrome(window)||(window->flags&(WINDOW_STATE_MANAGER|WINDOW_STATE_NO_INPUT)))
		return false;
	if(wm_is_frame_window(state,window->id)||wm_find_frame(state,window->id))return false;
	if (!(window->flags & WINDOW_STATE_OPAQUE))
		return false;
	return true;
}

static void wm_window_origin_save(
	wm_state*state,wm_window_ref target,int32_t x,int32_t y,uint32_t width,uint32_t height
){
	size_t slot;
	if(!state||!target.id||!width||!height)return;
	for(size_t index=0;index<WM_WINDOW_ORIGIN_CAPACITY;index++){
		if(state->window_origins[index].target.id==target.id){
			state->window_origins[index]=(struct wm_window_origin){
				.target=target,.x=x,.y=y,.width=width,.height=height,
			};
			return;
		}
	}
	slot=state->window_origin_next++%WM_WINDOW_ORIGIN_CAPACITY;
	state->window_origins[slot]=(struct wm_window_origin){
		.target=target,.x=x,.y=y,.width=width,.height=height,
	};
}

static bool wm_window_origin_find(
	const wm_state*state,wm_window_ref target,struct wm_window_origin*result
){
	if(!state||!target.id||!result)return false;
	for(size_t index=0;index<WM_WINDOW_ORIGIN_CAPACITY;index++){
		const struct wm_window_origin*entry=&state->window_origins[index];
		if(entry->target.id==target.id&&
			(!target.birth||!entry->target.birth||entry->target.birth==target.birth)&&
			entry->width&&entry->height){
			*result=*entry;
			return true;
		}
	}
	return false;
}

static uint32_t wm_transition_card_radius(uint32_t full_w){
	uint32_t radius=full_w/14U;
	if(radius<20U)radius=20U;
	if(radius>96U)radius=96U;
	return radius;
}

static int wm_manager_transform_ref(
	wm_state*state,wm_window_ref target,int64_t x,int64_t y,
	uint32_t width,uint32_t height,uint8_t opacity,uint32_t corner_radius,
	bool defer,unsigned max_spins
){
	wm_manager_scope saved=wm_manager_scope_begin_ref(state,target);
	unsigned spins=0;
	int r;
	for(;;){
		r=gui_window_client_manager_transform(
			&state->manager,target.id,x,y,width,height,opacity,corner_radius,
			++state->cookie,defer
		);
		if(!r||(errno!=EBUSY&&errno!=EAGAIN)||spins>=max_spins)
			return wm_manager_scope_end(state,saved,r);
		wm_sleep_ms(1);
		spins++;
	}
}

static bool wm_transition_apply(
	wm_state*state,wm_window_ref target,int64_t x,int64_t y,
	uint32_t width,uint32_t height,uint8_t opacity,uint32_t corner_radius,
	bool geom_changed,bool opa_changed,bool defer
){
	if(!geom_changed&&!opa_changed)return true;
	if(wm_manager_transform_ref(
		state,target,x,y,width,height,opacity,corner_radius,defer,1U
	)==0){
		if(!state->transition.first_cookie)
			state->transition.first_cookie=state->cookie;
		state->transition.last_move_cookie=state->cookie;
		state->transition.last_opacity_cookie=state->cookie;
		return true;
	}
	if(wm_target_gone(errno)){
		state->transition.active=false;
		return true;
	}
	return false;
}

static void wm_transition_request_frame(wm_state*state){
	uint64_t cookie;
	if(!state||!state->transition.active||state->manager.frame_pending)return;
	cookie=++state->transition.frame_cookie;
	if(!cookie)cookie=++state->transition.frame_cookie;
	if(gui_window_client_request_frame(
		&state->manager,state->manager.frame_clock_generation,cookie,0,NULL
	)==0){
		state->transition.next_frame_ms=wm_now_ms()+24U;
	}else{
		state->transition.next_frame_ms=wm_now_ms()+16U;
	}
}

static void wm_transition_finish(wm_state*state,bool force){
	struct wm_window_transition tr;
	unsigned spins=force?120U:2U;
	int r;
	if(!state||!state->transition.active)return;
	tr=state->transition;
	if(tr.closing){
		r=wm_manager_set_visible_ref(state,tr.target,false);
		if(r<0&&!wm_target_gone(errno)&&!force){
			state->transition.finishing=true;
			state->transition.next_frame_ms=wm_now_ms()+2U;
			return;
		}
		r=wm_manager_transform_ref(
			state,tr.target,tr.reset_x,tr.reset_y,0,0,255U,0,false,spins
		);
	}else{
		r=wm_manager_transform_ref(
			state,tr.target,tr.end_x,tr.end_y,0,0,tr.end_opacity,0,false,spins
		);
	}
	/* Never silently drop the final unscaled transform on EBUSY. */
	if(r<0&&!wm_target_gone(errno)&&!force){
		state->transition.finishing=true;
		state->transition.next_frame_ms=wm_now_ms()+2U;
		return;
	}
	if(state->manager.frame_pending&&state->manager.frame_request_cookie)
		(void)gui_window_client_cancel_frame(
			&state->manager,state->manager.frame_request_cookie
		);
	state->transition=(struct wm_window_transition){0};
	state->scene_dirty=true;
	state->activity_pending=true;
	if(tr.leaving)wm_lock_left(state);
	if(!tr.closing)wm_bus_ime_update(state);
	if(!tr.closing&&state->mobile_layout&&!wm_tablet_window_framed(state,tr.target.id)){
		gui_window_manager_window window;
		wm_frame_geometry rest = {0};
		bool ime_pending=!state->ime_visible&&!state->keyboards&&
			tr.target.id==state->ime_last_target&&
			tr.target.birth==state->ime_last_birth;
		if(!ime_pending&&wm_manager_query_ref(state,tr.target,&window)==0&&
			(window.flags&WINDOW_STATE_VISIBLE)) {
			if (wm_safe_area_window_geometry(
				state, &window, wm_is_fullscreen(state, tr.target), &rest
			    ) != 0 || !wm_window_presized_for_ime(state, &window, &rest))
				(void)wm_apply_mobile_inset(state, &window);
		}
	}
}

static void wm_transition_start_open(
	wm_state*state,const gui_window_manager_window*window
){
	uint64_t card_there=0;
	wm_frame_geometry target={0};
	wm_window_ref ref;
	uint32_t full_w,full_h,start_w,start_h,card_radius,start_radius;
	int64_t start_x,start_y;
	uint8_t start_opa;
	uint32_t duration_ms;
	uint64_t now;
	bool from_icon=false;
	if(!wm_transition_eligible_window(state,window))return;
	if(window->flags&WINDOW_STATE_VISIBLE)return;
	wm_transition_finish(state,true);
	ref=(wm_window_ref){window->id,window->birth};
	if(wm_safe_area_window_geometry(
		state,window,wm_is_fullscreen(state,ref),&target
	)!=0){
		target.x=window->x;
		target.y=window->y;
		target.width=window->width;
		target.height=window->height;
	}
	if (!state->ime_visible && !state->keyboards &&
	    ((window->id == state->ime_last_target &&
	      window->birth == state->ime_last_birth &&
	      window->height > 0 && window->height < target.height) ||
	     (!window->frame && wm_window_presized_for_ime(state, window, &target))))
		target.height = window->height;
	full_w=target.width?target.width:window->width;
	full_h=target.height?target.height:window->height;
	if(!full_w||!full_h)return;
	card_radius=wm_transition_card_radius(full_w);
	now=wm_now_ms();
	if(state->launch_origin.valid&&now-state->launch_origin.stamp_ms<5000U&&
		state->launch_origin.width&&state->launch_origin.height){
		bool recents_origin=state->launch_origin.recents;
		int64_t icon_cx=(int64_t)state->launch_origin.x+(int64_t)(state->launch_origin.width/2U);
		int64_t icon_cy=(int64_t)state->launch_origin.y+(int64_t)(state->launch_origin.height/2U);
		if(!recents_origin){
			wm_window_origin_save(
				state,ref,state->launch_origin.x,state->launch_origin.y,
				state->launch_origin.width,state->launch_origin.height
			);
		}
		state->launch_origin.valid=false;
		from_icon=true;
		if(state->launch_origin.cold){
			/*
			 * The shell draws the card, and two processes never move as one: the window is in
			 * its place from the start and fades in once the card has come to it.
			 */
			card_there=state->launch_origin.stamp_ms+WM_LAUNCH_CARD_MS;
			start_x=target.x;
			start_y=target.y;
			start_w=full_w;
			start_h=full_h;
			start_radius=0;
			/* Not to be seen until then; at 0 it could not have the focus. */
			start_opa=1U;
			duration_ms=WM_LAUNCH_FADE_MS;
		}else if(recents_origin){
			start_w=state->launch_origin.width;
			start_h=state->launch_origin.height;
			if(start_w>full_w)start_w=full_w;
			if(start_h>full_h)start_h=full_h;
			start_x=state->launch_origin.x;
			start_y=state->launch_origin.y;
			start_opa=255U;
			start_radius=card_radius/2U;
			duration_ms=155U;
		}else{
			start_w=state->launch_origin.width;
			start_h=state->launch_origin.height;
			if(start_w<full_w/5U)start_w=full_w/5U;
			if(start_h<full_h/5U)start_h=full_h/5U;
			if(start_w>full_w)start_w=full_w;
			if(start_h>full_h)start_h=full_h;
			start_x=icon_cx-(int64_t)(start_w/2U);
			start_y=icon_cy-(int64_t)(start_h/2U);
			start_opa=255U;
			start_radius=card_radius;
			duration_ms=165U;
		}
	}
	if(!from_icon){
		/* Reopen from Recents or external trigger: zoom smoothly from centered card size. */
		start_w=(full_w*72U)/100U;
		start_h=(full_h*72U)/100U;
		if(start_w<64U)start_w=full_w;
		if(start_h<64U)start_h=full_h;
		start_x=target.x+(int64_t)((full_w-start_w)/2U);
		start_y=target.y+(int64_t)((full_h-start_h)/2U);
		start_opa=255U;
		start_radius=card_radius;
		duration_ms=150U;
	}
	/* Cold windows and stopped activity windows have content_pending until Present. */
	bool need_frame=window->frame==0||
		(window->activity&&!window_activity_draws(window->activity));
	state->transition=(struct wm_window_transition){
		.active=true,
		.closing=false,
		.waiting_first_frame=need_frame,
		.wait_frame=window->frame,
		.card_there_ms=card_there,
		.target=ref,
		.start_x=start_x,
		.start_y=start_y,
		.end_x=target.x,
		.end_y=target.y,
		.reset_x=target.x,
		.reset_y=target.y,
		.last_x=start_x,
		.last_y=start_y,
		.start_w=start_w,
		.start_h=start_h,
		.end_w=full_w,
		.end_h=full_h,
		.last_w=start_w,
		.last_h=start_h,
		.start_radius=start_radius,
		.end_radius=0U,
		.last_radius=start_radius,
		.start_opacity=start_opa,
		.end_opacity=255U,
		.last_opacity=start_opa,
		.start_ms=(!need_frame&&now>=8U)?now-8U:now,
		.next_frame_ms=need_frame?now+4U:now+16U,
		.duration_ms=duration_ms,
	};
	/* Caller immediately makes the window visible; defer avoids an extra pre-show flush. */
	wm_transition_apply(
		state,ref,start_x,start_y,start_w,start_h,start_opa,start_radius,
		true,true,true
	);
	if(!need_frame)wm_transition_request_frame(state);
}

static bool wm_transition_start_close_to(
	wm_state*state,const gui_window_manager_window*window,
	bool recents,int64_t target_x,int64_t target_y,uint32_t target_w,uint32_t target_h
){
	wm_window_ref ref;
	wm_frame_geometry rest={0};
	struct wm_window_origin origin={0};
	uint32_t full_w,full_h,end_w,end_h,card_radius,end_radius,duration_ms;
	int64_t end_x,end_y,reset_x,reset_y;
	uint8_t start_opa;
	uint64_t now;
	bool opening;
	if(!wm_transition_eligible_window(state,window))return false;
	if(!(window->flags&WINDOW_STATE_VISIBLE))return false;
	full_w=window->width;
	full_h=window->height;
	if(!full_w||!full_h)return false;
	card_radius=wm_transition_card_radius(full_w);
	ref=(wm_window_ref){window->id,window->birth};
	opening=state->transition.active&&!state->transition.closing&&
		wm_ref_equal(state->transition.target,ref);
	wm_transition_finish(state,true);
	if(wm_safe_area_window_geometry(
		state,window,wm_is_fullscreen(state,ref),&rest
	)==0){
		reset_x=rest.x;
		reset_y=rest.y;
	}else{
		reset_x=window->x;
		reset_y=window->y;
	}
	if(recents&&target_w&&target_h){
		end_w=target_w>full_w?full_w:target_w;
		end_h=target_h>full_h?full_h:target_h;
		if(end_w<64U)end_w=64U;
		if(end_h<64U)end_h=64U;
		end_x=target_x;
		end_y=target_y;
		end_radius=card_radius/2U;
		duration_ms=160U;
	}else if(wm_window_origin_find(state,ref,&origin)){
		int64_t icon_cx=(int64_t)origin.x+(int64_t)(origin.width/2U);
		int64_t icon_cy=(int64_t)origin.y+(int64_t)(origin.height/2U);
		end_w=origin.width;
		end_h=origin.height;
		if(end_w<full_w/5U)end_w=full_w/5U;
		if(end_h<full_h/5U)end_h=full_h/5U;
		if(end_w>full_w)end_w=full_w;
		if(end_h>full_h)end_h=full_h;
		end_x=icon_cx-(int64_t)(end_w/2U);
		end_y=icon_cy-(int64_t)(end_h/2U);
		end_radius=card_radius;
		duration_ms=WM_CLOSE_DURATION_MS;
	}else{
		end_w=full_w/4U;
		end_h=full_h/4U;
		if(end_w<64U)end_w=64U;
		if(end_h<64U)end_h=64U;
		end_x=reset_x+(int64_t)((full_w-end_w)/2U);
		end_y=reset_y+(int64_t)(((full_h-end_h)*2U)/3U);
		end_radius=card_radius;
		duration_ms=WM_CLOSE_DURATION_MS;
	}
	/* One that was still fading in has just been brought to its end. */
	start_opa=(uint8_t)(window->opacity&&!opening?window->opacity:255U);
	now=wm_now_ms();
	state->transition=(struct wm_window_transition){
		.active=true,
		.closing=true,
		.recents=recents&&target_w&&target_h,
		.target=ref,
		.start_x=reset_x,
		.start_y=reset_y,
		.end_x=end_x,
		.end_y=end_y,
		.reset_x=reset_x,
		.reset_y=reset_y,
		.last_x=reset_x,
		.last_y=reset_y,
		.start_w=full_w,
		.start_h=full_h,
		.end_w=end_w,
		.end_h=end_h,
		.last_w=full_w,
		.last_h=full_h,
		.start_radius=0U,
		.end_radius=end_radius,
		.last_radius=0U,
		.start_opacity=start_opa,
		.end_opacity=0U,
		.last_opacity=start_opa,
		.start_ms=now>=8U?now-8U:0,
		.next_frame_ms = 0,
		.duration_ms=duration_ms,
	};
	wm_transition_step(state);
	return true;
}

static bool wm_transition_start_close(
	wm_state*state,const gui_window_manager_window*window
){
	return wm_transition_start_close_to(state,window,false,0,0,0,0);
}

static void wm_transition_step(wm_state*state){
	struct wm_window_transition*tr;
	uint64_t now,elapsed,u,inv,ease,opa_ease;
	int64_t next_x,next_y;
	uint32_t next_w,next_h,next_radius;
	uint8_t next_opa;
	bool geom_changed,opa_changed;
	if(!state||!state->transition.active)return;
	tr=&state->transition;
	now=wm_now_ms();
	if(now<tr->next_frame_ms)return;
	if(tr->finishing){
		wm_transition_finish(state,false);
		return;
	}
	if(tr->waiting_first_frame){
		gui_window_manager_window fresh;
		if(gui_window_client_manager_window(
			&state->manager,WINDOW_QUERY_BY_ID,0,tr->target.id,0,&fresh
		)<0){
			if(wm_target_gone(errno))tr->active=false;
			return;
		}
		if(fresh.frame<=tr->wait_frame&&now-tr->start_ms<1500U){
			tr->next_frame_ms=now+4U;
			return;
		}
		/* Advance immediately so no vsync is skipped if Frame 1 already scanned out. */
		tr->waiting_first_frame=false;
		tr->start_ms = now >= 10U ? now - 10U : 0;
		/* The shell waits for it with the card still up. */
		if(tr->card_there_ms)state->changes|=WM_CHANGE_WINDOWS;
		state->scene_dirty = true;
		(void)wm_scene_publish(state);
	}
	if(tr->start_ms<tr->card_there_ms)tr->start_ms=tr->card_there_ms;
	if(now<tr->start_ms){
		tr->next_frame_ms=tr->start_ms;
		return;
	}
	elapsed=now>tr->start_ms?now-tr->start_ms:0;
	if(elapsed>=tr->duration_ms){
		wm_transition_finish(state,false);
		return;
	}
	u=(elapsed*1024ULL)/tr->duration_ms;
	if(u>1024ULL)u=1024ULL;
	inv=1024ULL-u;
	ease=1024ULL-((inv*inv*inv)>>20);
	next_x=tr->start_x+(int64_t)(((tr->end_x-tr->start_x)*(int64_t)ease)/1024);
	next_y=tr->start_y+(int64_t)(((tr->end_y-tr->start_y)*(int64_t)ease)/1024);
	next_w=(uint32_t)((int64_t)tr->start_w+
		((((int64_t)tr->end_w-(int64_t)tr->start_w)*(int64_t)ease)/1024));
	next_h=(uint32_t)((int64_t)tr->start_h+
		((((int64_t)tr->end_h-(int64_t)tr->start_h)*(int64_t)ease)/1024));
	next_radius=(uint32_t)((int64_t)tr->start_radius+
		((((int64_t)tr->end_radius-(int64_t)tr->start_radius)*(int64_t)ease)/1024));
	if(next_w<16U)next_w=16U;
	if(next_h<16U)next_h=16U;
	if(!tr->closing){
		uint64_t opa_u=tr->card_there_ms?u:(u*3ULL)/2ULL;
		if(opa_u>1024ULL)opa_u=1024ULL;
		opa_ease=opa_u;
	}else{
		uint64_t fade_start=tr->leaving?0ULL:tr->recents?760ULL:560ULL;
		if(u<fade_start){
			opa_ease=0ULL;
		}else{
			opa_ease=((u-fade_start)*1024ULL)/(1024ULL-fade_start);
			if(opa_ease>1024ULL)opa_ease=1024ULL;
		}
	}
	next_opa=(uint8_t)((int64_t)tr->start_opacity+
		(((int64_t)tr->end_opacity-(int64_t)tr->start_opacity)*(int64_t)opa_ease)/1024);
	geom_changed=next_x!=tr->last_x||next_y!=tr->last_y||
		next_w!=tr->last_w||next_h!=tr->last_h||next_radius!=tr->last_radius;
	opa_changed=next_opa!=tr->last_opacity;
	if (!geom_changed && !opa_changed) {
		tr->next_frame_ms = now + 2U;
		return;
	}
	bool finish_after = !tr->closing && next_x == tr->end_x && next_y == tr->end_y &&
		next_w == tr->end_w && next_h == tr->end_h &&
		next_radius == tr->end_radius && next_opa == tr->end_opacity;
	if (!finish_after)
		wm_transition_request_frame(state);
	if(wm_transition_apply(
		state,tr->target,next_x,next_y,next_w,next_h,next_opa,next_radius,
		geom_changed,opa_changed,false
	)){
		if (!state->transition.active) {
			if (state->manager.frame_pending && state->manager.frame_request_cookie)
				(void)gui_window_client_cancel_frame(
					&state->manager, state->manager.frame_request_cookie
				);
			return;
		}
		tr->last_x=next_x;
		tr->last_y=next_y;
		tr->last_w=next_w;
		tr->last_h=next_h;
		tr->last_radius=next_radius;
		tr->last_opacity=next_opa;
		if (finish_after) {
			wm_transition_finish(state, false);
			return;
		}
	}else{
		tr->next_frame_ms=now+2U;
	}
}

static int wm_manager_set_border_ref(wm_state*state,wm_window_ref target,uint32_t width,uint32_t argb){
	wm_manager_scope saved=wm_manager_scope_begin_ref(state,target);
	unsigned spins=0;
	int r;
	for(;;){
		r=gui_window_client_manager_set_border(
			&state->manager,target.id,width,argb,++state->cookie
		);
		if(!r||(errno!=EBUSY&&errno!=EAGAIN)||spins>=40U)return wm_manager_scope_end(state,saved,r);
		wm_sleep_ms(1);
		spins++;
	}
}

static int wm_manager_set_border(
	wm_state*state,uint32_t id,uint32_t width,uint32_t argb
){
	return wm_manager_set_border_ref(state,(wm_window_ref){id,0},width,argb);
}

static uint32_t wm_frame_border_argb(const wm_frame*frame){
	return wm_border_argb(frame&&frame->focused);
}

static int wm_manager_set_desktop_ref(wm_state*state,wm_window_ref target,uint32_t desktop_id){
	wm_manager_scope saved=wm_manager_scope_begin_ref(state,target);
	unsigned spins=0;
	int r;
	for(;;){
		r=gui_window_client_manager_set_desktop(
			&state->manager,target.id,desktop_id,++state->cookie
		);
		if(!r||(errno!=EBUSY&&errno!=EAGAIN)||spins>=40U)return wm_manager_scope_end(state,saved,r);
		wm_sleep_ms(1);
		spins++;
	}
}

static int wm_manager_set_desktop(wm_state*state,uint32_t id,uint32_t desktop_id){
	wm_manager_scope saved=wm_manager_scope_begin(state,id);
	unsigned spins=0;
	int r;
	for(;;){
		r=gui_window_client_manager_set_desktop(
			&state->manager,id,desktop_id,++state->cookie
		);
		if(!r||(errno!=EBUSY&&errno!=EAGAIN)||spins>=40U)return wm_manager_scope_end(state,saved,r);
		wm_sleep_ms(1);
		spins++;
	}
}

static int wm_manager_set_visible_ref(wm_state*state,wm_window_ref target,bool visible){
	wm_manager_scope saved=wm_manager_scope_begin_ref(state,target);
	unsigned spins=0;
	int r;
	for(;;){
		r=gui_window_client_manager_set_visible(
			&state->manager,target.id,visible,++state->cookie
		);
		if(!r||(errno!=EBUSY&&errno!=EAGAIN)||spins>=40U)return wm_manager_scope_end(state,saved,r);
		wm_sleep_ms(1);
		spins++;
	}
}

int wm_manager_set_visible(wm_state*state,uint32_t id,bool visible){
	wm_manager_scope saved=wm_manager_scope_begin(state,id);
	unsigned spins=0;
	int r;
	for(;;){
		r=gui_window_client_manager_set_visible(
			&state->manager,id,visible,++state->cookie
		);
		if(!r||(errno!=EBUSY&&errno!=EAGAIN)||spins>=40U)return wm_manager_scope_end(state,saved,r);
		wm_sleep_ms(1);
		spins++;
	}
}

/* A locked output with no lock screen up: nothing on it takes the focus until the shell shows one. */
static bool wm_lock_pending(const wm_state*state){
	return state->locked&&state->output_locked&&!state->lock_id;
}

/* The lock screen or the system modal which the focus is held to, {0} while anyone may have it. */
static wm_window_ref wm_focus_holder(const wm_state*state){
	if(state->locked&&state->lock_id)return (wm_window_ref){state->lock_id,state->lock_birth};
	if(state->modal_id)return (wm_window_ref){state->modal_id,state->modal_birth};
	return (wm_window_ref){0};
}

static int wm_manager_focus_ref(
	wm_state*state,wm_window_ref target,bool activate_desktop,bool raise
){
	unsigned spins=0;
	int r;
	wm_window_ref current=target;
	if(wm_lock_pending(state))return 0;
	wm_window_ref held=wm_focus_holder(state);
	if(held.id&&(current.id!=held.id||held.id==state->lock_id)){
		current=held;
		activate_desktop=false;
	}else{
		wm_window_ref child=wm_state_transient_modal_leaf(state,current);
		if(child.id)current=child;
	}
	wm_manager_scope saved=wm_manager_scope_begin_ref(state,current);
	for(;;){
		r=(raise?gui_window_client_manager_activate:gui_window_client_manager_focus)(
			&state->manager,current.id,activate_desktop,++state->cookie);
		if(!r||(errno!=EBUSY&&errno!=EAGAIN)||spins>=40U)return wm_manager_scope_end(state,saved,r);
		wm_sleep_ms(1);
		spins++;
	}
}

static int wm_manager_focus(wm_state*state,uint32_t id,bool activate_desktop,bool raise){
	gui_window_manager_window window;
	wm_window_ref target={id,0};
	wm_manager_scope saved;
	unsigned spins=0;
	int r;
	if(wm_lock_pending(state))return 0;
	wm_window_ref held=wm_focus_holder(state);
	if(held.id&&(id!=held.id||held.id==state->lock_id)){
		target=held;
		activate_desktop=false;
	}else if(id&&wm_manager_query_ref(state,target,&window)==0){
		target.birth=window.birth;
		{
			wm_window_ref child=wm_state_transient_modal_leaf(state,target);
			if(child.id)target=child;
		}
	}
	saved=wm_manager_scope_begin_ref(state,target);
	for(;;){
		r=(raise?gui_window_client_manager_activate:gui_window_client_manager_focus)(
			&state->manager,target.id,activate_desktop,++state->cookie
		);
		if(!r||(errno!=EBUSY&&errno!=EAGAIN)||spins>=40U)return wm_manager_scope_end(state,saved,r);
		wm_sleep_ms(1);
		spins++;
	}
}

int wm_manager_activate_ref(wm_state*state,wm_window_ref target,bool activate_desktop){
	return wm_manager_focus_ref(state,target,activate_desktop,true);
}

int wm_manager_activate(wm_state*state,uint32_t id,bool activate_desktop){
	return wm_manager_focus(state,id,activate_desktop,true);
}

int wm_manager_restack_ref(wm_state*state,wm_window_ref target){
	wm_manager_scope saved=wm_manager_scope_begin_ref(state,target);
	unsigned spins=0;
	int r;
	for(;;){
		r=gui_window_client_manager_restack(
			&state->manager,target.id,WINDOW_RESTACK_RAISE,++state->cookie
		);
		if(!r||(errno!=EBUSY&&errno!=EAGAIN)||spins>=40U)return wm_manager_scope_end(state,saved,r);
		wm_sleep_ms(1);
		spins++;
	}
}

static int wm_manager_restack(wm_state*state,uint32_t id){
	wm_manager_scope saved=wm_manager_scope_begin(state,id);
	unsigned spins=0;
	int r;
	for(;;){
		r=gui_window_client_manager_restack(
			&state->manager,id,WINDOW_RESTACK_RAISE,++state->cookie
		);
		if(!r||(errno!=EBUSY&&errno!=EAGAIN)||spins>=40U)return wm_manager_scope_end(state,saved,r);
		wm_sleep_ms(1);
		spins++;
	}
}

static int wm_restack_cursor(wm_state*state){
	if(!state)return 0;
	if(state->fps_overlay_id){
		gui_window_manager_window fps_window;
		if(wm_manager_restack(state,state->fps_overlay_id)<0){
			if(errno==EBUSY||errno==EAGAIN){
				state->cursor_restack_pending=true;
				return 0;
			}
			if(errno==ENOENT){
				state->fps_overlay_id=0;
				state->fps_overlay_z=0;
			}
		}else if(gui_window_client_manager_window(
			&state->manager,WINDOW_QUERY_BY_ID,0,state->fps_overlay_id,0,&fps_window
		)==0){
			state->fps_overlay_z=fps_window.z;
		}
	}
	if(!state->cursor_id){
		state->cursor_restack_pending=false;
		return 0;
	}
	if(wm_manager_restack(state,state->cursor_id)<0){
		if(errno==EBUSY||errno==EAGAIN){
			state->cursor_restack_pending=true;
			return 0;
		}
		return -1;
	}
	state->cursor_restack_pending=false;
	return 0;
}

static int wm_restack_ime(wm_state*state){
	if(!state||!state->ime_window_id||!state->ime_window_shown)return 0;
	if(wm_manager_restack(state,state->ime_window_id)<0&&errno!=ENOENT)return -1;
	return 0;
}

/* The keyboard rises as it shows, over whatever has the focus, and the pointer over it. */
static void wm_note_ime_window(wm_state*state,const gui_window_manager_window*window){
	bool shown=(window->flags&WINDOW_STATE_VISIBLE)!=0,raise=shown&&!state->ime_window_shown;
	if(!shown||window->role!=WINDOW_ROLE_IME){
		state->ime_window_id=0;
		state->ime_window_birth=0;
		state->ime_window_role=WINDOW_ROLE_NONE;
		state->ime_owner_pid=0;
		state->ime_window_shown=false;
		state->ime_focus_active=false;
		return;
	}
	state->ime_window_id=window->id;
	state->ime_window_birth=window->birth;
	state->ime_window_role=WINDOW_ROLE_IME;
	state->ime_owner_pid=window->owner_pid;
	state->ime_window_shown=true;
	if(raise&&wm_restack_ime(state)==0)(void)wm_restack_cursor(state);
}

static int wm_restack_launcher(wm_state*state){
	if(!state||!state->apps_launcher_id)return 0;
	if(wm_manager_restack(state,state->apps_launcher_id)<0){
		if(errno==ENOENT){
			state->apps_launcher_id=0;
			state->launcher_restack_pending=false;
			return 0;
		}
		if(errno==EBUSY||errno==EAGAIN){
			state->launcher_restack_pending=true;
			return 0;
		}
		return -1;
	}
	state->launcher_restack_pending=false;
	return 0;
}

static int wm_restack_resize_preview(wm_state*state){
	if(!state||!state->resize_preview_visible||!state->resize_preview_id)
		return 0;
	return wm_manager_restack(state,state->resize_preview_id);
}

int wm_restack_frame(wm_state*state,wm_frame*frame){
	int r=0;
	/*
	 * Client first, then the titlebar. Compose paints higher z last, so the
	 * frame must be the higher of the pair. Adjacent strips still need this:
	 * a later raise of another client would otherwise sit over this chrome.
	 */
	if(wm_manager_restack(state,frame->client_id)<0)r=-1;
	if(wm_manager_restack(state,frame->frame_id)<0)r=-1;
	if(wm_restack_resize_preview(state)<0)r=-1;
	if(wm_restack_ime(state)<0)r=-1;
	if(wm_restack_launcher(state)<0)r=-1;
	if(wm_restack_cursor(state)<0)r=-1;
	if(!r&&!state->cursor_restack_pending)
		state->cursor_restack_ms=wm_now_ms();
	return r;
}

/*
 * The kernel drops keyboard focus when the focused window is hidden, closed or
 * left on another desktop, and picks no successor. Hand it to the topmost
 * window on the active desktop, as closing a menu or a window should. The
 * window that lost focus usually changes again right after, so the list is
 * walked afresh whenever its generation moves underneath.
 */
static int wm_app_instance(wm_state*state,pid_t pid,uint64_t*instance);

/*
 * An application's window that never had the focus does not get it for being on
 * top when the focused one goes: it would have asked for it and been refused.
 */
static bool wm_successor_eligible(wm_state*state,const wm_frame*frame,pid_t owner){
	uint64_t instance;
	for(size_t index=0;index<state->launch_focus.held_count;index++)
		if(state->launch_focus.held[index].window.id==frame->client_id&&
			state->launch_focus.held[index].window.birth==frame->client_birth)return true;
	return owner<=0||(!wm_app_instance(state,owner,&instance)&&!instance);
}

/*
 * The entry a full list gives up for one of instance: the oldest of the
 * application with the most, so that one with many windows pushes out its own.
 */
static size_t wm_focus_victim(const struct wm_launch_focus*launch,uint64_t instance){
	size_t victim=0,most=0;
	for(size_t index=0;index<WM_FOCUS_HELD_CAPACITY;index++){
		size_t count=launch->held[index].instance==instance?1U:0U;
		for(size_t other=0;other<WM_FOCUS_HELD_CAPACITY;other++)
			if(launch->held[other].instance==launch->held[index].instance)count++;
		if(count>=most)most=count,victim=index;
	}
	return victim;
}

void wm_focus_remember(wm_state*state,wm_window_ref window){
	struct wm_launch_focus*launch=&state->launch_focus;
	gui_window_manager_window info;
	uint64_t instance=0;
	size_t index=0;
	while(index<launch->held_count&&
		(launch->held[index].window.id!=window.id||launch->held[index].window.birth!=window.birth))index++;
	if(index<launch->held_count)instance=launch->held[index].instance;
	else{
		if(!wm_manager_query_ref(state,window,&info)&&info.owner_tgid>0&&
			wm_app_instance(state,info.owner_tgid,&instance)<0)instance=0;
		if(launch->held_count<WM_FOCUS_HELD_CAPACITY)launch->held_count++;
		else index=wm_focus_victim(launch,instance);
	}
	memmove(launch->held+1,launch->held,index*sizeof(*launch->held));
	launch->held[0]=(struct wm_focus_held){window,instance};
}

wm_frame*wm_focus_successor(wm_state*state){
	gui_window_manager_status status;
	gui_window_manager_window window;
	uint32_t ids[WM_DESKTOP_LIST_MAX];
	unsigned count=0,active=0;
	if(wm_desktop_list(state,ids,WM_DESKTOP_LIST_MAX,&count,&active)<0||!count)return NULL;
	for(unsigned tries=0;tries<8U;tries++){
		wm_frame*best=NULL;
		int32_t best_z=0;
		bool stale=false;
		if(gui_window_client_manager_status(&state->manager,&status)<0)return NULL;
		for(uint32_t index=0;index<status.window_count;index++){
			wm_frame*frame;
			if(gui_window_client_manager_window(
				&state->manager,0,index,0,status.generation,&window
			)<0){
				if(errno!=EAGAIN)continue;
				stale=true;
				break;
			}
			/* Nothing behind a shown lock screen or boot menu may take the focus, or rise over it. */
			if(wm_window_holds_screen(state,&window))return NULL;
			if(!(window.flags&WINDOW_STATE_VISIBLE)||window.desktop_id!=ids[active])continue;
			frame=wm_find_client(state,window.id);
			if(!frame||!frame->alive||!frame->visible||frame->minimized||
				!wm_successor_eligible(state,frame,window.owner_tgid))continue;
			if(!best||window.z>best_z)best=frame,best_z=window.z;
		}
		if(!stale)return best;
	}
	return NULL;
}

static void wm_focus_observe(wm_state*state,uint32_t id,bool user);

static void wm_raise_if_focus_changed(wm_state*state){
	gui_window_manager_status status;
	gui_window_manager_window window;
	wm_frame*focused=NULL;
	uint32_t focus_id=0;
	wm_window_ref transient_child={0};
	wm_window_ref focus_ref={0};
	bool transferred=false;
	uint64_t focus_birth=0;
	/* Nothing rises over the lock screen while it goes. */
	if(state&&state->transition.active&&state->transition.leaving)return;
	if(!state||gui_window_client_manager_status(&state->manager,&status)<0)return;
	if(state->kiosk.active&&state->kiosk.window_id&&
		status.focused_id!=state->kiosk.window_id){
		wm_window_ref kiosk={state->kiosk.window_id,state->kiosk.window_birth};
		if(wm_manager_activate_ref(state,kiosk,false)==0)
			status.focused_id=state->kiosk.window_id;
	}
	if(!state->modal_id&&status.focused_id){
		focus_ref=(wm_window_ref){status.focused_id,0};
		if(wm_manager_query_ref(state,focus_ref,&window)==0){
			focus_ref.birth=window.birth;
			transient_child=wm_state_transient_modal_leaf(state,focus_ref);
		}
	}
	if(transient_child.id&&wm_manager_activate_ref(state,transient_child,false)==0)
		status.focused_id=transient_child.id;
	if(
		(!status.focused_id||status.focused_id==WINDOW_UAPI_ID_AUTO)&&
		state->raised_focus_id&&!state->locked&&!state->kiosk.active
	){
		focused=wm_focus_successor(state);
		state->raised_focus_id=0;
		if(focused&&wm_manager_activate(state,focused->client_id,false)==0)
			status.focused_id=focused->client_id;
		focused=NULL;
	}
	/* A taskbar marks the focused window, so a new focus is a change to the list. */
	if(status.focused_id!=state->reported_focus_id){
		state->reported_focus_id=status.focused_id;
		state->changes|=WM_CHANGE_WINDOWS;
	}
	if(status.focused_id&&status.focused_id!=WINDOW_UAPI_ID_AUTO){
		gui_window_manager_window navigation_window;
		if(gui_window_client_manager_window(
			&state->manager,WINDOW_QUERY_BY_ID,0,status.focused_id,0,
			&navigation_window
		)==0){
			wm_navigation_sync_window(state,&navigation_window);
			focus_birth=navigation_window.birth;
		}
		focused=wm_find_frame(state,status.focused_id);
		focus_id=focused?focused->client_id:status.focused_id;
		if(focused&&status.focused_id==focused->frame_id){
			if(wm_manager_activate(state,focused->client_id,false)<0)return;
			transferred=true;
		}
	}
	if(focused)wm_focus_remember(state,(wm_window_ref){focused->client_id,focused->client_birth});
	else if(focus_birth)wm_focus_remember(state,(wm_window_ref){focus_id,focus_birth});
	for(size_t index=0;index<state->frame_count;index++){
		wm_frame*frame=state->frames[index];
		bool next;
		if(!frame||!frame->alive||!frame->window)continue;
		next=frame==focused;
		if(frame->focused==next)continue;
		frame->focused=next;
		if(wm_manager_set_border(
			state,frame->client_id,frame->client_border_width,
			wm_frame_border_argb(frame)
		)<0){
			frame->focused=!next;
			continue;
		}
		frame->chrome_pending=true;
	}
	/* The manager clears raised_focus_id when it moves the focus; any other change is the user's. */
	if(focus_id&&focus_id!=state->raised_focus_id)
		wm_focus_observe(state,focus_id,state->raised_focus_id!=0);
	if(focus_id==state->raised_focus_id&&!transferred)return;
	if(!focused){
		state->raised_focus_id=focus_id;
		if(state->fps_overlay_id&&focus_id!=state->fps_overlay_id)
			(void)wm_restack_cursor(state);
		return;
	}
	wm_tablet_split_raise(state,focus_id);
	if(wm_restack_frame(state,focused)==0){
		if(transient_child.id){
			focus_ref=(wm_window_ref){focus_id,0};
			if(wm_manager_query_ref(state,focus_ref,&window)==0&&
				wm_transient_restack_chain(state,focus_ref)==0)
				state->raised_focus_id=transient_child.id;
			else state->raised_focus_id=focus_id;
		}
		else state->raised_focus_id=focus_id;
	}
}

static void wm_destroy_frame(wm_state*state,wm_frame*frame){
	size_t index;
	if(!state||!frame||!frame->alive)return;
	frame->alive=false;
	wm_tablet_split_forget(state,frame->client_id);
	if(state->border_drag.active&&
		state->border_drag.client_id==frame->client_id)
		wm_border_resize_cancel(state,state->border_drag.slot);
	if(frame->dragging)wm_resize_preview_hide(state);
	if(frame->window)aux_lv_window_destroy(frame->window);
	for(index=0;index<state->frame_count;index++)
		if(state->frames[index]==frame){
			state->frames[index]=NULL;
			break;
		}
	free(frame);
	while(state->frame_count&&!state->frames[state->frame_count-1])
		state->frame_count--;
}

static int wm_app_instance(wm_state*state,pid_t pid,uint64_t*instance){
	return (state->launch_focus.lookup?state->launch_focus.lookup:wm_app_lookup)(pid,instance);
}

static size_t wm_launch_list(wm_state*state,uint64_t*instances,size_t capacity,uint64_t*left){
	return (state->launch_focus.list?state->launch_focus.list:wm_app_list)(
		state->launch_focus.display,state->launch_focus.floor,instances,capacity,left
	);
}

/* The launches up to instance are over: none of them takes the focus now. */
static void wm_launch_end(struct wm_launch_focus*launch,uint64_t instance){
	size_t count=0;
	if(instance>launch->floor)launch->floor=instance;
	for(size_t index=0;index<launch->count;index++)
		if(launch->launches[index].instance>launch->floor)
			launch->launches[count++]=launch->launches[index];
	launch->count=count;
}

/*
 * Note when each instance is first seen. The record goes with the instance, or
 * with its time, which ends the older ones with it: their ids only grow.
 */
static void wm_launch_scan(wm_state*state){
	struct wm_launch_focus*launch=&state->launch_focus;
	struct wm_launch found[WM_LAUNCH_CAPACITY];
	uint64_t ids[WM_LAUNCH_CAPACITY],left,expired=0,now=wm_now_ms();
	size_t count=wm_launch_list(state,ids,WM_LAUNCH_CAPACITY,&left);
	for(size_t index=0;index<count;index++){
		found[index]=(struct wm_launch){ids[index],now};
		for(size_t old=0;old<launch->count;old++)
			if(launch->launches[old].instance==ids[index])
				found[index].seen_ms=launch->launches[old].seen_ms;
		if(now-found[index].seen_ms>WM_LAUNCH_FOCUS_MS&&ids[index]>expired)expired=ids[index];
	}
	memcpy(launch->launches,found,count*sizeof(*found));
	launch->count=count;
	wm_launch_end(launch,expired>left?expired:left);
}

/*
 * The focus is on the window id. When the user moved it to another application,
 * whatever was launching no longer gets it.
 */
static void wm_focus_observe(wm_state*state,uint32_t id,bool user){
	gui_window_manager_window window;
	uint64_t instance,newest;
	wm_frame*frame=wm_find_frame(state,id);
	if(frame)id=frame->client_id;
	if(wm_manager_query_ref(state,(wm_window_ref){id,0},&window)<0)return;
	wm_focus_remember(state,(wm_window_ref){id,window.birth});
	if(window.owner_tgid<=0||wm_app_instance(state,window.owner_tgid,&instance)<0)instance=0;
	if(user&&instance&&instance!=state->launch_focus.focused){
		(void)wm_launch_list(state,NULL,0,&newest);
		wm_launch_end(&state->launch_focus,newest);
		state->launch_focus.window=(wm_window_ref){0};
	}
	/* Going to the desktop leaves the application; a dialog over it does not. */
	if(instance||id==state->shell_window_id||id==state->apps_launcher_id)
		state->launch_focus.focused=instance;
}

void wm_focus_restore(wm_state*state){
	gui_window_manager_status status;
	if(gui_window_client_manager_status(&state->manager,&status)<0||
		!status.focused_id||status.focused_id==WINDOW_UAPI_ID_AUTO)return;
	wm_focus_observe(state,status.focused_id,false);
}

void wm_test_focus_observe(wm_state*state,uint32_t id,bool user){
	wm_focus_observe(state,id,user);
}

/*
 * Whether a window of its own asking may take the focus. An application's does
 * only while one of its windows holds it, or as the first window of a launch,
 * which a launch gives once; a newer launch takes it from the older ones.
 * When launches cannot be timed, that first window gets it only while no
 * window has the focus but the desktop or the launcher.
 */
static bool wm_focus_admits(wm_state*state,const gui_window_manager_window*window){
	gui_window_manager_status status;
	gui_window_manager_window focused;
	uint64_t instance,other;
	wm_frame*frame;
	uint32_t id;
	bool idle=true;
	if(window->owner_tgid<=0)return true;
	if(wm_app_instance(state,window->owner_tgid,&instance)<0)return false;
	if(!instance)return true;
	/* Given to it already, but its first buffer was still to come. */
	if(state->launch_focus.window.id==window->id&&
		state->launch_focus.window.birth==window->birth&&
		wm_now_ms()-state->launch_focus.window_seen_ms<=WM_LAUNCH_FOCUS_MS)return true;
	if(gui_window_client_manager_status(&state->manager,&status)<0)idle=false;
	else if(status.focused_id&&status.focused_id!=WINDOW_UAPI_ID_AUTO){
		id=status.focused_id;
		if((frame=wm_find_frame(state,id)))id=frame->client_id;
		if(id==window->id)return true;
		idle=id==state->shell_window_id||id==state->apps_launcher_id;
		if(!wm_manager_query_ref(state,(wm_window_ref){id,0},&focused)&&
			focused.owner_tgid>0&&!wm_app_instance(state,focused.owner_tgid,&other)&&
			other==instance)return true;
	}
	if(state->launch_focus.degraded){
		if(!idle||instance<=state->launch_focus.floor)return false;
		state->launch_focus.window=(wm_window_ref){window->id,window->birth};
		state->launch_focus.window_seen_ms=wm_now_ms();
		wm_launch_end(&state->launch_focus,instance);
		return true;
	}
	wm_launch_scan(state);
	for(size_t index=0;index<state->launch_focus.count;index++){
		if(state->launch_focus.launches[index].instance!=instance)continue;
		state->launch_focus.window=(wm_window_ref){window->id,window->birth};
		state->launch_focus.window_seen_ms=state->launch_focus.launches[index].seen_ms;
		wm_launch_end(&state->launch_focus,instance);
		return true;
	}
	return false;
}

/* The window has the focus it was given. */
static void wm_focus_used(wm_state*state,uint32_t id){
	if(state->launch_focus.window.id==id)state->launch_focus.window=(wm_window_ref){0};
}

/*
 * A window shown without the focus goes under the one that has it, so that it
 * covers none of its input. The desktop surface is not raised over the windows
 * for that; a lock screen or boot menu is.
 */
static void wm_keep_under_focus(wm_state*state){
	gui_window_manager_status status;
	gui_window_manager_window focused;
	wm_frame*frame;
	if(gui_window_client_manager_status(&state->manager,&status)<0||
		!status.focused_id||status.focused_id==WINDOW_UAPI_ID_AUTO)return;
	if((frame=wm_find_frame(state,status.focused_id))){
		(void)wm_restack_frame(state,frame);
		return;
	}
	if(!wm_manager_query_ref(state,(wm_window_ref){status.focused_id,0},&focused)&&
		(!wm_is_shell_chrome(&focused)||wm_window_holds_screen(state,&focused)))
		(void)wm_manager_restack(state,status.focused_id);
	(void)wm_restack_ime(state);
	(void)wm_restack_launcher(state);
	(void)wm_restack_cursor(state);
}

static int wm_activate_new_frame(wm_state*state,wm_frame*frame){
	gui_window_manager_window client;
	if(wm_manager_query_ref(state,(wm_window_ref){
		frame->client_id,frame->client_birth
	},&client)<0)return -1;
	if(!wm_focus_admits(state,&client)){
		wm_keep_under_focus(state);
		return 0;
	}
	if(wm_manager_activate(state,frame->client_id,true)<0)return -1;
	wm_focus_used(state,frame->client_id);
	wm_focus_observe(state,frame->client_id,false);
	(void)wm_restack_frame(state,frame);
	state->raised_focus_id=frame->client_id;
	return 0;
}

static bool wm_frame_activation_blocked(const wm_state*state){
	return state->locked||state->modal_id;
}

static bool wm_frame_activation_retryable(void){
	return errno==ENOENT;
}

static bool wm_frame_activation_on_active_desktop(
	wm_state*state,const wm_frame*frame
){
	gui_window_manager_window client;
	gui_window_desktop active;
	if(!(state->manager.caps.features&WINDOW_FEATURE_DESKTOPS))return true;
	if(wm_manager_query_ref(state,(wm_window_ref){
		frame->client_id,frame->client_birth
	},&client)<0)return false;
	if(gui_window_client_desktop_get(
		&state->manager,WINDOW_UAPI_DESKTOP_ACTIVE,&active
	)<0)return false;
	return client.desktop_id==active.id;
}

static void wm_cancel_frame_activations(wm_state*state){
	state->launch_focus.window=(wm_window_ref){0};
	for(size_t index=0;index<state->frame_count;index++){
		wm_frame*frame=state->frames[index];
		if(frame&&frame->alive)frame->activate_on_show=false;
	}
}

static void wm_retry_frame_activations(wm_state*state){
	if(wm_frame_activation_blocked(state)){
		wm_cancel_frame_activations(state);
		return;
	}
	for(size_t index=0;index<state->frame_count;index++){
		wm_frame*frame=state->frames[index];
		if(!frame||!frame->alive||!frame->visible||!frame->activate_on_show)
			continue;
		if(!wm_frame_activation_on_active_desktop(state,frame)){
			frame->activate_on_show=false;
			continue;
		}
		if(wm_activate_new_frame(state,frame)==0||wm_frame_activation_blocked(state)||
			!wm_frame_activation_retryable())
			frame->activate_on_show=false;
	}
}

/* activate: the client is new here, and is to get the focus. */
static int wm_create_frame(
	wm_state*state,const gui_window_manager_window*client,bool activate
){
	wm_frame*frame=NULL;
	wm_frame_geometry target;
	struct aux_lv_window_create options;
	int64_t fx,fy;
	uint32_t fw,fh;
	size_t index;
	int saved;
	if(wm_find_client(state,client->id))return 0;
	if(client->border_width!=WM_BORDER_WIDTH)
		return wm_manager_set_border(
			state,client->id,WM_BORDER_WIDTH,
			wm_border_argb((client->flags&WINDOW_STATE_FOCUSED)!=0)
		);
	frame=calloc(1,sizeof(*frame));
	if(!frame)return -1;
	for(index=0;index<state->frame_count;index++)
		if(!state->frames[index])break;
	if(index==state->frame_count){
		if(wm_frame_reserve(state,index+1)<0){
			free(frame);
			return -1;
		}
		state->frame_count++;
	}
	state->frames[index]=frame;
	frame->alive=true;
	frame->client_id=client->id;
	frame->client_birth=client->birth;
	frame->owner_pid=client->owner_pid;
	frame->client_width=client->width;
	frame->client_height=client->height;
	frame->client_border_width=client->border_width;
	target=(wm_frame_geometry){client->x,client->y,client->width,client->height};
	if(wm_frame_constrain_geometry(state,frame,&target)<0){
		saved=errno;
		wm_destroy_frame(state,frame);
		errno=saved;
		return -1;
	}
	frame->client_x=target.x;
	frame->client_y=target.y;
	frame->client_width=target.width;
	frame->client_height=target.height;
	if(!(fw=wm_frame_outer_width(frame))){
		wm_destroy_frame(state,frame);
		errno=EOVERFLOW;
		return -1;
	}
	fh=WM_TITLEBAR_HEIGHT;
	fx=target.x;
	fy=target.y-(int64_t)WM_TITLEBAR_CLIENT_OFFSET;
	frame->visible=(client->flags&WINDOW_STATE_VISIBLE)!=0;
	wm_frame_capture_normal(frame);
	strlcpy(frame->title,client->title,sizeof(frame->title));
	options=(struct aux_lv_window_create){
		.output=state->output,
		.x=fx,
		.y=fy,
		.width=fw,
		.height=fh,
		.dpi=state->prefs.dpi,
		.title="Window Frame",
		.decorated=false,
		.fullscreen=false,
		.transparent=true,
		.partial_flush=wm_eink_mode(state),
		.disable_animations=wm_eink_mode(state),
		/*
		 * A click on the titlebar must not take the keyboard from the
		 * window: keys typed before the manager activates it again
		 * would go to the frame and be lost.
		 */
		.no_keyboard_focus=true,
		/* The client window is what a screen reader reads, not its frame. */
		.own_accessibility=true,
	};
	frame->window=aux_lv_window_create(&options);
	if(!frame->window){
		wm_destroy_frame(state,frame);
		return -1;
	}
	wm_apply_eink_window_policy(state,frame->window);
	frame->frame_id=aux_lv_window_id(frame->window);
	{
		gui_window_info frame_info;
		if(gui_window_client_get_info(aux_lv_window_client(frame->window),&frame_info)<0){
			saved=errno;
			wm_destroy_frame(state,frame);
			errno=saved;
			return -1;
		}
		frame->frame_birth=frame_info.birth;
	}
	if(wm_build_chrome(state,frame)<0||wm_sync_client_into_frame(state,frame,client)<0){
		saved=errno;
		wm_destroy_frame(state,frame);
		if(saved==ENOENT)saved=EAGAIN;
		errno=saved;
		return -1;
	}
	wm_frame_observe_client(state,frame,client);
	if(wm_manager_set_border(
		state,frame->client_id,WM_BORDER_WIDTH,
		wm_frame_border_argb(frame)
	)<0){
		saved=errno;
		wm_destroy_frame(state,frame);
		if(saved==ENOENT)saved=EAGAIN;
		errno=saved;
		return -1;
	}
	if(!activate)return 0;
	/*
	 * Kernel focus stays on the previous client until a click. Raising the
	 * focused window every step then restacks that older client over this
	 * frame. Activate the new client and remember it so it stays on top.
	 * The kernel focuses only a visible window, so a client that draws its
	 * first frame before showing itself is activated when it shows.
	 */
	{
		gui_window_desktop active;
		bool on_active=true;
		if(state->manager.caps.features&WINDOW_FEATURE_DESKTOPS){
			on_active=gui_window_client_desktop_get(
				&state->manager,WINDOW_UAPI_DESKTOP_ACTIVE,&active
			)==0&&active.id==client->desktop_id;
		}
		if(on_active&&!frame->visible)frame->activate_on_show=true;
		else if(on_active&&wm_activate_new_frame(state,frame)<0&&
			wm_frame_activation_retryable()&&!wm_frame_activation_blocked(state))
			frame->activate_on_show=true;
	}
	return 0;
}

static int wm_update_frame_pinned(
	wm_state*state,const gui_window_manager_window*client
){
	wm_frame*frame=wm_find_client(state,client->id);
	bool resized,border_changed,title_changed,was_maximized,maximized_changed;
	bool was_focused,on_active;
	int r;
	if(frame&&frame->client_birth!=client->birth){
		wm_destroy_frame(state,frame);
		frame=NULL;
	}
	if(!frame){
		bool fresh=client->birth>state->unframed_birth;
		if(!wm_should_decorate(state,client))return 0;
		if(wm_create_frame(state,client,fresh)<0)return -1;
		if(!fresh&&wm_find_client(state,client->id)){
			/* What has the focus goes back on top at once, the others as they were below it. */
			wm_keep_under_focus(state);
			state->frames_unstacked=true;
		}
		return 0;
	}
	if(!wm_should_decorate(state,client)){
		wm_destroy_frame(state,frame);
		return 0;
	}
	if(client->border_width!=WM_BORDER_WIDTH)
		return wm_manager_set_border(
			state,client->id,WM_BORDER_WIDTH,
			wm_border_argb((client->flags&WINDOW_STATE_FOCUSED)!=0)
		);
	border_changed=frame->client_border_width!=client->border_width;
	resized=frame->client_width!=client->width||
		frame->client_height!=client->height||
		border_changed;
	title_changed=strcmp(frame->title,client->title)!=0;
	was_maximized=frame->maximized;
	was_focused=frame->focused;
	r=wm_sync_client_into_frame(state,frame,client);
	if(r<0&&wm_target_gone(errno)){
		wm_destroy_frame(state,frame);
		errno=EAGAIN;
		return -1;
	}
	if(r<0)return r;
	if(state->output_reflow_pending&&
		(frame->maximized||frame->snap!=WM_FRAME_SNAP_NONE)){
		gui_window_manager_window expected=*client;
		expected.x=frame->client_x;
		expected.y=frame->client_y;
		expected.width=frame->client_width;
		expected.height=frame->client_height;
		wm_frame_observe_client(state,frame,&expected);
	}else wm_frame_observe_client(state,frame,client);
	/* The manager focus may belong to either half of this logical window. */
	frame->focused=was_focused;
	maximized_changed=was_maximized!=frame->maximized;
	if(border_changed&&wm_manager_set_border(
		state,frame->client_id,frame->client_border_width,
		wm_frame_border_argb(frame)
	)<0)return -1;
	if(title_changed)
		strlcpy(frame->title,client->title,sizeof(frame->title));
	if(resized){
		if(aux_lv_window_dispatch(frame->window)<0)return -1;
		wm_update_chrome_layout(frame);
	}
	if(resized||title_changed||maximized_changed){
		if(!resized)wm_update_chrome_layout(frame);
		frame->chrome_pending=true;
	}
	if(wm_frame_activation_blocked(state))frame->activate_on_show=false;
	on_active=wm_frame_activation_on_active_desktop(state,frame);
	if(!on_active)frame->activate_on_show=false;
	if(frame->activate_on_show&&frame->visible&&on_active){
		if(wm_activate_new_frame(state,frame)==0||wm_frame_activation_blocked(state)||
			!wm_frame_activation_retryable())
			frame->activate_on_show=false;
	}
	return r;
}

static int wm_update_frame(wm_state*state,const gui_window_manager_window*client){
	uint32_t id=state->manager.manager_target_id;
	uint64_t birth=state->manager.manager_target_birth;
	int r;
	wm_pin_target(state,client);
	r=wm_update_frame_pinned(state,client);
	state->manager.manager_target_id=id;
	state->manager.manager_target_birth=birth;
	return r;
}

static int wm_read_scene(
	wm_state*state,gui_window_manager_status*status,gui_window_manager_window**scene
);

static int wm_compare_depth(const void*first,const void*second){
	const gui_window_manager_window*a=first,*b=second;
	return a->z<b->z?-1:a->z>b->z;
}

/*
 * Puts each frame right over its window, with the windows in the order they have. Nothing rises
 * over what holds the screen: that waits until it is gone.
 */
static int wm_stack_frames(wm_state*state){
	gui_window_manager_status status;
	gui_window_manager_window*windows=NULL;
	bool started=false;
	if(state->locked||state->output_locked||state->modal_id||state->kiosk.active)return 0;
	if(wm_read_scene(state,&status,&windows)<0)return -1;
	for(uint32_t index=0;index<status.window_count;index++)
		if(wm_window_holds_screen(state,&windows[index])){
			free(windows);
			return 0;
		}
	state->frames_unstacked=false;
	if(status.window_count)
		qsort(windows,status.window_count,sizeof(*windows),wm_compare_depth);
	for(uint32_t index=0;index<status.window_count;index++){
		const gui_window_manager_window*window=&windows[index];
		wm_frame*frame;
		if(wm_is_frame_window(state,window->id))continue;
		frame=wm_find_client(state,window->id);
		started=started||frame;
		if(!started)continue;
		(void)wm_manager_restack_ref(state,(wm_window_ref){window->id,window->birth});
		if(frame)(void)wm_manager_restack(state,frame->frame_id);
	}
	free(windows);
	(void)wm_restack_cursor(state);
	return 0;
}

static int wm_query_client(wm_state*state,uint32_t id,gui_window_manager_window*window){
	return gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,id,0,window
	);
}

wm_frame*wm_frame_obtain(wm_state*state,uint32_t client_id){
	gui_window_manager_window window;
	wm_frame*frame=wm_find_client(state,client_id);
	if(frame)return frame;
	if(!state->mobile_layout||!state->tablet_layout){errno=ENOENT;return NULL;}
	if(state->transition.active&&state->transition.target.id==client_id)
		wm_transition_finish(state,true);
	if(wm_query_client(state,client_id,&window)<0)return NULL;
	if((window.flags&(WINDOW_STATE_MANAGER|WINDOW_STATE_NO_INPUT))||wm_is_shell_chrome(&window)||
		wm_is_frame_window(state,client_id)||
		wm_is_fullscreen(state,(wm_window_ref){window.id,window.birth})||
		wm_transient_index(state,(wm_window_ref){window.id,window.birth})>=0||
		!wm_frame_size_allows_decoration(window.width,window.height)){
		errno=ENOENT;
		return NULL;
	}
	if(window.border_width!=WM_BORDER_WIDTH&&(wm_manager_set_border(
		state,client_id,WM_BORDER_WIDTH,
		wm_border_argb((window.flags&WINDOW_STATE_FOCUSED)!=0)
	)<0||wm_query_client(state,client_id,&window)<0))return NULL;
	if(wm_create_frame(state,&window,false)<0)return NULL;
	frame=wm_find_client(state,client_id);
	if(!frame)errno=EAGAIN;
	return frame;
}

void wm_frame_release(wm_state*state,uint32_t client_id){
	gui_window_manager_window window;
	wm_frame*frame=wm_find_client(state,client_id);
	if(frame)wm_destroy_frame(state,frame);
	if(wm_query_client(state,client_id,&window)<0)return;
	if(!(window.flags&WINDOW_STATE_VISIBLE)||wm_apply_mobile_inset(state,&window)<0)
		state->frames_stale=true;
}

static int wm_remove_client(wm_state*state,uint32_t client_id){
	wm_frame*frame=wm_find_client(state,client_id);
	if(frame){
		if(frame->minimized)(void)wm_minimized_add(state,(wm_window_ref){frame->client_id,frame->client_birth});
		wm_destroy_frame(state,frame);
	}
	return 0;
}

static int wm_sync_global_chrome(
	wm_state*state,gui_window_manager_window*windows,uint32_t count
){
	gui_window_desktop active;
	if(!(state->manager.caps.features&WINDOW_FEATURE_DESKTOPS))return 0;
	if(gui_window_client_desktop_get(
		&state->manager,WINDOW_UAPI_DESKTOP_ACTIVE,&active
	)<0)return -1;
	for(uint32_t index=0;index<count;index++){
		gui_window_manager_window*window=&windows[index];
		if(!wm_is_global_chrome(window)||window->desktop_id==active.id)continue;
		if(wm_manager_set_desktop(state,window->id,active.id)<0)return -1;
		window->desktop_id=active.id;
	}
	return 0;
}

static int wm_read_scene(
	wm_state*state,gui_window_manager_status*status,gui_window_manager_window**scene
){
	gui_window_manager_status before,after;
	gui_window_manager_window*windows;
	for(unsigned attempt=0;attempt<8;attempt++){
		bool stale=false;
		if(gui_window_client_manager_status(&state->manager,&before)<0)return -1;
		uint32_t count=before.window_count;
		if((size_t)count>SIZE_MAX/sizeof(*windows)){
			errno=EOVERFLOW;
			return -1;
		}
		windows=count?calloc(count,sizeof(*windows)):NULL;
		if(count&&!windows)return -1;
		for(uint32_t index=0;index<count;index++){
			if(gui_window_client_manager_window(
				&state->manager,0,index,0,before.generation,&windows[index]
			)<0){
				if(errno==EAGAIN||errno==EBUSY||errno==ENOENT){
					stale=true;
					break;
				}
				free(windows);
				return -1;
			}
		}
		if(stale){
			free(windows);
			continue;
		}
		if(gui_window_client_manager_status(&state->manager,&after)<0){
			free(windows);
			return -1;
		}
		if(after.generation!=before.generation||after.window_count!=before.window_count)
		{
			free(windows);
			continue;
		}
		*status=after;
		*scene=windows;
		return 0;
	}
	errno=EAGAIN;
	return -1;
}

struct wm_activity_rect{
	int64_t left,top,right,bottom;
};

static bool wm_activity_rect(
	const wm_state*state,const gui_window_manager_window*window,uint32_t desktop,
	struct wm_activity_rect*rect
){
	int64_t border=window->border_width;
	if(!(window->flags&WINDOW_STATE_VISIBLE)||!window->opacity||window->desktop_id!=desktop||
		window->x>=state->output_width||window->y>=state->output_height)return false;
	*rect=(struct wm_activity_rect){
		.left=window->x>0?window->x:0,
		.top=window->y>0?window->y:0,
		.right=window->x+window->width+2*border,
		.bottom=window->y+window->height+2*border,
	};
	if(rect->right>state->output_width)rect->right=state->output_width;
	if(rect->bottom>state->output_height)rect->bottom=state->output_height;
	return rect->left<rect->right&&rect->top<rect->bottom;
}

static bool wm_activity_visible(
	const wm_state*state,const gui_window_manager_window*window,uint32_t desktop,
	const gui_window_manager_window*scene,uint32_t count
){
	struct wm_activity_rect rect,cover;
	if(!wm_activity_rect(state,window,desktop,&rect))return false;
	for(uint32_t i=0;i<count;i++){
		const gui_window_manager_window*above=&scene[i];
		/* A framed cover can have transparent corners. */
		if(above->z<=window->z||!(above->flags&WINDOW_STATE_OPAQUE)||above->border_width||
			wm_window_leaving(state,above)||
			!wm_activity_rect(state,above,desktop,&cover))continue;
		if(cover.left<=rect.left&&cover.top<=rect.top&&
			cover.right>=rect.right&&cover.bottom>=rect.bottom)return false;
	}
	return true;
}

static int wm_sync_activity(wm_state*state){
	gui_window_manager_status status;
	gui_window_manager_window*scene;
	gui_window_desktop desktop;
	int r=0;
	if(wm_read_scene(state,&status,&scene)<0)return -1;
	if(gui_window_client_desktop_get(&state->manager,WINDOW_UAPI_DESKTOP_ACTIVE,&desktop)<0){
		free(scene);
		return -1;
	}
	/* Withdraw the old foreground before granting focus to the next one. */
	for(unsigned pass=0;pass<2&&!r;pass++)for(uint32_t i=0;i<status.window_count;i++){
		gui_window_manager_window*window=&scene[i];
		bool visible,focused;
		if(!window->activity||window->activity==WINDOW_ACTIVITY_DESTROYED)continue;
		visible=wm_activity_visible(state,window,desktop.id,scene,status.window_count);
		focused=visible&&window->id==status.focused_id;
		if(focused!=(pass!=0))continue;
		if(visible==window_activity_draws(window->activity)&&
			focused==(window->activity==WINDOW_ACTIVITY_RESUMED))continue;
		if(gui_window_client_manager_activity(&state->manager,window->id,status.generation,visible,focused)<0){
			r=-1;
			break;
		}
		state->scene_dirty=true;
	}
	free(scene);
	return r;
}

/* Ends what a finger or the pointer was doing as the lock begins: no input may follow until it is gone. */
static void wm_lock_cancel_input(wm_state*state){
	state->tablet_split.dragging=false;
	if(state->border_drag.active)wm_border_resize_cancel(state,state->border_drag.slot);
	wm_gesture_abort(state);
	wm_touchpad_suspend(state);
}

/* The lock screen is gone, or its id another window's. The output stays locked. */
static void wm_lock_forget(wm_state*state){
	state->lock_id=0;
	state->lock_birth=0;
	state->locked=state->output_locked;
	state->changes|=WM_CHANGE_WINDOWS;
}

static void wm_lock_verify(wm_state*state){
	gui_window_manager_window window;
	if(!state->lock_id)return;
	if(gui_window_client_manager_window(&state->manager,WINDOW_QUERY_BY_ID,0,state->lock_id,0,&window)<0){
		if(errno!=ENOENT)return;
	}else if(window.birth==state->lock_birth)return;
	wm_lock_forget(state);
}

int wm_sync_all(wm_state*state){
	wm_gesture_extra*extra=state?state->gesture_extra:NULL;
	gui_window_manager_status before,after;
	gui_window_manager_window*windows;
	uint32_t apps_launcher_id,count,shell_window_id;
	uint64_t shell_window_birth;
	int32_t shell_owner_pid;
	bool shell_window_shown,target_present,locked,lock_present,focused_ime_window;
	uint32_t previous_ime_window_id;
	previous_ime_window_id=state->ime_window_id;
	/* A restriction may have come or gone elsewhere than in a call of this manager's. */
	wm_touchpad_sync(state);
	target_present=false;
	if(wm_read_scene(state,&before,&windows)<0)return -1;
	count=before.window_count;
	focused_ime_window = false;
	{
		bool focused_other_app = false;
		uint32_t effective_focus = before.focused_id;

		for (uint32_t index = 0; index < count; index++) {
			if (windows[index].id != before.focused_id)
				continue;
			if (windows[index].role == WINDOW_ROLE_IME &&
			    (windows[index].flags & WINDOW_STATE_VISIBLE))
				focused_ime_window = true;
			else if ((windows[index].flags & WINDOW_STATE_VISIBLE) &&
				 windows[index].role != WINDOW_ROLE_SHELL)
				focused_other_app = true;
			break;
		}
		if (state->ime_target && state->ime_target == state->shell_window_id &&
		    !focused_other_app)
			effective_focus = state->ime_target;
		wm_ime_sync_focus(
			state, previous_ime_window_id, effective_focus, focused_ime_window
		);
		uint32_t fps_overlay_id=0;
		uint32_t fps_overlay_z=0;
		uint32_t max_non_cursor_z=0;
		apps_launcher_id=0;
		shell_window_id=0;
		shell_window_birth=0;
		shell_owner_pid=0;
		shell_window_shown=false;
		state->ime_window_id=0;
		state->ime_window_birth=0;
		state->ime_window_role=WINDOW_ROLE_NONE;
		state->ime_owner_pid=0;
		state->ime_window_shown=false;
		state->output_locked=(before.flags&WINDOW_MANAGER_LOCKED)!=0;
		locked=state->output_locked;
		lock_present=false;
		for(uint32_t index=0;index<count;index++){
			if(windows[index].id==state->lock_id&&windows[index].birth==state->lock_birth)lock_present=true;
			if(state->ime_target&&windows[index].id==state->ime_target&&
				windows[index].birth==state->ime_target_birth&&
				(windows[index].flags&WINDOW_STATE_VISIBLE))target_present=true;
			if(wm_is_desktop_shell_surface(state,&windows[index])){
				shell_window_id=windows[index].id;
				shell_window_birth=windows[index].birth;
				shell_owner_pid=windows[index].owner_pid;
				shell_window_shown=(windows[index].flags&WINDOW_STATE_VISIBLE)!=0;
			}
			if(wm_is_system_window(&windows[index],WM_APPS_LAUNCHER_TITLE))
				apps_launcher_id=windows[index].id;
			if(!windows[index].owner_uid&&windows[index].role==WINDOW_ROLE_SHELL&&
				!strcmp(windows[index].title,"FPS Counter")){
				fps_overlay_id=windows[index].id;
				fps_overlay_z=windows[index].z;
			}else if((windows[index].flags&WINDOW_STATE_VISIBLE)&&
				windows[index].id!=state->cursor_id&&
				windows[index].z>max_non_cursor_z){
				max_non_cursor_z=windows[index].z;
			}
			if(windows[index].role==WINDOW_ROLE_IME)
				wm_note_ime_window(state,&windows[index]);
			/* A lock screen shown is no lock yet: that is the kernel's word alone. */
			if((windows[index].flags&WINDOW_STATE_VISIBLE)&&wm_is_system_window(&windows[index],"Boot Menu"))locked=true;
		}
		if(state->ime_visible&&!state->ime_window_id&&previous_ime_window_id){
			wm_ime_clear_target(state);
		}
		state->ime_focus_active=state->ime_target_active&&
			state->ime_window_id&&before.focused_id==state->ime_window_id;
		if(state->ime_target&&!target_present){
			state->ime_target=0;
			state->ime_target_birth=0;
			state->ime_last_target=0;
			wm_ime_clear_target(state);
		}
		if(state->lock_id&&!lock_present)wm_lock_forget(state);
		if(locked&&!state->locked)wm_lock_cancel_input(state);
		state->locked=locked;
		uint32_t previous_fps_overlay_id=state->fps_overlay_id;
		state->apps_launcher_id=apps_launcher_id;
		state->fps_overlay_id=fps_overlay_id;
		state->fps_overlay_z=fps_overlay_z;
		if(fps_overlay_id&&(fps_overlay_id!=previous_fps_overlay_id||
			fps_overlay_z<max_non_cursor_z))
			(void)wm_restack_cursor(state);
		if(!apps_launcher_id)state->launcher_restack_pending=false;
		else if(state->cursor_id)state->cursor_restack_pending=true;
		if(wm_select_shell_window(
			state,shell_window_id,shell_owner_pid,shell_window_birth,shell_window_shown
		)<0){
			free(windows);
			return -1;
		}
		wm_handheld_pause_reconcile(state,windows,count);
		if(extra&&(extra->split_ids[0]||extra->split_ids[1])){
			bool first=false,second=false;
			for(uint32_t index=0;index<count;index++){
				if(windows[index].id==extra->split_ids[0]&&
					(windows[index].flags&WINDOW_STATE_VISIBLE))first=true;
				if(windows[index].id==extra->split_ids[1]&&
					(windows[index].flags&WINDOW_STATE_VISIBLE))second=true;
			}
			if((!first||!second)&&wm_gesture_clear_layout(state)<0){
				free(windows);
				return -1;
			}
		}
		if(extra&&extra->float_id){
			bool present=false;
			for(uint32_t index=0;index<count;index++)
				if(windows[index].id==extra->float_id&&
					(windows[index].flags&WINDOW_STATE_VISIBLE))present=true;
			if(!present&&wm_gesture_clear_layout(state)<0){
				free(windows);
				return -1;
			}
		}
		/* A client may disappear between manager snapshots; reap its chrome. */
		for(size_t frame_index=0;frame_index<state->frame_count;frame_index++){
			wm_frame*frame=state->frames[frame_index];
			bool client_present=false;
			if(!frame||!frame->alive)continue;
			for(uint32_t window_index=0;window_index<count;window_index++)
				if(windows[window_index].id==frame->client_id&&windows[window_index].birth==frame->client_birth){
					client_present=true;
					break;
				}
			if(!client_present)wm_destroy_frame(state,frame);
		}
		for(size_t index=0;index<state->fullscreen_count;){
			bool present=false;
			for(uint32_t window_index=0;window_index<count&&!present;window_index++)
				present=windows[window_index].id==state->fullscreen_refs[index].id&&
					windows[window_index].birth==state->fullscreen_refs[index].birth;
			if(present)index++;
			else state->fullscreen_refs[index]=state->fullscreen_refs[--state->fullscreen_count];
		}
		for(size_t index=0;index<state->cutout_extend_count;){
			bool present=false;
			for(uint32_t window_index=0;window_index<count&&!present;window_index++)
				present=windows[window_index].id==state->cutout_extend_ids[index];
			if(present)index++;
			else state->cutout_extend_ids[index]=
				state->cutout_extend_ids[--state->cutout_extend_count];
		}
		if(wm_sync_global_chrome(state,windows,count)<0){
			free(windows);
			return -1;
		}
		/*
		 * Decorating and insetting emit manager events. Requiring the
		 * generation to stay frozen after those mutations made the first
		 * framed client (Terminal) fail open with EAGAIN forever.
		 */
		/* A kiosk stays covered through a change of the output. */
		const aux_lv_window*cover=state->kiosk_cover;
		if(wm_kiosk_cover_sync(state)<0)
			aux_log(AUX_LOG_ERR,"window-manager","cover the kiosk: %s",strerror(errno));
		/* One which failed is made at the next event: the old one is still of another size. */
		else if(state->kiosk.active&&state->kiosk_cover!=cover)(void)wm_kiosk_stack(state);
		for(uint32_t index=0;index<count;index++){
			gui_window_manager_window*window=&windows[index];
			if(!wm_kiosk_window_allowed(state,window)){
				wm_kiosk_record_hidden(
					state,(wm_window_ref){window->id,window->birth},
					(window->flags&WINDOW_STATE_VISIBLE)!=0,
					wm_is_fullscreen(state,(wm_window_ref){window->id,window->birth})
				);
				if(window->flags&WINDOW_STATE_VISIBLE&&
					wm_manager_set_visible(state,window->id,false)<0&&errno!=ENOENT){
					free(windows);
					return -1;
				}
				wm_remove_client(state,window->id);
				continue;
			}
			if(wm_should_decorate(state,window)){
				if(wm_update_frame(state,window)<0&&errno!=EBUSY&&errno!=EAGAIN){
					free(windows);
					return -1;
				}
			}else if(wm_is_frame_window(state,window->id)){
				/* A frame owns this window; its client may have just closed. */
				continue;
			}else{
				wm_remove_client(state,window->id);
				if((window->flags&WINDOW_STATE_VISIBLE)&&
					wm_apply_mobile_inset(state,window)<0){
					free(windows);
					return -1;
				}
			}
		}
		for(uint32_t index=0;index<count;index++){
			gui_window_manager_window fresh;
			if(windows[index].flags&WINDOW_STATE_MANAGER||
				wm_is_frame_window(state,windows[index].id))continue;
			if(gui_window_client_manager_window(
				&state->manager,WINDOW_QUERY_BY_ID,0,windows[index].id,0,&fresh
			)<0){
				if(errno==ENOENT)continue;
				free(windows);
				return -1;
			}
			windows[index]=fresh;
		}
		if(state->arrange_fold){
			gui_window_desktop active={.id=WINDOW_UAPI_DESKTOP_DEFAULT};
			if(!(state->manager.caps.features&WINDOW_FEATURE_DESKTOPS)||
				gui_window_client_desktop_get(&state->manager,
					WINDOW_UAPI_DESKTOP_ACTIVE,&active)==0){
				if(wm_tabletop_arrange(state,windows,count,active.id)||
					state->tablet_split.active)
					state->arrange_fold=false;
			}
		}
		if(gui_window_client_manager_status(&state->manager,&after)<0){
			free(windows);
			return -1;
		}
		for(size_t index=0;index<state->transient_count;){
			struct wm_transient entry=state->transients[index];
			if(!wm_window_list_has_ref(windows,count,entry.child)){
				wm_state_transient_remove_ref(state,entry.child);
				index=0;
				continue;
			}
			if(!wm_window_list_has_ref(windows,count,entry.parent)){
				wm_state_transient_remove_ref(state,entry.parent);
				index=0;
				continue;
			}
			index++;
		}
		if(wm_configuration_sync(state,windows,count)<0){
			free(windows);
			return -1;
		}
		if(!wm_window_list_has_ref(
			windows,count,(wm_window_ref){state->ime_target,state->ime_target_birth}
		))wm_state_forget_window(
			state,(wm_window_ref){state->ime_target,state->ime_target_birth}
		);
		if(!wm_window_list_has_ref(
			windows,count,(wm_window_ref){state->ime_last_target,state->ime_last_birth}
		))wm_state_forget_window(
			state,(wm_window_ref){state->ime_last_target,state->ime_last_birth}
		);
		/* Gone without a word, as when it crashed, or its id is another's by now. */
		bool modal_gone=state->modal_id&&!wm_window_list_has_ref(
			windows,count,(wm_window_ref){state->modal_id,state->modal_birth}
		);
		free(windows);
		if(modal_gone)wm_modal_restore(state);
		for(size_t index=0;index<state->transient_count;index++){
			wm_window_ref parent=state->transients[index].parent;
		bool nested=false;
		for(size_t j=0;j<state->transient_count;j++)
			if(wm_ref_equal(state->transients[j].child,parent))nested=true;
		if(nested)continue;
			if(wm_transient_follow_parent(state,parent,0)<0)return -1;
		}
		if(wm_transient_recenter_all(state)<0)return -1;
		if(gui_window_client_manager_status(&state->manager,&after)<0)return -1;
		state->manager_generation=after.generation;
		if(wm_kiosk_enforce(state)<0&&errno!=ENOENT)return -1;
		return 0;
	}
}

/* The entry of the list a bus object's Outputs answers, whose key has the number. */
static int wm_output_entry(
	wm_state*state,const char*path,const char*key,int64_t number,ipcbus_result*result,ipcbus_view*entry
){
	ipcbus_view list;
	if(ipcbus_call_method(state->bus,path,"Outputs",NULL,result)<0)return -1;
	if(result->status<0){errno=-result->status;return -1;}
	list=result->value;
	if(ipcbus_view_type(list)==IPCBUS_TYPE_MAP)list=ipcbus_view_get(list,"outputs");
	for(size_t index=0;index<ipcbus_view_count(list);index++){
		int64_t value;
		*entry=ipcbus_view_at(list,index);
		if(ipcbus_view_int(ipcbus_view_get(*entry,key),&value)&&value==number)return 0;
	}
	errno=ENODEV;
	return -1;
}

/*
 * The display turns by its setting /display/rotation/<device>, whoever asks; the
 * session then lays the output out again. Window and display side of an output
 * have the endpoint in common.
 */
static int wm_turn_output(wm_state*state,const uint32_t*rotation,uint32_t*shown){
	ipcbus_result window={0},display={0};
	ipcbus_value*setting=NULL;
	ipcbus_view entry;
	int64_t endpoint,degrees;
	const char*device;
	char path[CONF_PATH_MAX];
	int length,saved,r=-1;
	if(wm_output_entry(state,"/kernel/window","index",state->output,&window,&entry)<0)goto out;
	errno=EPROTO;
	if(!ipcbus_view_int(ipcbus_view_get(entry,"endpoint"),&endpoint)||
		!ipcbus_view_int(ipcbus_view_get(entry,"rotation"),&degrees)||degrees<0||degrees>270)goto out;
	*shown=(uint32_t)degrees;
	if(!rotation){r=0;goto out;}
	if(wm_output_entry(state,"/kernel/display","id",endpoint,&display,&entry)<0)goto out;
	errno=EPROTO;
	if(!(device=ipcbus_view_string(ipcbus_view_get(entry,"device"),NULL))||!device[0])goto out;
	length=snprintf(path,sizeof(path),"/display/rotation/%s",device);
	if(length<0||(size_t)length>=sizeof(path)){errno=ENAMETOOLONG;goto out;}
	for(char*c=path+sizeof("/display/rotation/")-1;*c;c++)if(*c=='/')*c='-';
	if(!(setting=ipcbus_value_int(*rotation)))goto out;
	r=conf_set(state->bus,CONF_NAMESPACE_SYSTEM,path,setting);
out:
	saved=errno;
	ipcbus_value_free(setting);
	ipcbus_result_release(state->bus,&display);
	ipcbus_result_release(state->bus,&window);
	errno=saved;
	return r;
}

static int wm_state_turn(wm_state*state,const uint32_t*rotation,uint32_t*shown){
	return (state->turn_output?state->turn_output:wm_turn_output)(state,rotation,shown);
}

int wm_state_request_rotation(wm_state*state,uint32_t rotation){
	uint32_t shown;
	if(!state||(rotation!=0&&rotation!=90&&rotation!=180&&rotation!=270)){
		errno=EINVAL;
		return -1;
	}
	if(!state->rotation_locked){
		if(wm_state_turn(state,&rotation,&shown)<0)return -1;
		/* One that the unlock could not turn to is older than this. */
		state->rotation_pending=false;
		return 0;
	}
	if(wm_state_turn(state,NULL,&shown)<0)return -1;
	/* Only the newest request waits; one back to the shown rotation cancels it. */
	state->rotation_pending=rotation!=shown;
	state->rotation_requested=rotation;
	return 0;
}

int wm_state_set_rotation_lock(wm_state*state,bool locked){
	uint32_t shown;
	if(!state){
		errno=EINVAL;
		return -1;
	}
	state->rotation_locked=locked;
	if(locked||!state->rotation_pending)
		return 0;
	/*
	 * The lock is off either way. The turn's asker has long been answered, so the
	 * request stays and the shell, which is told, says again that the lock is off.
	 */
	if(wm_state_turn(state,&state->rotation_requested,&shown)<0){
		int saved=errno;
		aux_log(AUX_LOG_WARN,"window-manager","turn output %u to %u degrees: %s",
			state->output,(unsigned)state->rotation_requested,strerror(saved));
		errno=saved;
		return -1;
	}
	state->rotation_pending=false;
	return 0;
}

static int wm_handle_manager_event(wm_state*state,const struct window_event*event){
	gui_window_manager_status status;
	gui_window_manager_window window;
	if((state->cursor_id&&event->window_id==state->cursor_id)||
		(state->resize_preview_id&&event->window_id==state->resize_preview_id)){
		if(event->manager.generation)
			state->manager_generation=event->manager.generation;
		return 0;
	}
	if((event->flags&WINDOW_EVENT_OVERFLOW)||
		!event->manager.generation||
		event->manager.generation!=state->manager_generation+1||
		event->window_id==WINDOW_UAPI_ID_AUTO)
		return wm_sync_all(state);
	if(event->type==WINDOW_EVENT_MANAGER_REMOVED){
		wm_window_ref restore={0};
		wm_frame*removed_frame=wm_find_client(state,event->window_id);
		if(state->transition.active&&state->transition.target.id==event->window_id)
			state->transition=(struct wm_window_transition){0};
		wm_window_ref removed={
			.id=event->window_id,
			.birth=removed_frame?removed_frame->client_birth:0,
		};
		for(size_t index=0;index<state->transient_count;index++)
			if(state->transients[index].child.id==event->window_id&&state->transients[index].modal){
				restore=state->transients[index].parent;
				break;
			}
		if(event->window_id==state->shell_window_id)
			wm_handheld_pause_release_all(state);
		else{
			int pause=wm_handheld_pause_find_id(state,event->window_id);
			if(pause>=0)wm_handheld_pause_remove(state,(size_t)pause,true);
		}
		(void)wm_remove_client(state,event->window_id);
		wm_configuration_remove(state,event->window_id);
		if(removed.birth)wm_state_forget_window(state,removed);
		/* A dialog has no frame to know its birth by, and would get the focus in place of its parent. */
		if(restore.id)wm_state_transient_remove(state,event->window_id);
		/*
		 * The parent gets back the focus its modal child had, not that of anyone
		 * else. A child gone before its focus was noted leaves the parent's here.
		 */
		if(restore.id&&(!state->raised_focus_id||state->raised_focus_id==event->window_id||
			state->raised_focus_id==restore.id)&&
			gui_window_client_manager_status(&state->manager,&status)==0&&
			(!status.focused_id||status.focused_id==WINDOW_UAPI_ID_AUTO||status.focused_id==event->window_id))
			(void)wm_manager_activate_ref(state,restore,false);
		if(event->window_id==state->modal_id)wm_modal_restore(state);
		if(event->window_id==state->lock_id)wm_lock_verify(state);
		if(event->window_id==state->apps_launcher_id){
			state->apps_launcher_id=0;
			state->launcher_restack_pending=false;
		}
		if(event->window_id==state->ime_window_id){
			wm_ime_clear_target(state);
			state->ime_window_id=0;
			state->ime_window_birth=0;
			state->ime_window_role=WINDOW_ROLE_NONE;
			state->ime_owner_pid=0;
			state->ime_window_shown=false;
			state->ime_focus_active=false;
		}
		state->manager_generation=event->manager.generation;
		state->arrange_fold=wm_fold_tabletop_active(state);
		if(!removed.birth)return wm_sync_all(state);
		if(event->window_id==state->shell_window_id){
			if(wm_select_shell_window(state,0,0,0,false)<0)return -1;
			return wm_sync_all(state);
		}
		return wm_sync_all(state);
	}
	if(event->type==WINDOW_EVENT_MANAGER_ADDED||
		event->type==WINDOW_EVENT_MANAGER_CHANGED){
		state->arrange_fold=wm_fold_tabletop_active(state);
		return wm_sync_all(state);
		}
	if(gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,event->window_id,
		event->manager.generation,&window
	)<0){
		if(errno==EAGAIN||errno==EBUSY||errno==ENOENT)return wm_sync_all(state);
		return -1;
	}
	if(state->kiosk.active&&!wm_kiosk_window_allowed(state,&window)){
		wm_kiosk_record_hidden(
			state,(wm_window_ref){window.id,window.birth},(window.flags&WINDOW_STATE_VISIBLE)!=0,
			wm_is_fullscreen(state,(wm_window_ref){window.id,window.birth})
		);
		if((window.flags&WINDOW_STATE_VISIBLE)&&
			wm_manager_set_visible(state,window.id,false)<0&&errno!=ENOENT)return -1;
		wm_remove_client(state,window.id);
		state->manager_generation=event->manager.generation;
		return 0;
	}
	if(wm_is_desktop_shell_surface(state,&window)){
		if(wm_select_shell_window(
			state,window.id,window.owner_pid,window.birth,
			(window.flags&WINDOW_STATE_VISIBLE)!=0
		)<0)return -1;
	}else if(window.id==state->shell_window_id){
		if(wm_select_shell_window(state,0,0,0,false)<0)return -1;
	}
	wm_handheld_pause_check_window(
		state,window.id,window.birth,window.owner_pid,
		(window.flags&WINDOW_STATE_VISIBLE)!=0
	);
	if(wm_is_system_window(&window,WM_APPS_LAUNCHER_TITLE)){
		state->apps_launcher_id=window.id;
		if(state->cursor_id)state->cursor_restack_pending=true;
	}else if(window.id==state->apps_launcher_id){
		state->apps_launcher_id=0;
		state->launcher_restack_pending=false;
	}
	if(!window.owner_uid&&window.role==WINDOW_ROLE_SHELL&&
		!strcmp(window.title,"FPS Counter")){
		bool is_new=state->fps_overlay_id!=window.id;
		state->fps_overlay_id=window.id;
		state->fps_overlay_z=window.z;
		if(is_new)(void)wm_restack_cursor(state);
	}else if(window.id==state->fps_overlay_id){
		state->fps_overlay_id=0;
		state->fps_overlay_z=0;
	}else if(state->fps_overlay_id&&window.id!=state->cursor_id&&
		(window.flags&WINDOW_STATE_VISIBLE)&&window.z>state->fps_overlay_z){
		(void)wm_restack_cursor(state);
	}
	if(window.role==WINDOW_ROLE_IME)wm_note_ime_window(state,&window);
	if(state->kiosk.active&&wm_kiosk_policy_allows(&state->kiosk,window.id,window.birth)){
		if(wm_kiosk_enforce(state)<0&&errno!=ENOENT)return -1;
	}else if(wm_should_decorate(state,&window)){
		if(wm_update_frame(state,&window)<0&&errno!=EBUSY&&errno!=EAGAIN)
			return -1;
	}else{
		(void)wm_remove_client(state,window.id);
		if(wm_apply_mobile_inset(state,&window)<0)return -1;
	}
	/* Resizing/insetting commits a new allocation asynchronously. */
	if(!(window.flags&WINDOW_STATE_MANAGER)){
		gui_window_manager_window fresh;
		if(gui_window_client_manager_window(
			&state->manager,WINDOW_QUERY_BY_ID,0,window.id,0,&fresh
		)<0){
			if(errno==ENOENT)return wm_sync_all(state);
			return -1;
		}
		window=fresh;
	}
	state->manager_generation=event->manager.generation;
	if(wm_transient_follow_parent(state,(wm_window_ref){window.id,window.birth},0)<0&&errno!=ENOENT)return -1;
	if(wm_transient_recenter(state,(wm_window_ref){window.id,window.birth})<0)return -1;
	if(wm_configuration_update(state,&window)<0){
		struct wm_configuration_entry*entry=wm_configuration_find(state,window.id);
		/* Keep the manager alive when only channel delivery needs a retry. */
		if(!entry||!entry->bus.event_pending)return -1;
	}
	return 0;
}

/* ---------------------------------------------------------------- the bus */

static int32_t wm_bus_error(ipcbus_call*call,int error){
	const char*name;
	if(error<=0)error=EIO;
	switch(error){
		case ENOENT:name=WM_BUS_ERROR "NoSuchWindow";break;
		case EINVAL:name=WM_BUS_ERROR "InvalidArguments";break;
		case EACCES:
		case EPERM:name=WM_BUS_ERROR "AccessDenied";break;
		case EAGAIN:name=WM_BUS_ERROR "TryAgain";break;
		case E2BIG:name=WM_BUS_ERROR "TooLarge";break;
		default:name=WM_BUS_ERROR "Failed";break;
	}
	(void)ipcbus_reply_error(call,-error,name,strerror(error));
	return -error;
}

/* A newly created shell may not have reached the manager event queue yet. */
static int wm_require_shell_window(wm_state*state){
	if(!state){errno=EINVAL;return -1;}
	if(!state->shell_window_id&&wm_sync_all(state)<0)return -1;
	if(!state->shell_window_id){errno=EACCES;return -1;}
	return 0;
}

static int wm_require_shell_authority(
	wm_state*state,const ipcbus_message*message
){
	gui_window_manager_window shell={0};
	if(!state||!message){errno=EINVAL;return -1;}
	if(wm_require_shell_window(state)<0||gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,state->shell_window_id,0,&shell
	)<0||!wm_send_input_authorized(&shell,message->tgid,message->role)){
		errno=EACCES;
		return -1;
	}
	return 0;
}

/* A screenshot is the ADB shell's to take, as the administrator's. */
static bool wm_screenshot_uid_authorized(const ipcbus_message*message){
	return message->uid==0||message->uid==ADB_SHELL_UID;
}

/*
 * Input made out of nothing, a key or a raw device event, is the
 * administrator's and the system's own: root's shell with the admin role,
 * and the services of the units the unit file of the manager's session
 * lists. Not a root with no role, which is what a service that drops its
 * role, or execs another image, becomes, nor the ADB shell uid, the manager
 * or accessibility roles, or a service of another unit, whatever
 * capabilities it holds as root.
 */
static bool wm_input_caller_authorized(const ipcbus_message*message){
	return ipcbus_peer_admin_or_unit(message,WM_INPUT_CALLERS_ENV);
}

static bool wm_supervisor_caller(int bus,const wm_state*state,const ipcbus_message*message){
	return state&&message&&message->bus&&message->role==AUX_ROLE_SERVICE&&
		ipcbus_peer_in_unit(bus,message,"desktop-session")&&
		message->tgid==state->trust.supervisor_tgid&&
		(!state->trust.supervisor_bus||message->bus==state->trust.supervisor_bus)&&
		wm_pidfd_alive(state->trust.supervisor_fd);
}

static int wm_authorize_window_control(
	wm_state*state,const ipcbus_message*message,uint32_t id
){
	gui_window_manager_window window={0};
	if(!state||!message||!id){errno=EINVAL;return -1;}
	if(gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,id,0,&window
	)<0)return -1;
	if(window.owner_pid==message->tgid)return 0;
	if(wm_trust_shell(state,message))return 0;
	return wm_require_shell_authority(state,message);
}

static int32_t wm_bus_reply(ipcbus_call*call,ipcbus_writer*writer){
	int32_t result;
	if(writer->error)result=wm_bus_error(call,writer->error);
	else if(ipcbus_reply_writer(call,0,writer)<0)result=-errno;
	else result=0;
	ipcbus_writer_fini(writer);
	return result;
}

static void wm_migration_client_release(wm_state*state,size_t slot,bool destroy){
	if(!state||slot>=WM_MIGRATION_CLIENT_MAX||!state->migration_client_used[slot])return;
	if(destroy)(void)gui_window_client_destroy(&state->migration_clients[slot]);
	(void)gui_window_client_close(&state->migration_clients[slot]);
	state->migration_client_used[slot]=false;
}

static bool wm_migration_client_closed(wm_state*state,size_t slot,const struct window_event*event){
	if(!state||!event||slot>=WM_MIGRATION_CLIENT_MAX||
		!state->migration_client_used[slot]||event->type!=WINDOW_EVENT_DESTROYED||
		event->window_id!=state->migration_clients[slot].id)return false;
	wm_migration_client_release(state,slot,false);
	return true;
}

static void wm_migration_clients_poll(wm_state*state){
	struct window_event event;
	for(size_t slot=0;slot<WM_MIGRATION_CLIENT_MAX;slot++){
		if(!state->migration_client_used[slot])continue;
		int result;
		while((result=gui_window_client_next_event(&state->migration_clients[slot],&event))>0)
			if(wm_migration_client_closed(state,slot,&event))break;
		if(result<0&&(errno==ECONNRESET||errno==ENODEV||errno==ENOENT))
			wm_migration_client_release(state,slot,false);
	}
}

static void wm_bus_int(ipcbus_writer*writer,const char*key,int64_t value){
	ipcbus_write_key(writer,key);
	ipcbus_write_int(writer,value);
}

static void wm_bus_bool(ipcbus_writer*writer,const char*key,bool value){
	ipcbus_write_key(writer,key);
	ipcbus_write_bool(writer,value);
}

static void wm_bus_string(ipcbus_writer*writer,const char*key,const char*value){
	ipcbus_write_key(writer,key);
	ipcbus_write_string(writer,value);
}

/* The Workarea property's value, into a writer the caller finishes with. */
static void wm_bus_workarea(ipcbus_writer*writer,uint32_t top,uint32_t bottom){
	ipcbus_writer_init(writer,NULL,0);
	ipcbus_write_map_begin(writer);
	wm_bus_int(writer,"top",top);
	wm_bus_int(writer,"bottom",bottom);
	ipcbus_write_map_end(writer);
}

static int wm_fold_property_access(int property){
	struct{
		struct posix_acl_xattr_header header;
		struct posix_acl_xattr_entry entries[6];
	}acl={
		.header={POSIX_ACL_XATTR_VERSION},
		.entries={
			{ACL_USER_OBJ,ACL_READ,ACL_UNDEFINED_ID},
			{ACL_USER,ACL_READ,WINDOW_SESSION_APP_UID},
			{ACL_GROUP_OBJ,0,ACL_UNDEFINED_ID},
			{ACL_GROUP,ACL_READ,WINDOW_GUI_CLIENT_GID},
			{ACL_MASK,ACL_READ,ACL_UNDEFINED_ID},
			{ACL_OTHER,0,ACL_UNDEFINED_ID},
		},
	};
	if(ipcbus_set_acl(property,&acl,sizeof(acl))<0||
		ipcbus_chmod(property,0440)<0)return -1;
	return 0;
}

static void wm_fold_publish(wm_state*state){
	gui_rect panes[2]={0};
	gui_fold_posture posture;
	wm_frame_geometry workspace;
	bool tabletop=false;
	bool tv=state->form_factor==GUI_FORM_FACTOR_TV||
		(state->output_features&WINDOW_FEATURE_TV_SINK);
	ipcbus_writer writer;
	int rc;
	/*
	 * The shell follows this for a touch panel of the device's own, hinge or not: docking changes it.
	 * A panel neither measured nor described is left to the shell. Once published, keep it current.
	 * Applications cannot read the chosen mode: tell them which layout a television runs.
	 */
	if(!tv&&wm_shell_untold(state))return;
	posture=wm_fold_selected_posture(state);
	if(posture==GUI_FOLD_TABLETOP&&state->tablet_layout&&
		wm_frame_workspace_geometry(state,&workspace)==0&&
		workspace.y>=0&&workspace.y<=INT32_MAX){
		gui_rect work={
			.x=(int32_t)workspace.x,.y=(int32_t)workspace.y,
			.width=workspace.width,.height=workspace.height,
		};
		tabletop=gui_tabletop_regions(&work,state->output_height,
			state->hinge_gap,panes);
	}
	if(state->fold_property>=0&&state->fold_shown==posture&&
		state->fold_factor==state->form_factor&&
		!memcmp(state->fold_regions,panes,sizeof(panes)))return;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"desktopType");
	ipcbus_write_string(&writer,gui_form_factor_name(state->form_factor));
	ipcbus_write_key(&writer,"posture");
	ipcbus_write_string(&writer,gui_fold_posture_name(posture));
	ipcbus_write_key(&writer,"regions");
	ipcbus_write_array_begin(&writer);
	for(unsigned index=0;tabletop&&index<2;index++){
		ipcbus_write_map_begin(&writer);
		wm_bus_int(&writer,"x",panes[index].x);
		wm_bus_int(&writer,"y",panes[index].y);
		wm_bus_int(&writer,"width",panes[index].width);
		wm_bus_int(&writer,"height",panes[index].height);
		ipcbus_write_map_end(&writer);
	}
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	if(state->fold_property<0){
		state->fold_property=ipcbus_create_property_writer(state->bus,
			state->bus_path,"FoldLayout",IPCBUS_PROP_READONLY,&writer,NULL,NULL);
		rc=state->fold_property;
		if(rc>=0&&wm_fold_property_access(state->fold_property)<0){
			int saved=errno;
			(void)ipcbus_close(state->fold_property);
			state->fold_property=-1;
			errno=saved;
			rc=-1;
		}
	}else rc=ipcbus_property_set_writer(state->fold_property,&writer);
	ipcbus_writer_fini(&writer);
	if(rc<0)return;
	state->fold_shown=posture;
	state->fold_factor=state->form_factor;
	memcpy(state->fold_regions,panes,sizeof(panes));
	state->changes|=WM_CHANGE_PREFS;
}

static void wm_hinge_changed(int bus,int handle,const ipcbus_message*message,
	void*data){
	wm_state*state=data;
	(void)bus,(void)handle,(void)message;
	state->hinge_dirty=true;
}

gui_fold_posture wm_fold_selected_posture(const wm_state*state){
	if(!state)return GUI_FOLD_UNKNOWN;
	if(state->hinge_selection==GUI_FOLD_TABLETOP&&
		state->rotation!=0&&state->rotation!=180)
		return GUI_FOLD_BOOK;
	return state->hinge_selection;
}

bool wm_fold_tabletop_active(const wm_state*state){
	return wm_fold_selected_posture(state)==GUI_FOLD_TABLETOP;
}

static void wm_fold_pending_clear(wm_state*state){
	state->hinge_pending=GUI_FOLD_UNKNOWN;
	state->hinge_pending_deadline_ms=0;
}

static void wm_fold_pending_arm(wm_state*state,gui_fold_posture posture){
	uint64_t now=wm_now_ms();
	state->hinge_pending=posture;
	state->hinge_pending_deadline_ms=now+WM_HINGE_STABILITY_MS;
	if(state->hinge_pending_deadline_ms<now)
		state->hinge_pending_deadline_ms=UINT64_MAX;
}

static gui_fold_posture wm_fold_debounce(wm_state*state,
	gui_fold_posture posture){
	gui_fold_posture selected=state->hinge_selection;
	if(posture==GUI_FOLD_BOOK){
		wm_fold_pending_clear(state);
		return gui_fold_selection(selected,posture);
	}
	if(posture==GUI_FOLD_UNKNOWN||posture==GUI_FOLD_CLOSED||
		selected==GUI_FOLD_UNKNOWN||selected==GUI_FOLD_CLOSED||
		!gui_fold_posture_adjacent(selected,posture)){
		wm_fold_pending_clear(state);
		return posture;
	}
	if(posture==selected){
		wm_fold_pending_clear(state);
		return selected;
	}
	/* A new sample restarts the quiet-period timer; no second sample is needed. */
	wm_fold_pending_arm(state,posture);
	return selected;
}

void wm_state_dispatch_hinge(wm_state*state){
	ipcbus_result sample={0};
	gui_fold_posture posture=GUI_FOLD_UNKNOWN;
	gui_fold_posture selection;
	bool timer_due;
	if(!state)return;
	timer_due=state->hinge_pending!=GUI_FOLD_UNKNOWN&&
		state->hinge_pending_deadline_ms&&
		wm_now_ms()>=state->hinge_pending_deadline_ms;
	if(!state->hinge_dirty&&!timer_due)return;
	if(state->hinge_dirty){
		state->hinge_dirty=false;
		if(ipcbus_read_property(state->bus,state->hinge_path,"HingeState",&sample)==0){
			posture=gui_fold_posture_read(sample.value);
			ipcbus_result_release(state->bus,&sample);
		}
		selection=wm_fold_debounce(state,posture);
	}else{
		posture=state->hinge_posture;
		selection=state->hinge_pending;
		wm_fold_pending_clear(state);
	}
	if(state->hinge_posture!=posture||state->hinge_selection!=selection){
		state->hinge_selection=selection;
		state->hinge_posture=posture;
		state->arrange_fold=wm_fold_tabletop_active(state);
		state->tablet_split.dragging=false;
		wm_recompute_layout(state);
		wm_restyle_all_chrome(state);
		(void)wm_sync_all(state);
	}else state->hinge_posture=posture;
	wm_fold_publish(state);
}

int wm_state_bind_hinge(wm_state*state,const char*path,uint32_t gap){
	if(!state||!path||path[0]!='/'||state->hinge_path[0]){errno=EINVAL;return -1;}
	if(strlen(path)>=sizeof(state->hinge_path)){errno=ENAMETOOLONG;return -1;}
	memcpy(state->hinge_path,path,strlen(path)+1);
	if(ipcbus_subscribe(state->bus,state->hinge_path,"Changed",
		wm_hinge_changed,state)<0){
		state->hinge_path[0]=0;
		return -1;
	}
	state->hinge_dirty=true;
	state->hinge_gap=gap;
	wm_state_dispatch_hinge(state);
	return state->fold_property<0?-1:0;
}

static void wm_bus_safe_area(ipcbus_writer*writer,const gui_safe_insets*insets){
	ipcbus_writer_init(writer,NULL,0);
	ipcbus_write_map_begin(writer);
	wm_bus_int(writer,"left",insets->left);
	wm_bus_int(writer,"top",insets->top);
	wm_bus_int(writer,"right",insets->right);
	wm_bus_int(writer,"bottom",insets->bottom);
	ipcbus_write_map_end(writer);
}

static void wm_bus_ime_status(ipcbus_writer*writer,const wm_state*state){
	ipcbus_writer_init(writer,NULL,0);
	ipcbus_write_map_begin(writer);
	wm_bus_int(writer,"id",state->ime_target);
	wm_bus_int(writer,"birth",(int64_t)state->ime_target_birth);
	wm_bus_bool(writer,"visible",wm_ime_visible_now(state));
	wm_bus_bool(writer,"touch",state->touch_typing||state->ime_requested);
	wm_bus_bool(writer,"field",state->ime_visible);
	wm_bus_bool(writer,"keyboard",state->keyboards!=0);
	wm_bus_bool(writer, "terminal", state->ime_terminal);
	ipcbus_write_map_end(writer);
}

__attribute__((weak)) void wm_ime_status_test_hook(bool touch){
	(void)touch;
}

__attribute__((weak)) void wm_ime_request_test_hook(bool requested){
	(void)requested;
}

void wm_bus_ime_update(wm_state*state){
	ipcbus_writer writer;
	bool visible, touch, field, keyboard, terminal;
	if(!state||state->ime_property<0)return;
	visible=wm_ime_visible_now(state);
	touch=state->touch_typing||state->ime_requested;
	field=state->ime_visible;
	keyboard=state->keyboards!=0;
	terminal = state->ime_terminal;
	if (state->ime_shown_target == state->ime_target &&
	    state->ime_shown_birth == state->ime_target_birth &&
	    state->ime_shown_visible == visible &&
	    state->ime_shown_touch == touch &&
	    state->ime_shown_field == field &&
	    state->ime_shown_keyboard == keyboard &&
	    state->ime_shown_terminal == terminal)
		return;
	wm_bus_ime_status(&writer,state);
	if(ipcbus_property_set_writer(state->ime_property,&writer)==0){
		state->ime_shown_target=state->ime_target;
		state->ime_shown_birth=state->ime_target_birth;
		state->ime_shown_visible=visible;
		state->ime_shown_touch=touch;
		state->ime_shown_field=field;
		state->ime_shown_keyboard=keyboard;
		state->ime_shown_terminal = terminal;
		wm_ime_status_test_hook(state->ime_shown_touch);
	}
	ipcbus_writer_fini(&writer);
}

/* A request's field of 0 to maximum: -1 and EINVAL when it is missing or out of range. */
static int wm_bus_number(const ipcbus_message*message,const char*key,uint32_t maximum,uint32_t*value){
	int64_t number;
	if(!ipcbus_view_int(ipcbus_view_get(message->value,key),&number)||number<0||number>maximum){
		errno=EINVAL;
		return -1;
	}
	*value=(uint32_t)number;
	return 0;
}

static int wm_bus_window(const ipcbus_message*message,uint32_t*id){
	if(wm_bus_number(message,"id",UINT32_MAX-1,id)<0)return -1;
	if(!*id){errno=EINVAL;return -1;}
	return 0;
}

/* Pixels a memfd holds, answered as a read-only SHM value with how to read them. */
static int32_t wm_bus_reply_pixels(
	ipcbus_call*call,int fd,uint32_t width,uint32_t height,uint32_t stride,uint64_t frame
){
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	wm_bus_int(&writer,"width",width);
	wm_bus_int(&writer,"height",height);
	wm_bus_int(&writer,"stride",stride);
	wm_bus_int(&writer,"frame",(int64_t)frame);
	ipcbus_write_key(&writer,"pixels");
	ipcbus_write_shm(&writer,fd,0,(uint64_t)stride*height,false);
	ipcbus_write_map_end(&writer);
	return wm_bus_reply(call,&writer);
}

static void wm_pin_target(wm_state*state,const gui_window_manager_window*window){
	state->manager.manager_target_id=window?window->id:0;
	state->manager.manager_target_birth=window?window->birth:0;
}

static int wm_user_target(
	wm_state*state,const ipcbus_message*message,uint32_t id,
	bool shell,gui_window_manager_window*window
){
	gui_window_desktop desktop;
	ipcbus_view pin=ipcbus_view_get(message->value,"birth");
	int64_t birth=0;
	if(state->locked||state->modal_id){errno=EBUSY;return -1;}
	if(pin.at&&(!ipcbus_view_int(pin,&birth)||birth<=0)){errno=EINVAL;return -1;}
	if(shell){
		if(birth){
			state->manager.manager_target_id=id;
			state->manager.manager_target_birth=(uint64_t)birth;
		}
		if(gui_window_client_manager_window(&state->manager,WINDOW_QUERY_BY_ID,0,id,0,window)<0)return -1;
		if(!birth&&!wm_owner_matches(message,window)){errno=EINVAL;return -1;}
	}else if(wm_owned_window(state,message,id,window)<0)return -1;
	if(birth&&window->birth!=(uint64_t)birth){errno=ESTALE;return -1;}
	if(message->uid||(shell&&birth)){
		if(gui_window_client_desktop_get(&state->manager,WINDOW_UAPI_DESKTOP_ACTIVE,&desktop)<0)return -1;
		if(window->desktop_id!=desktop.id){errno=ESTALE;return -1;}
	}
	wm_pin_target(state,window);
	return 0;
}

static bool wm_system_request_locked(wm_state*state,uint32_t id){
	gui_window_manager_window window;
	return wm_lock_screen_visible(state)&&
		gui_window_client_manager_window(&state->manager,WINDOW_QUERY_BY_ID,0,id,0,&window)==0&&
		!strcmp(window.title,"System request");
}

static bool wm_owned_foreground(wm_state*state,const ipcbus_message*message,const gui_window_manager_window*window){
	gui_window_manager_status status;
	gui_window_manager_window focus;
	int index;
	if(!(window->flags&WINDOW_STATE_VISIBLE))return false;
	if(gui_window_client_manager_status(&state->manager,&status)<0)return false;
	if(status.focused_id==window->id)return true;
	if((index=wm_transient_index(state,(wm_window_ref){window->id,window->birth}))<0)return false;
	return state->transients[index].parent.id==status.focused_id&&
		wm_owned_window(state,message,status.focused_id,&focus)==0&&
		focus.birth==state->transients[index].parent.birth;
}

/* Shows a window and gives it the focus, for the user or for its own application. */
static int wm_bring_window(wm_state*state,gui_window_manager_window window,bool user){
	const uint32_t id=window.id;
	wm_window_ref target={id,window.birth};
	wm_frame*frame=wm_find_frame(state,id);
	if(frame){
		if(frame->client_birth!=window.birth){errno=ESTALE;return -1;}
		bool was_visible=frame->visible;
		bool was_minimized=frame->minimized;
		if(wm_frame_restore(state,frame)<0)return -1;
		if(wm_manager_activate(state,frame->client_id,true)<0){
			int saved=errno;
			if(!was_visible)(void)wm_frame_set_visible(state,frame,false);
			frame->minimized=was_minimized;
			errno=saved;
			return -1;
		}
	}else{
		bool was_minimized=wm_minimized_remove(state,target);
		bool opening_same=state->transition.active&&!state->transition.closing&&
			state->transition.target.id==id&&
			state->transition.target.birth==window.birth;
		if(state->transition.active&&state->transition.target.id==id&&!opening_same){
			wm_transition_finish(state,true);
			if(wm_manager_query_ref(state,target,&window)<0)return -1;
		}
		if(!opening_same&&!(window.flags&WINDOW_STATE_VISIBLE)){
			wm_transition_start_open(state,&window);
		}else if(!opening_same&&wm_transition_eligible_window(state,&window)){
			wm_frame_geometry target_geometry={0};
			wm_window_ref ref={window.id,window.birth};
			if(wm_safe_area_window_geometry(
				state,&window,wm_is_fullscreen(state,ref),&target_geometry
			)==0&&(window.x!=target_geometry.x||window.y!=target_geometry.y))
				(void)wm_manager_transform_ref(
					state,ref,target_geometry.x,target_geometry.y,0,0,255U,0,false,60U
				);
		}
		if(!opening_same&&wm_manager_set_visible(state,id,true)<0){
			int saved=errno;
			if(was_minimized)(void)wm_minimized_add(state,target);
			errno=saved;
			return -1;
		}
		if(wm_manager_activate(state,id,true)<0){
			int saved=errno;
			if(was_minimized){
				(void)wm_manager_set_visible(state,id,false);
				(void)wm_minimized_add(state,target);
			}
			errno=saved;
			return -1;
		}
		if(window.activity&&!window_activity_draws(window.activity))
			(void)wm_sync_activity(state);
		(void)wm_restack_cursor(state);
	}
	wm_focus_observe(state,id,user);
	/* The event loop raises the focused pair after pending calls are answered. */
	state->raised_focus_id=0;
	if (!(state->transition.active && state->transition.waiting_first_frame)) {
		state->scene_dirty = true;
		(void)wm_scene_publish(state);
	}
	return 0;
}

/* Whether the user's shortcuts act on it: no part of the shell or the manager. */
static bool wm_shortcut_window(const wm_state*state,const gui_window_manager_window*window){
	return window->birth&&!(window->flags&WINDOW_STATE_MANAGER)&&!wm_is_shell_chrome(window)&&
		window->id!=state->shell_window_id&&window->id!=state->apps_launcher_id&&
		window->id!=state->ime_window_id;
}

/*
 * The applications on the desktop of the focused window: that one, then the others from the top
 * down, which is the latest used first.
 */
static int wm_switch_list(wm_state*state,const gui_window_manager_window*focused){
	gui_window_manager_status status;
	gui_window_manager_window window;
	int32_t depth[WM_SWITCH_CAPACITY];
	for(unsigned tries=0;tries<8U;tries++){
		size_t count=0;
		bool stale=false;
		if(gui_window_client_manager_status(&state->manager,&status)<0)return -1;
		for(uint32_t index=0;index<status.window_count;index++){
			int32_t z;
			size_t at;
			if(gui_window_client_manager_window(
				&state->manager,0,index,0,status.generation,&window
			)<0){
				if(errno!=EAGAIN)return -1;
				stale=true;
				break;
			}
			/* Nothing comes up over a lock screen or a boot menu. */
			if(wm_window_holds_screen(state,&window))return 0;
			if(window.desktop_id!=focused->desktop_id||!window.title[0]||
				!wm_shortcut_window(state,&window)||!wm_scene_task_window(state,&window))continue;
			z=window.id==focused->id?INT32_MAX:window.z;
			if(count==WM_SWITCH_CAPACITY){
				if(depth[count-1U]>=z)continue;
				count--;
			}
			for(at=count++;at&&depth[at-1U]<z;at--){
				depth[at]=depth[at-1U];
				state->switch_refs[at]=state->switch_refs[at-1U];
			}
			depth[at]=z;
			state->switch_refs[at]=(wm_window_ref){window.id,window.birth};
		}
		if(stale)continue;
		state->switch_count=count;
		state->switch_at=0;
		return 0;
	}
	errno=EAGAIN;
	return -1;
}

/*
 * Goes to the application used before this one, and with each Tab while Alt is held to the one
 * before that. What cannot be brought up now stays where it is; the shell follows as it does a
 * swipe along the bottom.
 */
static void wm_switch_application(wm_state*state,uint32_t focused){
	gui_window_manager_window window;
	/* The shell has the key itself while it is in front. */
	if(wm_manager_query_ref(state,(wm_window_ref){focused,0},&window)<0||
		!wm_shortcut_window(state,&window))return;
	if(!state->switch_count&&wm_switch_list(state,&window)<0)return;
	for(size_t step=1;step<state->switch_count;step++){
		size_t at=(state->switch_at+step)%state->switch_count;
		wm_window_ref ref=state->switch_refs[at];
		wm_manager_scope saved;
		if(wm_manager_query_ref(state,ref,&window)==0){
			saved=wm_manager_scope_begin_ref(state,ref);
			if(wm_manager_scope_end(state,saved,wm_bring_window(state,window,true))==0){
				state->switch_at=at;
				wm_navigation_publish(state,WM_NAV_ACTION_QUICK,ref.id);
				state->changes|=WM_CHANGE_WINDOWS;
				return;
			}
		}
		if(!wm_target_gone(errno))return;
	}
}

static void wm_close_application(wm_state*state,uint32_t focused){
	gui_window_manager_window window;
	wm_manager_scope saved;
	if(wm_manager_query_ref(state,(wm_window_ref){focused,0},&window)<0||
		!wm_shortcut_window(state,&window))return;
	saved=wm_manager_scope_begin_ref(state,(wm_window_ref){window.id,window.birth});
	(void)wm_manager_scope_end(state,saved,wm_manager_close(state,window.id,true));
}

int32_t wm_on_activate(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	gui_window_manager_window window;
	bool shell=wm_trust_shell(state,message);
	ipcbus_view seen=ipcbus_view_get(message->value,"rev");
	int64_t rev=0;
	uint32_t id;
	(void)bus;
	if(wm_bus_window(message,&id)<0)return wm_bus_error(call,errno);
	if(wm_authorize_window_control(state,message,id)<0)
		return wm_bus_error(call,errno);
	if(wm_system_request_locked(state,id))return wm_bus_error(call,EBUSY);
	if(!wm_kiosk_allows_window(state,id))return wm_bus_error(call,EPERM);
	if(wm_user_target(state,message,id,shell,&window)<0)return wm_bus_error(call,errno);
	if(!shell&&!wm_owned_foreground(state,message,&window))return wm_bus_error(call,EPERM);
	/* The caller went by the Scene at rev: a window that came up since keeps the focus. */
	if(seen.at&&(!ipcbus_view_int(seen,&rev)||rev<=0))return wm_bus_error(call,EINVAL);
	if(rev&&wm_scene_known(state,(uint64_t)rev)<0)return wm_bus_error(call,errno);
	/* The shell's choice of a window is the user's. */
	return wm_bring_window(state,window,shell)<0?wm_bus_error(call,errno):0;
}

static int32_t wm_close_window(wm_state*state,ipcbus_call*call,const ipcbus_message*message,bool ask){
	gui_window_manager_window window;
	uint32_t id;
	if(wm_bus_window(message,&id)<0||wm_user_target(state,message,id,true,&window)<0)
		return wm_bus_error(call,errno);
	if(!wm_scene_task_window(state,&window))return wm_bus_error(call,EPERM);
	if(state->kiosk.active)return wm_bus_error(call,EPERM);
	if(!(window.flags&WINDOW_STATE_VISIBLE))ask=false;
	if(wm_authorize_window_control(state,message,id)<0||wm_manager_close(state,id,ask)<0)
		return wm_bus_error(call,errno);
	return 0;
}

static int32_t wm_on_close(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	(void)bus;
	return wm_close_window(userdata,call,message,false);
}

static int32_t wm_on_request_close(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	(void)bus;
	return wm_close_window(userdata,call,message,true);
}

int32_t wm_on_move_window(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	uint32_t id,width,height,desktop;
	int64_t x,y;
	int refused;
	(void)bus;
	if((refused=wm_desktop_refusal(state)))return wm_bus_error(call,refused);
	if(wm_bus_window(message,&id)<0||
		!ipcbus_view_int(ipcbus_view_get(message->value,"x"),&x)||
		!ipcbus_view_int(ipcbus_view_get(message->value,"y"),&y)||
		wm_bus_number(message,"width",UINT32_MAX,&width)<0||
		wm_bus_number(message,"height",UINT32_MAX,&height)<0||
		wm_bus_number(message,"desktop",UINT32_MAX,&desktop)<0||
		!width||!height)return wm_bus_error(call,EINVAL);
	if(gui_window_client_manager_set_desktop(&state->manager,id,desktop,0)<0||
		gui_window_client_manager_move(&state->manager,id,x,y,0)<0||
		gui_window_client_manager_resize(&state->manager,id,width,height,0)<0)
		return wm_bus_error(call,errno);
	return 0;
}

static int wm_find_scene_window_birth(const char*path,uint32_t id,uint64_t*birth){
	struct wm_window_info*windows;
	size_t count=0;
	int result=-1;
	if(!path||!id||!birth){errno=EINVAL;return -1;}
	if(!(windows=calloc(WM_SCENE_TASK_MAX,sizeof(*windows))))return -1;
	if(gui_wm_client_scene_tasks(path,windows,WM_SCENE_TASK_MAX,&count)<0)goto out;
	for(size_t index=0;index<count&&index<WM_SCENE_TASK_MAX;index++)
		if(windows[index].id==id&&windows[index].birth){
			*birth=windows[index].birth;
			result=0;
			break;
		}
	if(result<0)errno=ENOENT;
out:
	free(windows);
	return result;
}

int32_t wm_on_migrate_window(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	gui_window_create_options options={0};
	gui_window_info info;
	const char*source_path;
	char source[WM_BUS_PATH_MAX];
	size_t source_length,bytes;
	void*pixels=NULL,*mapped;
	uint32_t id,width,height,desktop,replacement=0;
	size_t slot;
	gui_window_client*destination;
	int64_t x,y;
	uint64_t birth;
	ipcbus_writer reply;
	int result=0;
	(void)bus;
	if(!wm_input_caller_authorized(message))return wm_bus_error(call,EPERM);
	/* Refused whole: neither another output is read nor a window made here. */
	int refused=wm_desktop_refusal(state);
	if(refused)return wm_bus_error(call,refused);
	source_path=ipcbus_view_string(ipcbus_view_get(message->value,"sourcePath"),&source_length);
	if(!source_path||!source_length||source_length>=WM_BUS_PATH_MAX||
		strncmp(source_path,WM_BUS_PREFIX,strlen(WM_BUS_PREFIX))||
		!source_path[strlen(WM_BUS_PREFIX)]||
		strspn(source_path+strlen(WM_BUS_PREFIX),"0123456789")!=
			source_length-strlen(WM_BUS_PREFIX)||
		wm_bus_window(message,&id)<0||
		!ipcbus_view_int(ipcbus_view_get(message->value,"x"),&x)||
		!ipcbus_view_int(ipcbus_view_get(message->value,"y"),&y)||
		wm_bus_number(message,"width",WINDOW_MANAGER_SNAPSHOT_MAX_WIDTH,&width)<0||
		wm_bus_number(message,"height",WINDOW_MANAGER_SNAPSHOT_MAX_HEIGHT,&height)<0||
		wm_bus_number(message,"desktop",UINT32_MAX,&desktop)<0||!width||!height)
		return wm_bus_error(call,EINVAL);
	if((uint64_t)width*height>SIZE_MAX/4U){errno=EOVERFLOW;return wm_bus_error(call,errno);}
	bytes=(size_t)width*height*4U;
	if(!(pixels=malloc(bytes)))return wm_bus_error(call,ENOMEM);
	memcpy(source,source_path,source_length);source[source_length]=0;
	if(wm_find_scene_window_birth(source,id,&birth)<0){result=errno;goto out;}
	if(gui_wm_client_snapshot(source,id,birth,width,height,pixels,bytes,NULL)<0){result=errno;goto out;}
	for(slot=0;slot<WM_MIGRATION_CLIENT_MAX;slot++)
		if(!state->migration_client_used[slot])break;
	if(slot==WM_MIGRATION_CLIENT_MAX){result=ENOSPC;goto out;}
	destination=&state->migration_clients[slot];
	gui_window_client_init(destination);
	state->migration_client_used[slot]=true;
	/* Keep this client alive: its bus owns the destination surface. */
	if(gui_window_client_open_path(destination,state->manager.path)<0){result=errno;goto out_target;}
	options=(gui_window_create_options){
		.flags=WINDOW_CREATE_NO_KEYBOARD_FOCUS,.desktop_id=desktop,.x=x,.y=y,
		.width=width,.height=height,.format=WINDOW_FORMAT_BGRA8888,.opacity=255,
	};
	if(gui_window_client_create(destination,&options,&replacement)<0){result=errno;goto out_target;}
	if(gui_window_client_map(destination)<0){result=errno;goto out_destroy;}
	if(gui_window_client_get_info(destination,&info)<0){result=errno;goto out_destroy;}
	mapped=gui_window_client_pixels(destination);
	if(!mapped||gui_window_client_mapping_size(destination)<bytes){result=ENOSPC;goto out_destroy;}
	memcpy(mapped,pixels,bytes);
	if(gui_window_client_present(destination,true,0,NULL)<0||
		gui_window_client_set_visible(destination,true,0)<0||
		gui_window_client_manager_focus(&state->manager,replacement,true,0)<0){
		result=errno;goto out_destroy;
	}
	if(gui_wm_client_close(source,id,birth)<0){
		/* The destination is valid even when the source has already gone. */
		if(errno!=ENOENT)result=errno;
	}
	ipcbus_writer_init(&reply,NULL,0);ipcbus_write_map_begin(&reply);
	ipcbus_write_key(&reply,"id");ipcbus_write_int(&reply,replacement);
	ipcbus_write_map_end(&reply);
	result=wm_bus_reply(call,&reply);
	free(pixels);
	return result;
out_destroy:
out_target:
	wm_migration_client_release(state,slot,true);
out:
	free(pixels);
	return wm_bus_error(call,result?:EIO);
}

/* Whether id is the window the focus is held to, or for a modal its dialog or the input method. */
static bool wm_route_allows_window(wm_state*state,wm_window_ref held,uint32_t id,bool locked){
	gui_window_manager_window window;
	if(gui_window_client_manager_window(&state->manager,WINDOW_QUERY_BY_ID,0,id,0,&window)<0)return false;
	if(id==held.id&&window.birth==held.birth)return true;
	if(locked)return false;
	wm_window_ref leaf=wm_state_transient_modal_leaf(state,held);
	return (id==leaf.id&&window.birth==leaf.birth)||
		(id==state->ime_window_id&&window.birth==state->ime_window_birth);
}

/* Focus asked for on behalf of the input: refused, where wm_manager_focus() would give it to the holder. */
static int wm_route_focus(wm_state*state,uint32_t id){
	wm_lock_verify(state);
	bool locked=state->locked||state->output_locked;
	wm_window_ref held=wm_focus_holder(state);
	if((locked&&(!held.id||held.id!=state->lock_id))||
		(held.id&&!wm_route_allows_window(state,held,id,locked))||
		wm_system_request_locked(state,id)){errno=EBUSY;return -1;}
	if(!wm_kiosk_allows_window(state,id)){errno=EPERM;return -1;}
	return gui_window_client_manager_focus(&state->manager,id,true,0);
}

int32_t wm_on_focus_window(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	uint32_t id;
	(void)bus;
	if(wm_bus_window(message,&id)<0||wm_route_focus(state,id)<0)
		return wm_bus_error(call,errno);
	return 0;
}

int32_t wm_on_freeze_input(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	uint32_t id;
	int refused;
	(void)bus;
	if(wm_bus_window(message,&id)<0)return wm_bus_error(call,errno);
	if((refused=wm_window_refusal(state,id)))return wm_bus_error(call,refused);
	if(gui_window_client_manager_cancel_touches(&state->manager,id,0)<0)
		return wm_bus_error(call,errno);
	return 0;
}

int32_t wm_on_route_input(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	uint32_t id;
	int64_t generation;
	(void)bus;
	if(!wm_input_caller_authorized(message))return wm_bus_error(call,EPERM);
	if(wm_bus_window(message,&id)<0||
		!ipcbus_view_int(ipcbus_view_get(message->value,"generation"),&generation)||generation<=0||
		wm_route_focus(state,id)<0)
		return wm_bus_error(call,errno);
	(void)generation;
	return 0;
}

int32_t wm_on_placeholder(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	uint32_t id;
	bool visible;
	int refused;
	(void)bus;
	if(wm_bus_window(message,&id)<0||
		!ipcbus_view_bool(ipcbus_view_get(message->value,"visible"),&visible))
		return wm_bus_error(call,errno);
	if((refused=wm_window_refusal(state,id)))return wm_bus_error(call,refused);
	/* Under a kiosk nothing is shown over it: what was asked for is kept for when that ends. */
	if(state->kiosk.active){
		gui_window_manager_window window;
		if(gui_window_client_manager_window(&state->manager,WINDOW_QUERY_BY_ID,0,id,0,&window)<0)
			return wm_bus_error(call,errno);
		wm_window_ref target={id,window.birth};
		if(!state->kiosk_hidden){
			if(!(state->kiosk_hidden=calloc(WM_KIOSK_HIDDEN_MAX,sizeof(*state->kiosk_hidden))))
				return wm_bus_error(call,ENOMEM);
			state->kiosk_hidden_capacity=WM_KIOSK_HIDDEN_MAX;
		}
		wm_kiosk_record_hidden(state,target,visible,wm_is_fullscreen(state,target));
		bool kept=false;
		for(size_t index=0;index<state->kiosk_hidden_count;index++)
			if(wm_ref_equal(state->kiosk_hidden[index].target,target))
				state->kiosk_hidden[index].visible=visible,kept=true;
		if(!kept)return wm_bus_error(call,ENOSPC);
		if(visible)return 0;
	}
	if(gui_window_client_manager_set_visible(&state->manager,id,visible,0)<0)
		return wm_bus_error(call,errno);
	return 0;
}

static int32_t wm_frame_call(ipcbus_call*call,const ipcbus_message*message,wm_state*state,uint32_t type){
	ipcbus_writer writer;
	gui_window_manager_window window;
	bool shell=type!=WM_FRAME_REQUEST_MINIMIZE||wm_trust_shell(state,message);
	uint32_t id;
	int result;
	if(wm_bus_window(message,&id)<0||wm_user_target(state,message,id,shell,&window)<0)
		return wm_bus_error(call,errno);
	if(!shell&&!wm_owned_foreground(state,message,&window))return wm_bus_error(call,EPERM);
	wm_frame*frame=wm_find_frame(state,id);
	if(frame&&frame->client_birth!=window.birth)return wm_bus_error(call,ESTALE);
	if((result=wm_dispatch_frame_request_as(state,type,id,message))<0)
		return wm_bus_error(call,errno);
	if(type!=WM_FRAME_REQUEST_RESTORE_OR_MINIMIZE)return 0;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	wm_bus_bool(&writer,"minimized",result==WM_RESTORE_RESULT_MINIMIZED);
	ipcbus_write_map_end(&writer);
	return wm_bus_reply(call,&writer);
}

/*
 * A new window asks to be shown rather than showing itself: its frame is
 * made first if the manager has not seen the window yet, and the two then
 * show together instead of the client showing alone until the manager hears.
 */
static int wm_show_window(wm_state*state,uint32_t id){
	wm_frame*frame;
	gui_window_manager_window window;
	bool admitted;
	if(wm_system_request_locked(state,id)){errno=EBUSY;return -1;}
	if(!wm_find_frame(state,id)){
		if(gui_window_client_manager_window(
			&state->manager,WINDOW_QUERY_BY_ID,0,id,0,&window
		)<0)return -1;
		if((wm_should_decorate(state,&window)?wm_update_frame(state,&window):
			wm_apply_mobile_inset(state,&window))<0)return -1;
	}
	if(gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,id,0,&window
	)<0)return -1;
	admitted=wm_focus_admits(state,&window);
	if((frame=wm_find_frame(state,id))){
		/* Raise the pair first, so the window appears over the others rather than rising after it shows. */
		if(admitted&&wm_restack_frame(state,frame)<0)return -1;
		if(wm_frame_restore(state,frame)<0)return -1;
	}else{
		if(admitted)wm_transition_start_open(state,&window);
		if(wm_manager_set_visible(state,id,true)<0)return -1;
		(void)wm_minimized_remove(state,(wm_window_ref){id,window.birth});
	}
	/* A new window takes the focus, which the kernel gives only a visible one. */
	if(!admitted){
		if(frame)frame->activate_on_show=false;
		wm_keep_under_focus(state);
	}else if(wm_manager_focus(state,id,true,!frame)<0){
		/* Activity windows become focusable when their first buffer is submitted. */
		if(!frame||errno!=ENOENT)return -1;
		if(!wm_frame_activation_blocked(state))frame->activate_on_show=true;
	}else{
		wm_focus_used(state,id);
		wm_focus_remember(state,(wm_window_ref){id,window.birth});
	}
	if(frame&&wm_frame_activation_blocked(state))frame->activate_on_show=false;
	if (!frame) {
		if (window.activity && !window_activity_draws(window.activity))
			(void)wm_sync_activity(state);
		(void)wm_restack_cursor(state);
	}
	if(admitted)state->raised_focus_id=0;
	if (!(state->transition.active && state->transition.waiting_first_frame)) {
		state->scene_dirty = true;
		(void)wm_scene_publish(state);
	}
	return 0;
}

int wm_test_show_window(wm_state*state,uint32_t id){
	return wm_show_window(state,id);
}

static int32_t wm_on_show(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	wm_show_request request;
	gui_window_manager_window window;
	(void)bus;
	if(wm_bus_window(message,&request.id)<0)return wm_bus_error(call,errno);
	if(wm_authorize_window_control(state,message,request.id)<0)
		return wm_bus_error(call,errno);
	if(wm_system_request_locked(state,request.id))return wm_bus_error(call,EBUSY);
	if(!wm_kiosk_allows_window(state,request.id))return wm_bus_error(call,EPERM);
	if(state->kiosk.active)return wm_bus_error(call,EPERM);
	if(wm_user_target(state,message,request.id,false,&window)<0)return wm_bus_error(call,errno);
	request.birth=window.birth;
	request.bus=message->bus;
	request.uid=message->uid;
	request.tgid=message->tgid;
	if(state->show_count==WM_SHOW_QUEUE_MAX)return wm_bus_error(call,EBUSY);
	if(!(request.call=ipcbus_defer(call)))return wm_bus_error(call,errno);
	state->shows[state->show_count++]=request;
	return 0;
}

static void wm_show_remove(wm_state*state,size_t index){
	state->show_count--;
	memmove(state->shows+index,state->shows+index+1,
		(state->show_count-index)*sizeof(state->shows[0]));
}

static void wm_show_canceled(int bus,int handle,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	(void)bus;(void)handle;
	for(size_t index=0;index<state->show_count;index++)
		if(ipcbus_call_id(state->shows[index].call)==message->call_id){
			(void)ipcbus_reply(state->shows[index].call,-ECANCELED,NULL);
			wm_show_remove(state,index);
			break;
		}
}

static void wm_show_next(wm_state*state){
	wm_show_request request;
	gui_window_manager_window window;
	ipcbus_message owner={0};
	int error;
	if(!state->show_count)return;
	request=state->shows[0];
	wm_show_remove(state,0);
	owner.bus=request.bus;
	owner.uid=request.uid;
	owner.tgid=request.tgid;
	if(wm_user_target(state,&owner,request.id,false,&window)<0)error=errno;
	else if(window.birth!=request.birth)error=ESTALE;
	else error=wm_show_window(state,request.id)<0?errno:0;
	wm_pin_target(state,NULL);
	if(error)(void)wm_bus_error(request.call,error);
	else (void)ipcbus_reply(request.call,0,NULL);
}

/*
 * A tool that draws over the whole output, such as a touch or screen test,
 * shows without a frame, at the output's origin and size, over the panels.
 */
static int wm_show_fullscreen_window(wm_state*state,uint32_t id,bool system_surface){
	gui_window_manager_window window;
	if(gui_window_client_manager_window(&state->manager,WINDOW_QUERY_BY_ID,0,id,0,&window)<0)
		return -1;
	if(wm_effective_mode(state)==SHELL_PREFS_MODE_WATCH&&
		!wm_watch_app_fullscreen_allowed(state,system_surface)&&
		!wm_is_desktop_shell_surface(state,&window)){errno=EPERM;return -1;}
	if((wm_is_shell_chrome(&window)&&window.role==WINDOW_ROLE_NONE&&
		strcmp(window.title,"System request"))||
		(!strcmp(window.title,"Handheld Overlay")&&window.role!=WINDOW_ROLE_SHELL)||
		(window.flags&WINDOW_STATE_MANAGER)){errno=EPERM;return -1;}
	wm_window_ref target;
	target=(wm_window_ref){id,window.birth};
	if(!wm_is_fullscreen(state,target)){
		if(state->fullscreen_count>=WM_FULLSCREEN_MAX){errno=ENOSPC;return -1;}
		state->fullscreen_refs[state->fullscreen_count++]=target;
	}
	(void)wm_remove_client(state,id);
	if((window.border_width&&wm_manager_set_border(state,id,0,0)<0)||
		((window.width!=state->output_width||window.height!=state->output_height)&&
			wm_manager_resize(state,id,state->output_width,state->output_height)<0)||
		((window.x||window.y)&&wm_manager_move(state,id,0,0)<0)||
		wm_manager_set_visible(state,id,true)<0||wm_manager_activate(state,id,true)<0)
		return -1;
	if(wm_manager_restack(state,id)==0)state->raised_focus_id=id;
	(void)wm_minimized_remove(state,target);
	(void)wm_restack_cursor(state);
	(void)wm_gesture_apply_regions(state);
	return 0;
}

/* Reassert the protected surface after a manager event or an app race. */
int wm_kiosk_enforce(wm_state*state){
	gui_window_manager_window window;
	if(!state||!state->kiosk.active||!state->kiosk.window_id)return 0;
	if(gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,state->kiosk.window_id,0,&window
	)<0)return errno==ENOENT?0:-1;
	/* The protected window is gone, and another took its id. */
	if(!wm_kiosk_policy_allows(&state->kiosk,window.id,window.birth))return 0;
	/* Left as it is: a window that became system chrome must not take the manager down. */
	if((window.flags&WINDOW_STATE_MANAGER)||wm_is_shell_chrome(&window)){
		aux_log(AUX_LOG_WARN,"window-manager","the kiosk window %u became system chrome, not enforced",window.id);
		return 0;
	}
	wm_window_ref target={window.id,window.birth};
	if(!wm_is_fullscreen(state,target)){
		if(state->fullscreen_count>=WM_FULLSCREEN_MAX){errno=ENOSPC;return -1;}
		state->fullscreen_refs[state->fullscreen_count++]=target;
	}
	if(window.border_width&&wm_manager_set_border(state,window.id,0,0)<0)return -1;
	if((window.width!=state->output_width||window.height!=state->output_height)&&
		wm_manager_resize(state,window.id,state->output_width,state->output_height)<0)return -1;
	if((window.x||window.y)&&wm_manager_move(state,window.id,0,0)<0)return -1;
	if(!(window.flags&WINDOW_STATE_VISIBLE)&&wm_manager_set_visible(state,window.id,true)<0)return -1;
	if(wm_manager_activate(state,window.id,true)<0)return -1;
	if(wm_manager_restack(state,window.id)<0&&errno!=EBUSY&&errno!=EAGAIN)return -1;
	(void)wm_restack_cursor(state);
	state->raised_focus_id=window.id;
	return 0;
}

static void wm_kiosk_hide_other_fullscreens(wm_state*state,uint32_t keep){
	for(size_t index=0;index<state->fullscreen_count;){
		wm_window_ref target=state->fullscreen_refs[index];
		gui_window_manager_window window;
		if(target.id==keep){index++;continue;}
		if(wm_manager_query_ref(state,target,&window)==0){
			wm_kiosk_record_hidden(state,target,(window.flags&WINDOW_STATE_VISIBLE)!=0,true);
			(void)wm_manager_set_visible_ref(state,target,false);
		}
		state->fullscreen_refs[index]=state->fullscreen_refs[--state->fullscreen_count];
	}
}

static int wm_kiosk_hidden_reserve(wm_state*state){
	if(state->kiosk_hidden)return 0;
	if(!(state->kiosk_hidden=calloc(WM_KIOSK_HIDDEN_MAX,sizeof(*state->kiosk_hidden))))return -1;
	state->kiosk_hidden_capacity=WM_KIOSK_HIDDEN_MAX;
	state->kiosk_hidden_count=0;
	return 0;
}

int wm_kiosk_arm(wm_state*state,bool shows_shell){
	const wm_kiosk_policy previous=state->kiosk;
	const bool shown=state->kiosk_shows_shell;
	if(wm_kiosk_hidden_reserve(state)<0||wm_kiosk_policy_arm(&state->kiosk)<0)return -1;
	state->kiosk_shows_shell=shows_shell;
	if(wm_kiosk_cover_sync(state)<0||wm_kiosk_stack(state)<0){
		int saved=errno;
		if(!previous.active)wm_kiosk_cover_close(state);
		state->kiosk=previous;
		state->kiosk_shows_shell=shown;
		errno=saved;
		return -1;
	}
	state->kiosk_restore.valid=false;
	wm_touchpad_suspend(state);
	wm_kiosk_hide_other_fullscreens(state,0);
	(void)wm_gesture_apply_regions(state);
	state->changes|=WM_CHANGE_KIOSK|WM_CHANGE_WINDOWS;
	return wm_sync_all(state)<0&&errno!=EAGAIN?-1:0;
}

int32_t wm_on_arm_kiosk(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	wm_state*state=userdata;
	(void)bus;
	if(!wm_system_caller(state,message))return wm_bus_error(call,EACCES);
	if(state->locked||state->output_locked||state->modal_id)return wm_bus_error(call,EBUSY);
	if(wm_kiosk_arm(state,true)<0)return wm_bus_error(call,errno?:EIO);
	return 0;
}

int32_t wm_on_enter_kiosk(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	wm_state*state=userdata;
	gui_window_manager_window window;
	uint32_t id;
	(void)bus;
	if(!wm_system_caller(state,message))return wm_bus_error(call,EACCES);
	if(wm_bus_window(message,&id)<0)return wm_bus_error(call,errno);
	const bool armed=state->kiosk.active&&!state->kiosk.window_id;
	/* A kiosk takes no lock screen, so it does not start on a locked output. */
	if((state->kiosk.active&&!armed)||state->locked||state->output_locked||state->modal_id)
		return wm_bus_error(call,EBUSY);
	if(gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,id,0,&window
	)<0)return wm_bus_error(call,errno);
	if((window.flags&WINDOW_STATE_MANAGER)||wm_is_shell_chrome(&window))
		return wm_bus_error(call,EPERM);
	state->kiosk_restore=(struct wm_kiosk_restore_window){
		.target={window.id,window.birth},
		.width=window.width,
		.height=window.height,
		.x=window.x,
		.y=window.y,
		.visible=(window.flags&WINDOW_STATE_VISIBLE)!=0,
		.fullscreen=wm_is_fullscreen(state,(wm_window_ref){window.id,window.birth}),
		.valid=true,
	};
	if(wm_kiosk_hidden_reserve(state)<0){
		state->kiosk_restore.valid=false;
		return wm_bus_error(call,ENOMEM);
	}
	/* What was hidden while armed is kept, and says how this window was before. */
	if(!armed)state->kiosk_hidden_count=0;
	else for(size_t index=0;index<state->kiosk_hidden_count;index++)
		if(wm_ref_equal(state->kiosk_hidden[index].target,state->kiosk_restore.target)){
			state->kiosk_restore.visible=state->kiosk_hidden[index].visible;
			state->kiosk_restore.fullscreen=state->kiosk_hidden[index].fullscreen;
		}
	wm_kiosk_hide_other_fullscreens(state,id);
	if(wm_show_fullscreen_window(state,id,false)<0){
		state->kiosk_restore.valid=false;
		return wm_bus_error(call,errno);
	}
	if(wm_kiosk_policy_enter(&state->kiosk,id,window.birth)<0)return wm_bus_error(call,errno);
	wm_touchpad_suspend(state);
	(void)wm_gesture_apply_regions(state);
	if(wm_sync_all(state)<0&&errno!=EAGAIN)return wm_bus_error(call,errno);
	state->changes|=WM_CHANGE_KIOSK|WM_CHANGE_WINDOWS;
	return 0;
}

int32_t wm_on_exit_kiosk(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	wm_state*state=userdata;
	gui_window_manager_window window;
	int saved;
	(void)bus;
	if(!wm_system_caller(state,message))return wm_bus_error(call,EACCES);
	if(!state->kiosk.active)return 0;
	wm_window_ref target=state->kiosk_restore.target;
	for(size_t index=0;index<state->fullscreen_count;index++)
		if(wm_ref_equal(state->fullscreen_refs[index],target)){
			state->fullscreen_refs[index]=state->fullscreen_refs[--state->fullscreen_count];
			break;
		}
	if(wm_kiosk_policy_exit(&state->kiosk)<0)return wm_bus_error(call,errno);
	state->kiosk_shows_shell=false;
	for(size_t index=0;index<state->kiosk_hidden_count;index++){
		struct wm_kiosk_hidden_window*hidden=&state->kiosk_hidden[index];
		if(wm_manager_set_visible_ref(state,hidden->target,hidden->visible)==0&&
			hidden->fullscreen&&!wm_is_fullscreen(state,hidden->target)&&
			state->fullscreen_count<WM_FULLSCREEN_MAX)
			state->fullscreen_refs[state->fullscreen_count++]=hidden->target;
	}
	state->kiosk_hidden_count=0;
	free(state->kiosk_hidden);
	state->kiosk_hidden=NULL;
	state->kiosk_hidden_capacity=0;
	if(state->kiosk_restore.valid&&wm_manager_query_ref(state,target,&window)==0){
		if(state->kiosk_restore.fullscreen&&!wm_is_fullscreen(state,target)&&
			state->fullscreen_count<WM_FULLSCREEN_MAX)
			state->fullscreen_refs[state->fullscreen_count++]=target;
		if(window.width!=state->kiosk_restore.width||
			window.height!=state->kiosk_restore.height)
			(void)wm_manager_resize_ref(
				state,target,state->kiosk_restore.width,state->kiosk_restore.height
			);
		if(window.x!=state->kiosk_restore.x||window.y!=state->kiosk_restore.y)
			(void)wm_manager_move_ref(
				state,target,state->kiosk_restore.x,state->kiosk_restore.y
			);
		(void)wm_manager_set_visible_ref(state,target,state->kiosk_restore.visible);
	}
	state->kiosk_restore.valid=false;
	wm_kiosk_cover_close(state);
	(void)wm_gesture_apply_regions(state);
	state->changes|=WM_CHANGE_KIOSK|WM_CHANGE_WINDOWS;
	if(wm_sync_all(state)<0&&errno!=EAGAIN){saved=errno;return wm_bus_error(call,saved);}
	if(target.id)(void)wm_manager_activate_ref(state,target,true);
	return 0;
}

void wm_kiosk_status_write(const wm_state*state,ipcbus_writer*writer){
	ipcbus_write_map_begin(writer);
	wm_bus_bool(writer,"active",state->kiosk.active);
	wm_bus_int(writer,"id",state->kiosk.active?state->kiosk.window_id:0);
	wm_bus_int(writer,"birth",state->kiosk.active?(int64_t)state->kiosk.window_birth:0);
	ipcbus_write_map_end(writer);
}

static int32_t wm_on_kiosk_status(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	ipcbus_writer writer;
	(void)bus,(void)message;
	ipcbus_writer_init(&writer,NULL,0);
	wm_kiosk_status_write(userdata,&writer);
	return wm_bus_reply(call,&writer);
}

static int32_t wm_on_show_fullscreen(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	gui_window_manager_window window;
	uint32_t id;
	(void)bus;
	if(wm_bus_window(message,&id)<0)return wm_bus_error(call,errno);
	if(!wm_kiosk_allows_window(state,id))return wm_bus_error(call,EPERM);
	if(wm_authorize_window_control(state,message,id)<0)
		return wm_bus_error(call,errno);
	if(wm_user_target(state,message,id,false,&window)<0)return wm_bus_error(call,errno);
	if(message->uid&&!wm_owned_foreground(state,message,&window))return wm_bus_error(call,EPERM);
	if(wm_show_fullscreen_window(state,id,false)<0)return wm_bus_error(call,errno);
	return 0;
}

static int32_t wm_on_set_transient(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	wm_state*state=userdata;
	gui_window_manager_status status;
	gui_window_manager_window child,parent;
	uint32_t id,parent_id;
	bool modal;
	int index;
	(void)bus;
	if(state->kiosk.active)return wm_bus_error(call,EPERM);
	if(wm_bus_window(message,&id)<0||
		wm_bus_number(message,"parent",UINT32_MAX,&parent_id)<0||
		!ipcbus_view_bool(ipcbus_view_get(message->value,"modal"),&modal))
		return wm_bus_error(call,EINVAL);
	if(wm_user_target(state,message,id,false,&child)<0)return wm_bus_error(call,errno);
	if(!parent_id){
		index=wm_transient_index(state,(wm_window_ref){child.id,child.birth});
		if(index>=0&&state->transients[index].modal){
			wm_window_ref restore=state->transients[index].parent;
			wm_state_transient_remove_ref(state,(wm_window_ref){child.id,child.birth});
			/* In the background it has no focus to give. */
			if(gui_window_client_manager_status(&state->manager,&status)==0&&status.focused_id==child.id)
				(void)wm_manager_activate_ref(state,restore,false);
		}else wm_state_transient_remove_ref(state,(wm_window_ref){child.id,child.birth});
		state->changes|=WM_CHANGE_WINDOWS;
		return 0;
	}
	if(parent_id==id||wm_owned_window(state,message,parent_id,&parent)<0)return wm_bus_error(call,parent_id==id?EINVAL:errno);
	wm_window_ref child_ref={child.id,child.birth},parent_ref={parent.id,parent.birth};
	if(parent.desktop_id!=child.desktop_id)
		return wm_bus_error(call,EPERM);
	if(!(parent.flags&WINDOW_STATE_VISIBLE))return wm_bus_error(call,EBUSY);
	if(message->uid&&!wm_owned_foreground(state,message,&parent))return wm_bus_error(call,EPERM);
	for(wm_window_ref ancestor=parent_ref;ancestor.id;){
		int parent_index;
		if(wm_ref_equal(ancestor,child_ref))return wm_bus_error(call,ELOOP);
		parent_index=wm_transient_index(state,ancestor);
		if(parent_index<0)break;
		ancestor=state->transients[parent_index].parent;
	}
	index=wm_transient_index(state,child_ref);
	if(index<0){
		if(state->transient_count>=WM_TRANSIENT_MAX)return wm_bus_error(call,ENOSPC);
		index=(int)state->transient_count++;
	}
	state->transients[index]=(struct wm_transient){
		.child=child_ref,.parent=parent_ref,.modal=modal,
		.fill_parent=modal&&
			child.width==parent.width&&child.height==parent.height,
	};
	wm_remove_client(state,id);
	if(wm_manager_set_border(state,id,0,0)<0||
		wm_transient_recenter(state,parent_ref)<0||
		wm_manager_set_visible(state,id,true)<0||
		wm_manager_activate(state,id,true)<0){
		int saved=errno;
		wm_state_transient_remove_ref(state,(wm_window_ref){child.id,child.birth});
		(void)wm_sync_all(state);
		return wm_bus_error(call,saved);
	}
	state->changes|=WM_CHANGE_WINDOWS;
	return 0;
}

/* The window that has the focus, or none. */
static wm_window_ref wm_focused_ref(wm_state*state,const gui_window_manager_status*status){
	gui_window_manager_window window;
	wm_window_ref focused={status->focused_id,0};
	if(!focused.id||focused.id==WINDOW_UAPI_ID_AUTO||wm_manager_query_ref(state,focused,&window)<0)
		return (wm_window_ref){0};
	focused.birth=window.birth;
	return focused;
}

/* The focus goes back to the window that had it, or to the application on top when that one is gone. */
static void wm_focus_return(wm_state*state,wm_window_ref target,bool raise){
	wm_frame*next;
	if(target.id&&wm_manager_focus_ref(state,target,false,raise)==0)return;
	/* That it may fail is no reason to stay locked: whoever unlocked has been let in. */
	if((next=wm_focus_successor(state)))(void)wm_manager_focus(state,next->client_id,false,raise);
}

void wm_modal_restore(wm_state*state){
	gui_window_manager_status status;
	gui_window_manager_window window;
	wm_window_ref target=state->modal_return;
	state->modal_id=0;state->modal_birth=0;state->modal_return=(wm_window_ref){0};
	wm_touchpad_sync(state);
	if(state->lock_id){
		(void)gui_window_client_manager_set_modal(&state->manager,state->lock_id,true,++state->cookie);
		return;
	}
	if(gui_window_client_manager_status(&state->manager,&status)<0)return;
	for(uint32_t i=0;i<status.window_count;i++){
		if(gui_window_client_manager_window(&state->manager,0,i,0,status.generation,&window)<0)continue;
		if(wm_window_holds_screen(state,&window)){target=(wm_window_ref){window.id,window.birth};break;}
	}
	if(target.id)wm_focus_return(state,target,true);
}

static bool wm_lock_screen_visible(wm_state*state){
	return state&&state->locked;
}

/* The lock the kernel keeps, set before the lock screen shows and cleared once all of the unlock is done. */
static int wm_lock_output(wm_state*state,wm_window_ref lock,bool locked){
	wm_manager_scope saved=wm_manager_scope_begin_ref(state,lock);
	unsigned spins=0;
	int r;
	for(;;){
		r=gui_window_client_manager_set_locked(&state->manager,lock.id,locked,++state->cookie);
		if(!r||(errno!=EBUSY&&errno!=EAGAIN)||spins>=40U)break;
		wm_sleep_ms(1);
		spins++;
	}
	if(!r){
		state->output_locked=locked;
		if(locked)wm_lock_cancel_input(state);
		state->lock_holder=locked?lock:(wm_window_ref){0};
	}
	return wm_manager_scope_end(state,saved,r);
}

/* Whether the window may unlock: it is the lock screen up, or the one a lock that stopped halfway is behind. */
static bool wm_lock_owns(const wm_state*state,const gui_window_manager_window*window){
	wm_window_ref lock={window->id,window->birth};
	return window->id==state->lock_id||(wm_lock_pending(state)&&wm_ref_equal(state->lock_holder,lock));
}

/* Whether the lock screen is seen to go once the output is unlocked, as windows are. */
static bool wm_lock_leaves(const wm_state*state,const gui_window_manager_window*window){
	return wm_motion_enabled(state)&&!state->modal_id&&window->width&&window->height&&
		(window->flags&WINDOW_STATE_VISIBLE)&&(window->flags&WINDOW_STATE_OPAQUE);
}

/* The output is unlocked: the lock screen, still over all of it, fades as it slides up. */
static void wm_lock_leave(wm_state*state,const gui_window_manager_window*window){
	uint64_t now;
	/* What was behind it draws again before it is seen. */
	(void)wm_sync_activity(state);
	wm_transition_finish(state,true);
	now=wm_now_ms();
	state->transition=(struct wm_window_transition){
		.active=true,.closing=true,.leaving=true,
		.target={window->id,window->birth},
		.start_x=window->x,.start_y=window->y,
		.end_x=window->x,.end_y=(int64_t)window->y-window->height/4U,
		.reset_x=window->x,.reset_y=window->y,
		.last_x=window->x,.last_y=window->y,
		.start_w=window->width,.start_h=window->height,
		.end_w=window->width,.end_h=window->height,
		.last_w=window->width,.last_h=window->height,
		.start_opacity=255U,.end_opacity=0U,.last_opacity=255U,
		.start_ms=now>=8U?now-8U:0,
		.duration_ms=WM_CLOSE_DURATION_MS,
	};
	wm_transition_step(state);
}

/* It is gone, and what has the focus comes up as it would have at once. */
static void wm_lock_left(wm_state*state){
	gui_window_manager_status status;
	wm_window_ref focused;
	state->lock_leaving=(wm_window_ref){0};
	if(gui_window_client_manager_status(&state->manager,&status)<0)return;
	focused=wm_focused_ref(state,&status);
	if(focused.id)(void)wm_manager_restack_ref(state,focused);
}

/* An unlock that failed partway: the lock screen is back, and the output was never unlocked. */
static void wm_lock_restore(wm_state*state,uint32_t id,uint64_t birth){
	state->lock_leaving=(wm_window_ref){0};
	state->locked=true;
	state->lock_id=id;
	state->lock_birth=birth;
	(void)wm_manager_set_visible(state,id,true);
	(void)gui_window_client_manager_set_modal(&state->manager,id,true,++state->cookie);
}

int32_t wm_on_show_modal(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	gui_window_manager_window window;
	gui_window_manager_status status;
	uint32_t id;
	(void)bus;
	if(state->kiosk.active)return wm_bus_error(call,EPERM);
	if(!wm_system_caller(state,message))return wm_bus_error(call,EACCES);
	if(wm_bus_window(message,&id)<0||
		gui_window_client_manager_window(&state->manager,WINDOW_QUERY_BY_ID,0,id,0,&window)<0)
		return wm_bus_error(call,errno);
	if(!wm_owner_matches(message,&window))return wm_bus_error(call,EPERM);
	wm_pin_target(state,&window);
	if(!strcmp(window.title,"Lock Screen")){
		wm_window_ref lock={id,window.birth},focused;
		bool held=state->output_locked;
		if(!wm_trust_shell(state,message))return wm_bus_error(call,EPERM);
		/* One still going is gone first: nothing may hide the lock screen once it is up again. */
		if(state->transition.active&&state->transition.leaving)wm_transition_finish(state,true);
		state->lock_leaving=(wm_window_ref){0};
		wm_lock_verify(state);
		if(state->lock_id&&state->lock_id!=id)return wm_bus_error(call,EBUSY);
		if(state->lock_id==id)return 0;
		if(gui_window_client_manager_status(&state->manager,&status)<0)return wm_bus_error(call,errno);
		focused=wm_focused_ref(state,&status);
		if(wm_lock_output(state,lock,true)<0)return wm_bus_error(call,errno);
		/* From here the output is locked. Whatever fails leaves it so, for the shell to try again or unlock. */
		wm_lock_forget(state);
		/* A lock screen that takes over a lock knows nothing of what had the focus before it. */
		if(state->modal_id)state->lock_return=state->modal_return;
		else if(!held)state->lock_return=focused.id==id?(wm_window_ref){0}:focused;
		if((state->modal_id&&gui_window_client_manager_set_modal(
				&state->manager,state->modal_id,false,++state->cookie)<0)||
			wm_manager_set_visible(state,id,true)<0||
			gui_window_client_manager_set_modal(&state->manager,id,true,++state->cookie)<0)
			return wm_bus_error(call,errno);
		state->lock_id=id;
		state->lock_birth=window.birth;
		if(wm_manager_activate(state,id,false)<0){
			int saved=errno;
			wm_lock_forget(state);
			return wm_bus_error(call,saved);
		}
		state->changes|=WM_CHANGE_WINDOWS;
		wm_border_resize_cancel(state,state->border_drag.slot);
		return 0;
	}
	if(strcmp(window.title,"System request"))return wm_bus_error(call,EPERM);
	if(state->locked)return wm_bus_error(call,EBUSY);
	if(state->modal_id&&state->modal_id!=id)return wm_bus_error(call,EBUSY);
	if(!state->modal_id&&gui_window_client_manager_status(&state->manager,&status)==0)
		state->modal_return=wm_focused_ref(state,&status);
	if(state->lock_id&&!state->modal_id&&
		gui_window_client_manager_set_modal(&state->manager,state->lock_id,false,++state->cookie)<0)return wm_bus_error(call,errno);
	uint32_t old_modal=state->modal_id;
	uint64_t old_birth=state->modal_birth;
	state->modal_id=id;
	state->modal_birth=window.birth;
	wm_touchpad_suspend(state);
	if(wm_show_fullscreen_window(state,id,true)<0||
		gui_window_client_manager_set_modal(&state->manager,id,true,++state->cookie)<0){
		int saved=errno;
		state->modal_id=old_modal;
		state->modal_birth=old_birth;
		if(state->lock_id&&!old_modal)
			(void)gui_window_client_manager_set_modal(&state->manager,state->lock_id,true,++state->cookie);
		return wm_bus_error(call,saved);
	}
	wm_border_resize_cancel(state,state->border_drag.slot);
	wm_gesture_abort(state);
	return 0;
}

int32_t wm_on_hide_modal(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	gui_window_manager_window window;
	uint32_t id;
	(void)bus;
	if(!wm_system_caller(state,message))return wm_bus_error(call,EACCES);
	if(wm_bus_window(message,&id)<0||
		gui_window_client_manager_window(&state->manager,WINDOW_QUERY_BY_ID,0,id,0,&window)<0)
		return wm_bus_error(call,errno);
	if(!wm_owner_matches(message,&window))return wm_bus_error(call,EPERM);
	wm_pin_target(state,&window);
	wm_lock_verify(state);
	if(wm_lock_owns(state,&window)){
		bool leaves=wm_lock_leaves(state,&window);
		if(!wm_trust_shell(state,message))return wm_bus_error(call,EPERM);
		if(gui_window_client_manager_set_modal(&state->manager,id,false,++state->cookie)<0)return wm_bus_error(call,errno);
		if(leaves)state->lock_leaving=(wm_window_ref){id,window.birth};
		else if(wm_manager_set_visible(state,id,false)<0){
			int saved=errno;
			(void)gui_window_client_manager_set_modal(&state->manager,id,true,++state->cookie);
			return wm_bus_error(call,saved);
		}
		state->lock_id=0;
		state->lock_birth=0;
		state->locked=false;
		if(state->modal_id){
			if(gui_window_client_manager_set_modal(
				&state->manager,state->modal_id,true,++state->cookie)<0||
				wm_manager_activate(state,state->modal_id,false)<0){
				int saved=errno;
				wm_lock_restore(state,id,window.birth);
				return wm_bus_error(call,saved);
			}
		}else wm_focus_return(state,state->lock_return,!leaves);
		if(wm_lock_output(state,(wm_window_ref){id,window.birth},false)<0){
			int saved=errno;
			if(state->modal_id)(void)gui_window_client_manager_set_modal(
				&state->manager,state->modal_id,false,++state->cookie);
			wm_lock_restore(state,id,window.birth);
			return wm_bus_error(call,saved);
		}
		state->lock_return=(wm_window_ref){0};
		state->changes|=WM_CHANGE_WINDOWS;
		if(leaves)wm_lock_leave(state,&window);
		return 0;
	}
	if(state->modal_id!=id||state->modal_birth!=window.birth||strcmp(window.title,"System request"))return wm_bus_error(call,EPERM);
	if(gui_window_client_manager_set_modal(&state->manager,id,false,++state->cookie)<0)
		return wm_bus_error(call,errno);
	(void)wm_manager_set_visible(state,id,false);
	wm_modal_restore(state);
	return 0;
}

static int32_t wm_on_lock_surface(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	wm_state*state=userdata;
	gui_window_manager_window window;
	uint32_t id;
	bool enabled;
	if(state->kiosk.active)return wm_bus_error(call,EPERM);
	if(!wm_system_caller(state,message))return wm_bus_error(call,EACCES);
	if(wm_bus_window(message,&id)<0||
		gui_window_client_manager_window(&state->manager,WINDOW_QUERY_BY_ID,0,id,0,&window)<0)
		return wm_bus_error(call,errno);
	if(!wm_owner_matches(message,&window)||strcmp(window.title,"Lock Screen")||
		!wm_trust_shell(state,message))return wm_bus_error(call,EPERM);
	if(!ipcbus_view_bool(ipcbus_view_get(message->value,"enabled"),&enabled))
		return wm_bus_error(call,EINVAL);
	wm_lock_verify(state);
	if(!enabled&&!wm_lock_owns(state,&window))return wm_bus_error(call,EINVAL);
	return enabled?wm_on_show_modal(bus,call,message,userdata):
		wm_on_hide_modal(bus,call,message,userdata);
	return 0;
}

int32_t wm_on_minimize(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	(void)bus;
	{
		uint32_t id;
		if(wm_bus_window(message,&id)<0||wm_authorize_window_control(userdata,message,id)<0)
			return wm_bus_error(call,errno);
	}
	if(state->kiosk.active)return wm_bus_error(call,EPERM);
	return wm_frame_call(call,message,userdata,WM_FRAME_REQUEST_MINIMIZE);
}

static int32_t wm_on_toggle_maximize(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	(void)bus;
	{
		uint32_t id;
		if(wm_bus_window(message,&id)<0||wm_authorize_window_control(userdata,message,id)<0)
			return wm_bus_error(call,errno);
	}
	if(state->kiosk.active)return wm_bus_error(call,EPERM);
	return wm_frame_call(call,message,userdata,WM_FRAME_REQUEST_TOGGLE_MAXIMIZE);
}

static int32_t wm_on_snap_left(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	(void)bus;
	{
		uint32_t id;
		if(wm_bus_window(message,&id)<0||wm_authorize_window_control(userdata,message,id)<0)
			return wm_bus_error(call,errno);
	}
	if(state->kiosk.active)return wm_bus_error(call,EPERM);
	return wm_frame_call(call,message,userdata,WM_FRAME_REQUEST_SNAP_LEFT);
}

static int32_t wm_on_snap_right(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	(void)bus;
	{
		uint32_t id;
		if(wm_bus_window(message,&id)<0||wm_authorize_window_control(userdata,message,id)<0)
			return wm_bus_error(call,errno);
	}
	if(state->kiosk.active)return wm_bus_error(call,EPERM);
	return wm_frame_call(call,message,userdata,WM_FRAME_REQUEST_SNAP_RIGHT);
}

static int32_t wm_on_snap_top_left(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	wm_state*state=userdata;
	(void)bus;
	{
		uint32_t id;
		if(wm_bus_window(message,&id)<0||wm_authorize_window_control(userdata,message,id)<0)
			return wm_bus_error(call,errno);
	}
	if(state->kiosk.active)return wm_bus_error(call,EPERM);
	return wm_frame_call(
		call,message,userdata,WM_FRAME_REQUEST_SNAP_TOP_LEFT
	);
}

static int32_t wm_on_snap_top_right(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	wm_state*state=userdata;
	(void)bus;
	{
		uint32_t id;
		if(wm_bus_window(message,&id)<0||wm_authorize_window_control(userdata,message,id)<0)
			return wm_bus_error(call,errno);
	}
	if(state->kiosk.active)return wm_bus_error(call,EPERM);
	return wm_frame_call(
		call,message,userdata,WM_FRAME_REQUEST_SNAP_TOP_RIGHT
	);
}

static int32_t wm_on_snap_bottom_left(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	wm_state*state=userdata;
	(void)bus;
	{
		uint32_t id;
		if(wm_bus_window(message,&id)<0||wm_authorize_window_control(userdata,message,id)<0)
			return wm_bus_error(call,errno);
	}
	if(state->kiosk.active)return wm_bus_error(call,EPERM);
	return wm_frame_call(
		call,message,userdata,WM_FRAME_REQUEST_SNAP_BOTTOM_LEFT
	);
}

static int32_t wm_on_snap_bottom_right(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	wm_state*state=userdata;
	(void)bus;
	{
		uint32_t id;
		if(wm_bus_window(message,&id)<0||wm_authorize_window_control(userdata,message,id)<0)
			return wm_bus_error(call,errno);
	}
	if(state->kiosk.active)return wm_bus_error(call,EPERM);
	return wm_frame_call(
		call,message,userdata,WM_FRAME_REQUEST_SNAP_BOTTOM_RIGHT
	);
}

static int32_t wm_on_restore_or_minimize(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	(void)bus;
	{
		uint32_t id;
		if(wm_bus_window(message,&id)<0||wm_authorize_window_control(userdata,message,id)<0)
			return wm_bus_error(call,errno);
	}
	if(state->kiosk.active)return wm_bus_error(call,EPERM);
	return wm_frame_call(call,message,userdata,WM_FRAME_REQUEST_RESTORE_OR_MINIMIZE);
}

int32_t wm_on_split(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	uint32_t left,right,ratio=WM_TABLET_SPLIT_RATIO_DEFAULT;
	int refused;
	(void)bus;
	if((refused=wm_desktop_refusal(state)))return wm_bus_error(call,refused);
	if(wm_bus_number(message,"left",UINT32_MAX,&left)<0||
		wm_bus_number(message,"right",UINT32_MAX,&right)<0)
		return wm_bus_error(call,errno);
	if(ipcbus_view_get(message->value,"ratio").at&&
		wm_bus_number(message,"ratio",GUI_TABLET_SPLIT_RATIO_SCALE-1U,&ratio)<0)
		return wm_bus_error(call,errno);
	return wm_tablet_split_open(state,left,right,left,ratio)<0?
		wm_bus_error(call,errno):0;
}

int32_t wm_on_set_split_ratio(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	uint32_t ratio;
	int refused;
	(void)bus;
	if((refused=wm_desktop_refusal(userdata)))return wm_bus_error(call,refused);
	if(wm_bus_number(message,"ratio",GUI_TABLET_SPLIT_RATIO_SCALE-1U,&ratio)<0)
		return wm_bus_error(call,errno);
	return wm_tablet_split_set_ratio(userdata,ratio)<0?
		wm_bus_error(call,errno):0;
}

int32_t wm_on_float(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	uint32_t id;
	int refused;
	(void)bus;
	if((refused=wm_desktop_refusal(userdata)))return wm_bus_error(call,refused);
	if(wm_bus_window(message,&id)<0||
		wm_authorize_window_control(userdata,message,id)<0)
		return wm_bus_error(call,errno);
	return wm_tablet_float_open(userdata,id)<0?wm_bus_error(call,errno):0;
}

static int32_t wm_on_show_desktop(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	(void)bus;
	if(wm_require_shell_authority(userdata,message)<0)return wm_bus_error(call,errno);
	return wm_show_desktop(userdata)<0?wm_bus_error(call,errno):0;
}

static int32_t wm_on_show_recents(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	int64_t x,y;
	uint32_t width,height;
	(void)bus;
	if(wm_require_shell_authority(state,message)<0)return wm_bus_error(call,errno);
	if(!ipcbus_view_int(ipcbus_view_get(message->value,"x"),&x)||
		!ipcbus_view_int(ipcbus_view_get(message->value,"y"),&y)||
		x<INT32_MIN||x>INT32_MAX||y<INT32_MIN||y>INT32_MAX||
		wm_bus_number(message,"width",16384U,&width)<0||
		wm_bus_number(message,"height",16384U,&height)<0)
		return wm_bus_error(call,EINVAL);
	return wm_show_desktop_target(state,true,x,y,width,height)<0?wm_bus_error(call,errno):0;
}

static int32_t wm_on_set_launch_origin(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	wm_state*state=userdata;
	int64_t x,y;
	uint32_t width,height;
	bool cold;
	(void)bus;
	if(wm_require_shell_authority(state,message)<0)return wm_bus_error(call,errno);
	if(!ipcbus_view_int(ipcbus_view_get(message->value,"x"),&x)||
		!ipcbus_view_int(ipcbus_view_get(message->value,"y"),&y)||
		x<INT32_MIN||x>INT32_MAX||y<INT32_MIN||y>INT32_MAX||
		wm_bus_number(message,"width",16384U,&width)<0||
		wm_bus_number(message,"height",16384U,&height)<0||
		!ipcbus_view_bool(ipcbus_view_get(message->value,"cold"),&cold))
		return wm_bus_error(call,EINVAL);
	state->launch_origin=(struct wm_launch_origin){
		.valid=width>0&&height>0,
		.cold=cold,
		.recents=false,
		.x=(int32_t)x,
		.y=(int32_t)y,
		.width=width,
		.height=height,
		.stamp_ms=wm_now_ms(),
	};
	return 0;
}

static int32_t wm_on_set_recents_origin(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	wm_state*state=userdata;
	int64_t x,y;
	uint32_t width,height;
	(void)bus;
	if(wm_require_shell_authority(state,message)<0)return wm_bus_error(call,errno);
	if(!ipcbus_view_int(ipcbus_view_get(message->value,"x"),&x)||
		!ipcbus_view_int(ipcbus_view_get(message->value,"y"),&y)||
		x<INT32_MIN||x>INT32_MAX||y<INT32_MIN||y>INT32_MAX||
		wm_bus_number(message,"width",16384U,&width)<0||
		wm_bus_number(message,"height",16384U,&height)<0)
		return wm_bus_error(call,EINVAL);
	state->launch_origin=(struct wm_launch_origin){
		.valid=width>0&&height>0,
		.cold=false,
		.recents=true,
		.x=(int32_t)x,
		.y=(int32_t)y,
		.width=width,
		.height=height,
		.stamp_ms=wm_now_ms(),
	};
	return 0;
}

int32_t wm_on_set_workarea(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	uint32_t id,top,bottom;
	(void)bus;
	if(state->kiosk.active)return wm_bus_error(call,EPERM);
	if(state->locked||state->modal_id)return wm_bus_error(call,EBUSY);
	if(wm_bus_window(message,&id)<0||wm_bus_number(message,"top",UINT32_MAX,&top)<0||
		wm_bus_number(message,"bottom",UINT32_MAX,&bottom)<0)return wm_bus_error(call,errno);
	if(!state->shell_window_id&&wm_sync_all(state)<0)return wm_bus_error(call,errno);
	if(id!=state->shell_window_id||wm_require_shell_authority(state,message)<0)
		return wm_bus_error(call,EPERM);
	return wm_state_set_workarea(state,top,bottom)<0?wm_bus_error(call,errno):0;
}

static int32_t wm_on_set_safe_area(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	wm_state*state=userdata;
	gui_safe_insets insets;
	uint32_t id;
	(void)bus;
	if(wm_bus_window(message,&id)<0||
		wm_bus_number(message,"left",UINT32_MAX,&insets.left)<0||
		wm_bus_number(message,"top",UINT32_MAX,&insets.top)<0||
		wm_bus_number(message,"right",UINT32_MAX,&insets.right)<0||
		wm_bus_number(message,"bottom",UINT32_MAX,&insets.bottom)<0)
		return wm_bus_error(call,errno);
	if(!state->shell_window_id&&wm_sync_all(state)<0)return wm_bus_error(call,errno);
	if(id!=state->shell_window_id)return wm_bus_error(call,EPERM);
	return wm_state_set_safe_area(state,&insets)<0?wm_bus_error(call,errno):0;
}

static int32_t wm_on_set_cutout_extend(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	wm_state*state=userdata;
	gui_window_manager_window window;
	uint32_t id;
	bool extend;
	(void)bus;
	if(wm_bus_window(message,&id)<0||
		!ipcbus_view_bool(ipcbus_view_get(message->value,"extend"),&extend))
		return wm_bus_error(call,EINVAL);
	if(gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,id,0,&window
	)<0)return wm_bus_error(call,errno);
	if(window.owner_pid!=message->tgid||wm_is_shell_chrome(&window)||
		(window.flags&WINDOW_STATE_MANAGER))return wm_bus_error(call,EPERM);
	if(wm_state_set_cutout_extend(state,id,extend)<0)
		return wm_bus_error(call,errno);
	state->changes|=WM_CHANGE_WINDOWS;
	return 0;
}

static int32_t wm_on_set_rotation(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	uint32_t rotation;
	(void)bus;
	if(message->uid)return wm_bus_error(call,EACCES);
	if(wm_bus_number(message,"rotation",270,&rotation)<0)return wm_bus_error(call,errno);
	return wm_state_request_rotation(userdata,rotation)<0?wm_bus_error(call,errno):0;
}

/* The shell's rotation lock, which it keeps in its preferences. */
static int32_t wm_on_set_rotation_lock(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	uint32_t id;
	bool locked=false;
	(void)bus;
	if(wm_bus_window(message,&id)<0)return wm_bus_error(call,errno);
	if(!ipcbus_view_bool(ipcbus_view_get(message->value,"locked"),&locked))
		return wm_bus_error(call,EINVAL);
	if(!state->shell_window_id&&wm_sync_all(state)<0)return wm_bus_error(call,errno);
	if(id!=state->shell_window_id||wm_require_shell_authority(state,message)<0)
		return wm_bus_error(call,EPERM);
	return wm_state_set_rotation_lock(state,locked)<0?wm_bus_error(call,errno):0;
}

static bool wm_live_ime_broker(const wm_state*state,int32_t pid){
	return state&&pid>0&&state->ime_window_id&&state->ime_window_birth&&
		state->ime_window_role==WINDOW_ROLE_IME&&
		state->ime_owner_pid==pid&&state->ime_window_shown&&state->ime_visible&&
		state->ime_focus_active;
}

static bool wm_live_shell_broker(const wm_state*state,int32_t pid){
	return state&&pid>0&&state->shell_window_id&&state->shell_window_birth&&
		state->shell_window_role==WINDOW_ROLE_SHELL&&
		state->shell_owner_pid==pid&&state->shell_window_shown;
}

static bool wm_target_matches(
	const wm_state*state,const gui_window_manager_window*window
){
	return state&&window&&state->ime_target_active&&state->ime_target&&
		state->ime_target==window->id&&
		state->ime_target_birth&&state->ime_target_birth==window->birth&&
		(window->flags&WINDOW_STATE_VISIBLE)&&
		((window->flags&WINDOW_STATE_FOCUSED)||state->ime_focus_active);
}

static void wm_set_ime(wm_state*state,bool visible,uint32_t target,uint64_t birth){
	uint32_t restore=0;
	uint64_t restore_birth=0;
	gui_window_manager_window window;
	gui_window_manager_status status;
	if(state&&!visible&&!state->ime_visible&&!state->ime_target&&
		!state->ime_target_active&&!state->ime_focus_active&&!state->ime_h&&
		!state->ime_window_shown)return;
	if(state&&!visible&&state->ime_visible&&state->ime_target&&
		state->ime_window_id&&state->ime_window_shown&&
		gui_window_client_manager_status(&state->manager,&status)==0&&
		status.focused_id==state->ime_window_id&&
		gui_window_client_manager_window(
			&state->manager,WINDOW_QUERY_BY_ID,0,state->ime_target,0,&window
		)==0&&wm_target_matches(state,&window)){
		restore=window.id;
		restore_birth=window.birth;
	}
	state->ime_visible=visible;
	state->ime_target=target;
	state->ime_target_birth=birth;
	if(!visible){
		state->ime_target_active=false;
		state->ime_focus_active=false;
		state->ime_terminal = false;
	}
	/* Called up for one window's field, the keyboard is not for the next window's. */
	if(target&&(target!=state->ime_last_target||birth!=state->ime_last_birth))state->ime_requested=false;
	if(target)state->ime_last_target=target,state->ime_last_birth=birth;
	state->changes|=WM_CHANGE_IME;
	wm_recompute_layout(state);
	wm_ime_request_test_hook(state->ime_requested);
	wm_bus_ime_update(state);
	if(state->mobile_layout)(void)wm_sync_all(state);
	if(restore&&state->ime_target_birth==restore_birth)
		(void)wm_manager_activate(state,restore,false);
}

bool wm_dismiss_ime_if_visible(wm_state *state)
{
	if (!state || !wm_ime_visible_now(state))
		return false;
	state->ime_requested = false;
	wm_set_ime(state, false, 0, 0);
	return true;
}

static int32_t wm_on_ime_show(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	gui_window_manager_window window;
	uint32_t id;
	bool terminal;
	(void)bus;
	if(wm_bus_window(message,&id)<0||wm_authorize_window_control(userdata,message,id)<0)
		return wm_bus_error(call,errno);
	if (id == state->shell_window_id && state->shell_window_shown &&
	    (wm_trust_shell(state, message) || wm_require_shell_authority(state, message) == 0)) {
		(void)wm_manager_focus(state, id, false, false);
		state->ime_target_active = true;
		state->ime_last_target = id;
		state->ime_last_birth = state->shell_window_birth;
		state->ime_requested = true;
		state->ime_terminal = false;
		wm_set_ime(state, true, id, state->shell_window_birth);
		return 0;
	}
	if(wm_bus_window(message,&id)<0||wm_user_target(state,message,id,false,&window)<0)return wm_bus_error(call,errno);
	if(message->uid&&!wm_owned_foreground(state,message,&window))return wm_bus_error(call,EPERM);
	terminal = wm_window_is_terminal(&window);
	if (state->ime_visible && state->ime_target == id &&
	    state->ime_target_birth == window.birth &&
	    state->ime_target_active &&
	    state->ime_terminal == terminal &&
	    state->ime_shown_visible == wm_ime_visible_now(state))
		return 0;
	state->ime_target_active = true;
	state->ime_terminal = terminal;
	wm_set_ime(state,true,id,window.birth);
	return 0;
}

/* A field let go; the user's call for the keyboard stands, for when that window's field comes back. */
static int32_t wm_on_ime_hide(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	gui_window_manager_window window;
	uint32_t id;
	(void)bus;
	if(!wm_trust_shell(state,message)&&wm_require_shell_authority(state,message)<0){
		if(wm_bus_window(message,&id)<0||wm_owned_window(state,message,id,&window)<0)return wm_bus_error(call,errno);
		if(id!=state->ime_target||window.birth!=state->ime_target_birth)return 0;
	}
	wm_set_ime(state,false,0,0);
	return 0;
}

/*
 * The user called the on-screen keyboard up, or put it back down without
 * leaving the field. Pressing the shell's button takes the focus, and the field
 * with it, before the click lands: the keyboard goes to the window that asked last.
 */
static int32_t wm_on_ime_request(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	uint32_t target=state->ime_target?:state->ime_last_target;
	uint64_t birth=state->ime_target?state->ime_target_birth:state->ime_last_birth;
	gui_window_manager_window window;
	bool requested;
	(void)bus;
	if(wm_require_shell_authority(state,message)<0)return wm_bus_error(call,errno);
	if(!ipcbus_view_bool(ipcbus_view_get(message->value,"shown"),&requested))return wm_bus_error(call,EINVAL);
	if(!requested){
		if(!wm_live_shell_broker(state,message->tgid)&&
			(!state->ime_target||gui_window_client_manager_window(
				&state->manager,WINDOW_QUERY_BY_ID,0,state->ime_target,0,&window
			)<0||window.owner_pid!=message->tgid))return wm_bus_error(call,EPERM);
		state->ime_requested=false;
		wm_set_ime(state,state->ime_visible,state->ime_target,state->ime_target_birth);
		wm_bus_ime_update(state);
		return 0;
	}
	if(!target||!birth||!state->ime_target_active)return wm_bus_error(call,ENOENT);
	state->manager.manager_target_id=target;
	state->manager.manager_target_birth=birth;
	if(gui_window_client_manager_window(&state->manager,WINDOW_QUERY_BY_ID,0,target,0,&window)<0)
		return wm_bus_error(call,errno);
	if(!window.birth||window.birth!=birth||!(window.flags&WINDOW_STATE_VISIBLE))
		return wm_bus_error(call,ESTALE);
	state->ime_requested=true;
	state->ime_terminal = wm_window_is_terminal(&window);
	wm_set_ime(state,true,target,birth);
	return 0;
}

static void wm_set_keyboards(wm_state*state,uint32_t keyboards){
	if(state->keyboards==keyboards)return;
	state->keyboards=keyboards;
	state->changes|=WM_CHANGE_IME;
	wm_recompute_layout(state);
	wm_bus_ime_update(state);
	if(state->mobile_layout)(void)wm_sync_all(state);
}

static int32_t wm_on_ime_status(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	ipcbus_writer writer;
	(void)bus,(void)message;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	wm_bus_int(&writer,"id",state->ime_target);
	wm_bus_int(&writer,"birth",(int64_t)state->ime_target_birth);
	wm_bus_bool(&writer,"visible",wm_ime_visible_now(state));
	wm_bus_bool(&writer,"touch",state->touch_typing||state->ime_requested);
	wm_bus_bool(&writer,"field",state->ime_visible);
	wm_bus_bool(&writer,"keyboard",state->keyboards!=0);
	ipcbus_write_map_end(&writer);
	return wm_bus_reply(call,&writer);
}

int32_t wm_on_inject_key(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	uint32_t code;
	bool pressed;
	(void)bus;
	if(!wm_input_caller_authorized(message)&&!wm_trust_shell(state,message)&&
		!wm_supervisor_caller(bus,state,message))return wm_bus_error(call,EACCES);
	if(state->kiosk.active)return wm_bus_error(call,EPERM);
	if(state->locked||state->modal_id)return wm_bus_error(call,EBUSY);
	if(wm_bus_number(message,"code",UINT16_MAX,&code)<0)return wm_bus_error(call,errno);
	if(!ipcbus_view_bool(ipcbus_view_get(message->value,"pressed"),&pressed))return wm_bus_error(call,EINVAL);
	return wm_inject_key(userdata,code,pressed)<0?wm_bus_error(call,errno):0;
}

int wm_tap_key(wm_state*state,wm_window_ref target,uint32_t code){
	uint64_t focus_serial;
	if(!state||!target.id||!target.birth){errno=EINVAL;return -1;}
	state->manager.manager_target_id=target.id;
	state->manager.manager_target_birth=target.birth;
	/* The seat hands an injected key to the keyboard focus, so the window takes it first. */
	if(gui_window_client_manager_activate(&state->manager,target.id,false,++state->cookie)<0||
		wm_target_focus_serial(state,target.id,&focus_serial)<0||
		gui_window_client_manager_inject_key(
			&state->manager,target.id,focus_serial,code,true,++state->cookie
		)<0||gui_window_client_manager_inject_key(
			&state->manager,target.id,focus_serial,code,false,++state->cookie
		)<0){
		state->manager.manager_target_id=0;
		state->manager.manager_target_birth=0;
		return -1;
	}
	state->manager.manager_target_id=0;
	state->manager.manager_target_birth=0;
	return 0;
}

bool wm_send_key_allowed(
	const wm_state*state,const gui_window_manager_window*window,
	int32_t caller_pid
){
	if(!state||!window||!caller_pid)return false;
	if(wm_live_ime_broker(state,caller_pid)&&wm_target_matches(state,window))return true;
	return wm_live_shell_broker(state,caller_pid)&&
		(window->flags&WINDOW_STATE_VISIBLE)&&(window->flags&WINDOW_STATE_FOCUSED);
}

int32_t wm_on_send_key(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	gui_window_manager_window window;
	uint32_t id,code;
	int64_t birth;
	uint64_t focus_serial;
	bool pressed;
	bool shell,supervisor;
	(void)bus;
	if(wm_bus_number(message,"id",UINT32_MAX,&id)<0||
		wm_bus_number(message,"code",UINT16_MAX,&code)<0||
		!ipcbus_view_int(ipcbus_view_get(message->value,"birth"),&birth)||birth<=0)
		return wm_bus_error(call,EINVAL);
	if(!id)return wm_bus_error(call,EINVAL);
	if(!wm_kiosk_allows_window(state,id))return wm_bus_error(call,EPERM);
	if(!ipcbus_view_bool(ipcbus_view_get(message->value,"pressed"),&pressed))return wm_bus_error(call,EINVAL);
	shell=wm_trust_shell(state,message);
	supervisor=!shell&&wm_supervisor_lock_target(
		state,message,id,(uint64_t)birth,&window);
	if(!shell&&!supervisor&&wm_require_shell_authority(state,message)<0)
		return wm_bus_error(call,errno);
	if(!supervisor&&wm_user_target(state,message,id,shell,&window)<0)
		return wm_bus_error(call,errno);
	if(!supervisor&&(!wm_send_key_allowed(state,&window,message->tgid)||
		(wm_live_shell_broker(state,message->tgid)&&
		!wm_live_ime_broker(state,message->tgid)&&code!=KEY_BACK)))
		return wm_bus_error(call,EPERM);
	if((pressed&&gui_window_client_manager_activate(&state->manager,id,false,++state->cookie)<0)||
		wm_target_focus_serial(state,id,&focus_serial)<0||
		gui_window_client_manager_inject_key(
			&state->manager,id,focus_serial,code,pressed,++state->cookie
		)<0)
		return wm_bus_error(call,errno);
	return 0;
}

int32_t wm_on_choose_layout(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	wm_state*state=userdata;
	uint32_t schema,mode,source,target;
	int refused;
	(void)bus;
	if((refused=wm_desktop_refusal(state)))return wm_bus_error(call,refused);
	if(wm_bus_number(message,"schema",UINT32_MAX,&schema)<0||schema!=1||
		wm_bus_number(message,"mode",UINT32_MAX,&mode)<0||
		wm_bus_number(message,"source",UINT32_MAX,&source)<0||
		wm_bus_number(message,"target",UINT32_MAX,&target)<0)
		return wm_bus_error(call,errno?:EINVAL);
	if(wm_gesture_choose_layout(state,mode,source,target)<0)return wm_bus_error(call,errno);
	return 0;
}

int32_t wm_on_send_input(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	wm_state*state=userdata;
	gui_window_manager_status status;
	gui_window_manager_window target={0};
	struct window_event activity={
		.type=WINDOW_EVENT_DEVICE_INPUT,
		.flags=WINDOW_EVENT_GLOBAL,
	};
	uint32_t id,kind,bustype,vendor,product,version,type,code;
	int64_t input_id,value,timestamp,sequence;
	(void)bus;
	if(!ipcbus_view_int(ipcbus_view_get(message->value,"id"),&input_id)||
		input_id<0||input_id>UINT32_MAX||
		wm_bus_number(message,"sourceKind",WINDOW_INPUT_SOURCE_GAMEPAD,&kind)<0||
		wm_bus_number(message,"sourceBustype",UINT16_MAX,&bustype)<0||
		wm_bus_number(message,"sourceVendor",UINT16_MAX,&vendor)<0||
		wm_bus_number(message,"sourceProduct",UINT16_MAX,&product)<0||
		wm_bus_number(message,"sourceVersion",UINT16_MAX,&version)<0||
		wm_bus_number(message,"inputType",EV_MAX,&type)<0||
		wm_bus_number(message,"inputCode",UINT16_MAX,&code)<0||
		!ipcbus_view_int(ipcbus_view_get(message->value,"inputValue"),&value)||
		value<INT32_MIN||value>INT32_MAX||
		!ipcbus_view_int(ipcbus_view_get(message->value,"timestampMs"),&timestamp)||
		timestamp<0||
		!ipcbus_view_int(ipcbus_view_get(message->value,"sequence"),&sequence)||
		sequence<0)return wm_bus_error(call,EINVAL);
	if(!wm_input_caller_authorized(message)&&!wm_trust_shell(state,message)&&
		!wm_supervisor_caller(bus,state,message))return wm_bus_error(call,EACCES);
	if(state->locked||state->modal_id)return wm_bus_error(call,EBUSY);
	id=input_id==WINDOW_UAPI_ID_AUTO?0:(uint32_t)input_id;
	if(kind!=WINDOW_INPUT_SOURCE_GAMEPAD&&
		kind!=WINDOW_INPUT_SOURCE_TOUCHSCREEN&&
		kind!=WINDOW_INPUT_SOURCE_TOUCHPAD)return wm_bus_error(call,EINVAL);
	if(kind==WINDOW_INPUT_SOURCE_TOUCHPAD){
		gui_window_manager_window shell={0};
		if(wm_require_shell_window(state)<0||gui_window_client_manager_window(
			&state->manager,WINDOW_QUERY_BY_ID,0,state->shell_window_id,0,&shell
		)<0||!wm_touchpad_input_authorized(state,&shell,message))
			return wm_bus_error(call,EACCES);
	}
	if(id&&gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,id,0,&target
	)<0)return wm_bus_error(call,errno);
	if(gui_window_client_manager_status(&state->manager,&status)<0)
		return wm_bus_error(call,errno);
	if(!id){
		if(kind!=WINDOW_INPUT_SOURCE_TOUCHPAD||!status.focused_id||
			status.focused_id==WINDOW_UAPI_ID_AUTO)
			return wm_bus_error(call,EACCES);
		id=status.focused_id;
	}
	if(!wm_kiosk_allows_window(state,id))return wm_bus_error(call,EPERM);
	if (status.focused_id != id &&
		(status.focused_id != WINDOW_UAPI_ID_AUTO ||
		id!=state->shell_window_id||
		!state->shell_window_birth||target.birth!=state->shell_window_birth||
		!(target.flags&WINDOW_STATE_VISIBLE)||
		!wm_is_desktop_shell_surface(state,&target)||
		(message->uid!=0&&!wm_trust_shell(state,message)&&
			!wm_supervisor_caller(bus,state,message))))
		return wm_bus_error(call,EACCES);
	if(gui_window_client_manager_send_input(
		&state->manager,id,kind,(uint16_t)bustype,(uint16_t)vendor,
		(uint16_t)product,(uint16_t)version,(uint16_t)type,(uint16_t)code,
		(int32_t)value,(uint64_t)timestamp,(uint64_t)sequence,++state->cookie
	)<0)return wm_bus_error(call,errno);
	activity.input.timestamp_ms=(uint64_t)timestamp;
	activity.input.source_kind=kind;
	activity.input.input_type=(uint16_t)type;
	activity.input.input_code=(uint16_t)code;
	activity.input.input_value=(int32_t)value;
	wm_state_note_activity(state,&activity);
	return 0;
}

int32_t wm_on_touchpad_route(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	wm_state*state=userdata;
	gui_window_manager_window shell={0};
	uint32_t bustype,vendor,product,version;
	bool grabbed;
	(void)bus;
	if(wm_bus_number(message,"sourceBustype",UINT16_MAX,&bustype)<0||
		wm_bus_number(message,"sourceVendor",UINT16_MAX,&vendor)<0||
		wm_bus_number(message,"sourceProduct",UINT16_MAX,&product)<0||
		wm_bus_number(message,"sourceVersion",UINT16_MAX,&version)<0||
		!ipcbus_view_bool(ipcbus_view_get(message->value,"grabbed"),&grabbed))
		return wm_bus_error(call,EINVAL);
	int refused=grabbed?wm_desktop_refusal(state):0;
	if(refused)return wm_bus_error(call,refused);
	struct wm_touchpad_grab*grab=wm_touchpad_find(state,bustype,vendor,product,version);
	/* Letting a grab go needs no shell surface: whoever it was granted to, or a trusted one, may. */
	bool releasing=!grabbed&&((grab&&grab->bus==message->bus)||
		wm_trust_shell(state,message)||wm_trust_touchpad(state,message));
	if(!releasing&&(wm_require_shell_window(state)<0||gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,state->shell_window_id,0,&shell
	)<0||!wm_touchpad_input_authorized(state,&shell,message)))
		return wm_bus_error(call,EACCES);
	/* Suspended, it is not held in the kernel: letting it go only drops the record. */
	if(!grabbed&&grab&&grab->suspended){
		wm_touchpad_forget(grab);
		return 0;
	}
	for(size_t index=0;grabbed&&!grab&&index<WM_TOUCHPAD_GRAB_MAX;index++)
		if(!state->touchpad_grabs[index].held)grab=&state->touchpad_grabs[index];
	if(grabbed&&!grab)return wm_bus_error(call,ENOSPC);
	int pidfd=-1;
	if(grabbed&&(pidfd=pidfd_open(message->tgid,0))<0)return wm_bus_error(call,errno);
	if(gui_window_client_manager_touchpad(
		&state->manager,(uint16_t)bustype,(uint16_t)vendor,
		(uint16_t)product,(uint16_t)version,grabbed
	)<0){
		int saved=errno;
		if(pidfd>=0)close(pidfd);
		return wm_bus_error(call,saved);
	}
	if(grab)wm_touchpad_forget(grab);
	if(grabbed)*grab=(struct wm_touchpad_grab){
		.bus=message->bus,.pidfd=pidfd,.bustype=(uint16_t)bustype,.vendor=(uint16_t)vendor,
		.product=(uint16_t)product,.version=(uint16_t)version,.held=true,
	};
	return 0;
}

static int32_t wm_on_handheld_lifecycle(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	wm_state*state=userdata;
	gui_window_manager_window shell={0},target={0};
	gui_window_manager_status status;
	const char*method,*channel,*contract;
	ipcbus_writer writer;
	uint32_t id,generation;
	int signal_number,index;
	bool target_gone=false;
	(void)bus;
	method=ipcbus_view_string(ipcbus_view_get(message->value,"method"),NULL);
	channel=ipcbus_view_string(ipcbus_view_get(message->value,"channel"),NULL);
	contract=ipcbus_view_string(ipcbus_view_get(message->value,"contract"),NULL);
	if(!method||!channel||!contract||strcmp(channel,"HandheldLifecycle")||
		strcmp(contract,"ipcbus-v1")||(
		strcmp(method,"Pause")&&strcmp(method,"Resume"))||
		wm_bus_window(message,&id)<0||wm_bus_number(message,"generation",UINT32_MAX,&generation)<0)
		return wm_bus_error(call,EINVAL);
	if(wm_require_shell_window(state)<0||gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,state->shell_window_id,0,&shell
	)<0||!wm_send_input_authorized(&shell,message->tgid,message->role))
		return wm_bus_error(call,EACCES);
	if(gui_window_client_manager_status(&state->manager,&status)<0)
		return wm_bus_error(call,errno);
	if(!strcmp(method,"Pause")&&status.focused_id!=id)
		return wm_bus_error(call,EACCES);
	if(gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,id,0,&target
	)<0){
		if(strcmp(method,"Resume"))return wm_bus_error(call,errno?:ENOENT);
		target_gone=true;
		index=-1;
		for(size_t at=0;at<state->handheld_pause_count;at++)
			if(state->handheld_pauses[at].window_id==id){index=(int)at;break;}
		if(index<0)return wm_bus_error(call,ENOENT);
		if(wm_handheld_pause_begin_resume(state,(size_t)index,generation)<0)
			return wm_bus_error(call,errno);
	}else{
		if(target.owner_pid<=0||target.owner_pid==shell.owner_pid||
			!(target.flags&WINDOW_STATE_VISIBLE))return wm_bus_error(call,EPERM);
		index=wm_handheld_pause_find(state,id,target.birth);
		if(!strcmp(method,"Pause")){
			/* An entry a failed resume left is not known to be stopped: pause afresh. */
			if(index>=0&&state->handheld_pauses[index].intent!=WM_HANDHELD_PAUSE_INTENT_PAUSED){
				wm_handheld_pause_remove(state,(size_t)index,false);
				index=-1;
			}
			if(index<0){
				pid_t process_group;
				uint64_t owner_starttime;
				struct wm_handheld_pause entry;
				if(state->handheld_pause_count>=WM_HANDHELD_PAUSE_MAX){errno=EBUSY;return wm_bus_error(call,errno);}
				/* esysmgr checks its own targets, which the pid names: no group then. */
				if(wm_handheld_pause_brokered(state,target.owner_pid))process_group=0;
				else if(wm_handheld_pause_group_for(target.owner_pid,shell.owner_pid,&process_group)<0)
					return wm_bus_error(call,errno?:EPERM);
				if(wm_handheld_pause_process_starttime(target.owner_pid,&owner_starttime)<0)
					return wm_bus_error(call,errno?:ESRCH);
				entry=(struct wm_handheld_pause){
					.window_id=id,.birth=target.birth,.owner_pid=target.owner_pid,
					.process_group=process_group,.owner_starttime=owner_starttime,
					.intent=WM_HANDHELD_PAUSE_INTENT_PAUSE_PENDING,
					.generation=generation,.acknowledged=false,
					.shell_id=shell.id,.shell_birth=shell.birth,
					.shell_owner_pid=shell.owner_pid,
				};
				state->handheld_pauses[state->handheld_pause_count++]=entry;
				if(wm_handheld_pause_persist(state)<0){
					int saved=errno;
					--state->handheld_pause_count;
					(void)wm_handheld_pause_persist(state);
					errno=saved;
					return wm_bus_error(call,errno);
				}
				state->handheld_pause_persistence_loaded=true;
				if(wm_handheld_pause_signal(
					state,target.owner_pid,owner_starttime,process_group,SIGSTOP
				)<0){
					int saved=errno;
					wm_handheld_pause_remove(state,state->handheld_pause_count-1U,true);
					errno=saved;
					return wm_bus_error(call,errno);
				}
				state->handheld_pauses[state->handheld_pause_count-1U].intent=
					WM_HANDHELD_PAUSE_INTENT_PAUSED;
				if(wm_handheld_pause_persist(state)<0)
					aux_log(AUX_LOG_WARN,"window-manager","journal paused lease: %s",strerror(errno));
			}
		}else{
			signal_number=SIGCONT;
			if(index>=0){
				if(wm_handheld_pause_begin_resume(state,(size_t)index,generation)<0)
					return wm_bus_error(call,errno);
			}
			else{
				pid_t process_group=0;
				uint64_t owner_starttime=0;
				if(wm_handheld_pause_brokered(state,target.owner_pid)){
					if(wm_handheld_pause_process_starttime(target.owner_pid,&owner_starttime)<0)
						return wm_bus_error(call,errno?:ESRCH);
				}else if(wm_handheld_pause_group_for(target.owner_pid,shell.owner_pid,&process_group)<0)
					return wm_bus_error(call,errno?:EPERM);
				if(wm_handheld_pause_signal(
					state,target.owner_pid,owner_starttime,process_group,signal_number
				)<0)
					return wm_bus_error(call,errno);
			}
		}
	}
	if(state->handheld_lifecycle_channel>=0){
		ipcbus_writer event;
		ipcbus_writer_init(&event,NULL,0);
		ipcbus_write_map_begin(&event);
		ipcbus_write_key(&event,"method");ipcbus_write_string(&event,method);
		ipcbus_write_key(&event,"channel");ipcbus_write_string(&event,"HandheldLifecycle");
		ipcbus_write_key(&event,"contract");ipcbus_write_string(&event,"ipcbus-v1");
		wm_bus_int(&event,"id",id);
		wm_bus_int(&event,"generation",generation);
		wm_bus_bool(&event,"accepted",true);
		wm_bus_bool(&event,"paused",!strcmp(method,"Pause")&&!target_gone);
		wm_bus_int(&event,"ownerPid",target_gone?0:target.owner_pid);
		wm_bus_bool(&event,"targetGone",target_gone);
		ipcbus_write_map_end(&event);
		(void)ipcbus_send_channel_writer(state->handheld_lifecycle_channel,&event);
		ipcbus_writer_fini(&event);
	}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"method");ipcbus_write_string(&writer,method);
	ipcbus_write_key(&writer,"channel");ipcbus_write_string(&writer,"HandheldLifecycle");
	ipcbus_write_key(&writer,"contract");ipcbus_write_string(&writer,"ipcbus-v1");
	wm_bus_bool(&writer,"accepted",true);
	wm_bus_int(&writer,"generation",generation);
	wm_bus_bool(&writer,"paused",!strcmp(method,"Pause")&&!target_gone);
	wm_bus_int(&writer,"ownerPid",target_gone?0:target.owner_pid);
	wm_bus_bool(&writer,"targetGone",target_gone);
	ipcbus_write_map_end(&writer);
	return wm_bus_reply(call,&writer);
}

static int32_t wm_on_handheld_lifecycle_ack(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	wm_state*state=userdata;
	const char*method,*channel,*contract;
	uint32_t id,generation;
	int index;
	(void)bus;
	method=ipcbus_view_string(ipcbus_view_get(message->value,"method"),NULL);
	channel=ipcbus_view_string(ipcbus_view_get(message->value,"channel"),NULL);
	contract=ipcbus_view_string(ipcbus_view_get(message->value,"contract"),NULL);
	if(!method||!channel||!contract||strcmp(channel,"HandheldLifecycle")||
		strcmp(contract,"ipcbus-v1")||(strcmp(method,"Pause")&&strcmp(method,"Resume"))||
		wm_bus_window(message,&id)<0||
		wm_bus_number(message,"generation",UINT32_MAX,&generation)<0||
		wm_require_shell_authority(state,message)<0)
		return wm_bus_error(call,errno?:EACCES);
	index=wm_handheld_pause_find_id(state,id);
	if(index<0&&(!strcmp(method,"Resume"))){
		return 0;
	}
	if(index<0||state->handheld_pauses[index].generation!=generation)
		return wm_bus_error(call,EAGAIN);
	if(!strcmp(method,"Pause")){
		if(state->handheld_pauses[index].intent!=WM_HANDHELD_PAUSE_INTENT_PAUSE_PENDING&&
			state->handheld_pauses[index].intent!=WM_HANDHELD_PAUSE_INTENT_PAUSED)
			return wm_bus_error(call,EAGAIN);
		state->handheld_pauses[index].intent=WM_HANDHELD_PAUSE_INTENT_PAUSED;
		state->handheld_pauses[index].acknowledged=true;
		if(wm_handheld_pause_persist(state)<0)return wm_bus_error(call,errno);
	}else{
		if(state->handheld_pauses[index].intent!=WM_HANDHELD_PAUSE_INTENT_RESUME_PENDING)
			return wm_bus_error(call,EAGAIN);
		wm_handheld_pause_remove(state,(size_t)index,false);
	}
	return 0;
}

static void wm_bus_activity(ipcbus_writer*writer,const wm_state*state){
	ipcbus_writer_init(writer,NULL,0);
	ipcbus_write_map_begin(writer);
	wm_bus_int(writer,"timestamp",(int64_t)state->last_activity_ms);
	wm_bus_int(writer,"events",(int64_t)state->activity_events);
	ipcbus_write_map_end(writer);
}

static void wm_bus_navigation(ipcbus_writer*writer,const wm_state*state){
	ipcbus_writer_init(writer,NULL,0);
	ipcbus_write_map_begin(writer);
	wm_bus_int(writer,"schema",1);
	wm_bus_int(writer,"epoch",(int64_t)state->navigation_epoch);
	wm_bus_int(writer,"revision",(int64_t)state->navigation_revision);
	wm_bus_int(writer,"action",state->navigation_action);
	wm_bus_int(writer,"window",state->navigation_window);
	wm_bus_int(writer,"edge",state->navigation_edge);
	wm_bus_int(writer,"changes",state->changes);
	wm_bus_string(writer,"mode",state->prefs.nav==SHELL_PREFS_NAV_GESTURES?"gestures":"buttons");
	wm_bus_bool(writer,"immersive",state->navigation_immersive);
	wm_bus_bool(writer,"handleVisible",state->navigation_handle_visible);
	wm_bus_bool(writer,"backHandler",state->navigation_back_handler);
	ipcbus_write_key(writer,"Chooser");
	ipcbus_write_map_begin(writer);
	wm_bus_int(writer,"mode",state->gesture_extra?state->gesture_extra->layout_pending:0);
	wm_bus_int(writer,"source",state->gesture_extra?state->gesture_extra->layout_source_id:0);
	wm_bus_int(writer,"selected",state->gesture_extra?state->gesture_extra->layout_selected_id:0);
	ipcbus_write_key(writer,"targets");
	ipcbus_write_array_begin(writer);
	if(state->gesture_extra)for(size_t index=0;index<state->gesture_extra->layout_target_count;index++)
		ipcbus_write_int(writer,state->gesture_extra->layout_targets[index]);
	ipcbus_write_array_end(writer);
	ipcbus_write_map_end(writer);
	ipcbus_write_map_end(writer);
}

static bool wm_supervisor_lock_target(
	wm_state*state,const ipcbus_message*message,uint32_t id,uint64_t birth,
	gui_window_manager_window*window
){
	gui_window_desktop desktop;
	if(!state||!message||!window||!state->locked||state->lock_id!=id||state->lock_birth!=birth||
		!message->bus||message->tgid!=state->trust.supervisor_tgid||
		(state->trust.supervisor_bus&&message->bus!=state->trust.supervisor_bus)||
		!wm_pidfd_alive(state->trust.supervisor_fd))return false;
	if(gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,id,0,window
	)<0||window->birth!=birth||gui_window_client_desktop_get(
		&state->manager,WINDOW_UAPI_DESKTOP_ACTIVE,&desktop
	)<0||window->desktop_id!=desktop.id)return false;
	return true;
}

static bool wm_ambient_snapshot_authorized(
	wm_state*state,const ipcbus_message*message,uint32_t id,uint64_t birth,
	gui_window_manager_window*window
){
	return wm_supervisor_lock_target(state,message,id,birth,window);
}

static int32_t wm_on_snapshot(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	gui_window_manager_window window;
	gui_window_desktop desktop;
	wm_snapshot snapshot;
	uint32_t id,width,height;
	int64_t birth;
	int32_t result;
	bool shell;
	(void)bus;
	if(wm_bus_window(message,&id)<0||wm_bus_number(message,"width",UINT32_MAX,&width)<0||
		wm_bus_number(message,"height",UINT32_MAX,&height)<0)return wm_bus_error(call,errno);
	if(!ipcbus_view_int(ipcbus_view_get(message->value,"birth"),&birth)||birth<=0)return wm_bus_error(call,EINVAL);
	shell=wm_trust_shell(state,message);
	if(!shell){
		if(!wm_ambient_snapshot_authorized(state,message,id,(uint64_t)birth,&window))
			return wm_bus_error(call,EPERM);
	}else if(wm_user_target(state,message,id,true,&window)<0||
		gui_window_client_desktop_get(&state->manager,WINDOW_UAPI_DESKTOP_ACTIVE,&desktop)<0)
		return wm_bus_error(call,errno);
	if(window.birth!=(uint64_t)birth||
		(shell&&window.desktop_id!=desktop.id))
		return wm_bus_error(call,window.birth!=(uint64_t)birth?ESTALE:EPERM);
	if(shell&&!wm_scene_task_window(state,&window))return wm_bus_error(call,EPERM);
	if(wm_snapshot_capture(userdata,id,width,height,&snapshot)<0)return wm_bus_error(call,errno);
	result=wm_bus_reply_pixels(
		call,snapshot.fd,snapshot.info.width,snapshot.info.height,snapshot.info.stride,snapshot.info.frame
	);
	wm_snapshot_release(&snapshot);
	return result;
}

static int32_t wm_on_screenshot(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	wm_snapshot snapshot;
	int32_t result;
	(void)bus,(void)message;
	if(!wm_screenshot_uid_authorized(message)&&!wm_trust_shell(state,message))
		return wm_bus_error(call,EACCES);
	if(state->locked)return wm_bus_error(call,EBUSY);
	if(wm_screenshot_capture(userdata,&snapshot)<0)return wm_bus_error(call,errno);
	result=wm_bus_reply_pixels(
		call,snapshot.fd,snapshot.info.width,snapshot.info.height,snapshot.info.stride,snapshot.info.frame
	);
	wm_snapshot_release(&snapshot);
	return result;
}

static int32_t wm_on_icon(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	struct wm_icon_info info;
	const char*name;
	uint32_t size=0;
	int fd;
	(void)bus,(void)userdata;
	if(!(name=ipcbus_view_string(ipcbus_view_get(message->value,"name"),NULL)))return wm_bus_error(call,EINVAL);
	if(ipcbus_view_get(message->value,"size").at&&wm_bus_number(message,"size",UINT32_MAX,&size)<0)
		return wm_bus_error(call,errno);
	if(wm_icon_pool_get(name,size,&info,&fd)<0)return wm_bus_error(call,errno);
	return wm_bus_reply_pixels(call,fd,info.width,info.height,info.stride,0);
}

/* Each failure in a row doubles the wait, up to WM_PREFS_RETRY_MAX_MS. */
static void wm_prefs_retry_later(wm_state*state){
	uint32_t delay=state->prefs_retry_delay_ms*2U;
	if(delay<WM_PREFS_RETRY_MIN_MS)delay=WM_PREFS_RETRY_MIN_MS;
	if(delay>WM_PREFS_RETRY_MAX_MS)delay=WM_PREFS_RETRY_MAX_MS;
	state->prefs_retry_delay_ms=delay;
	state->prefs_retry_ms=wm_now_ms()+delay;
}

/*
 * Reads the settings and shows them; keeps the old ones when either fails.
 * True when it is worth trying again.
 */
static bool wm_prefs_apply(wm_state*state){
	shell_prefs old_prefs;
	gui_watch_policy old_policy;
	uint32_t old_status,old_nav,old_ime,old_configured_dpi;
	bool old_mobile;
	int saved;
	old_prefs=state->prefs;old_policy=state->watch_policy;
	old_status=state->status_h;old_nav=state->nav_h;old_ime=state->ime_h;
	old_mobile=state->mobile_layout;
	old_configured_dpi=state->configured_dpi;
	if(wm_state_reload_prefs(state)<0){
		saved=errno;
		state->prefs=old_prefs;state->watch_policy=old_policy;
		state->status_h=old_status;state->nav_h=old_nav;state->ime_h=old_ime;
		state->mobile_layout=old_mobile;state->configured_dpi=old_configured_dpi;
		shell_prefs_set_ui_dpi(state->prefs.dpi);
		aux_m3_scheme_for(&wm_chrome_m3,state->prefs.theme);
		wm_chrome_m3_ready=true;
		wm_state_apply_layout(state);
		(void)wm_gesture_apply_config(state);
		if(state->manager.manager_claimed)(void)wm_gesture_apply_regions(state);
		/* What is there but makes no sense waits for the next change. */
		return saved!=EINVAL&&saved!=EEXIST&&saved!=ENAMETOOLONG;
	}
	state->changes|=WM_CHANGE_PREFS;
	wm_restyle_all_chrome(state);
	if(wm_sync_all(state)<0){
		state->prefs=old_prefs;state->watch_policy=old_policy;
		state->status_h=old_status;state->nav_h=old_nav;state->ime_h=old_ime;
		state->mobile_layout=old_mobile;state->configured_dpi=old_configured_dpi;
		shell_prefs_set_ui_dpi(state->prefs.dpi);
		aux_m3_scheme_for(&wm_chrome_m3,state->prefs.theme);
		wm_chrome_m3_ready=true;
		wm_state_apply_layout(state);
		(void)wm_gesture_apply_config(state);
		if(state->manager.manager_claimed)(void)wm_gesture_apply_regions(state);
		wm_restyle_all_chrome(state);
		(void)wm_sync_all(state);
		return true;
	}
	return false;
}

/* A change is announced once, so one that could not be applied is tried again. */
static void wm_prefs_update(wm_state*state){
	if(wm_prefs_apply(state)){
		wm_prefs_retry_later(state);
		return;
	}
	state->prefs_retry_ms=0;
	state->prefs_retry_delay_ms=0;
}

void wm_prefs_saved(int bus,int watch,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	(void)bus;
	if(message->type==IPCBUS_MSG_HANGUP){
		/* The service that announces changes went away: subscribe again. */
		if(watch!=state->prefs_watch)return;
		(void)ipcbus_close(watch);
		state->prefs_watch=-1;
		wm_prefs_retry_later(state);
		return;
	}
	/* Lost events count as a change: one of them may have announced one. */
	if(shell_prefs_changed(message))wm_prefs_update(state);
}

void wm_state_dispatch_prefs(wm_state*state){
	if(!state->prefs_retry_ms||wm_now_ms()<state->prefs_retry_ms)return;
	if(state->prefs_watch<0&&
		(state->prefs_watch=shell_prefs_watch(state->bus,wm_prefs_saved,state))<0){
		wm_prefs_retry_later(state);
		return;
	}
	wm_prefs_update(state);
}

void wm_state_note_output_event(
	wm_state*state,const struct window_event*event
){
	uint32_t bit=0;
	if(!state||!event)return;
	switch(event->type){
		case WINDOW_EVENT_MANAGER_CLAIM_RELEASED:
			bit=WM_OUTPUT_CLAIM_RELEASED;
		break;
		case WINDOW_EVENT_COMMIT_DONE:
			bit=WM_OUTPUT_COMMIT_DONE;
		break;
		case WINDOW_EVENT_INPUT_CAPABILITIES_CHANGED:
			state->output_check_pending=true;
			state->output_check_ms=0;
			state->output_event_serial++;
		return;
		case WINDOW_EVENT_FIRMWARE_RETIRED:
			bit=WM_OUTPUT_FIRMWARE_RETIRED;
		break;
		default:return;
	}
	state->output_events|=bit;
	state->output_event_serial++;
	if(bit==WM_OUTPUT_COMMIT_DONE&&state->resize_preview_pending_present){
		state->resize_preview_retry_ms=0;
		state->resize_preview_retry_backoff_ms=0;
		(void)wm_resize_preview_retry(state);
	}
}

static void wm_output_event(
	int bus,int subscription,const ipcbus_message*message,void*userdata
){
	wm_state*state=userdata;
	struct window_event event;
	const void*blob;
	size_t length;
	(void)bus,(void)subscription;
	if(!state||!message)return;
	if(message->type==IPCBUS_MSG_LOST||message->type==IPCBUS_MSG_HANGUP){
		state->output_events|=WM_OUTPUT_ALL_EVENTS;
		state->output_event_serial++;
		return;
	}
	if(message->type!=IPCBUS_MSG_EVENT)return;
	blob=ipcbus_view_blob(ipcbus_view_get(message->value,"event"),&length);
	if(!blob||length!=sizeof(event))return;
	memcpy(&event,blob,sizeof(event));
	wm_state_note_output_event(state,&event);
}

static void wm_outputs_changed(
	int bus,int subscription,const ipcbus_message*message,void*userdata
){
	wm_state*state=userdata;
	(void)bus,(void)subscription;
	if(message->type==IPCBUS_MSG_EVENT||message->type==IPCBUS_MSG_LOST||
		message->type==IPCBUS_MSG_UP){
		state->output_check_pending=true;
		state->output_check_ms=0;
	}
}

int wm_state_watch_outputs(wm_state*state,const char*path){
	return ipcbus_subscribe(state->bus,path,"OutputsChanged",wm_outputs_changed,state);
}

typedef struct wm_bus_method{
	wm_state*state;
	ipcbus_method_cb callback;
	bool shell;
	unsigned fields;
}wm_bus_method;

static void wm_bus_cancel(int bus,int handle,const ipcbus_message*message,void*userdata){
	wm_bus_method*method=userdata;
	wm_show_canceled(bus,handle,message,method->state);
}

static int32_t wm_bus_dispatch(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_bus_method*method=userdata;
	wm_state*state=method->state;
	int32_t status;
	if(method->shell&&!wm_trust_shell(state,message))return wm_bus_error(call,EPERM);
	if(ipcbus_view_size(message->value)>1024U)return wm_bus_error(call,E2BIG);
	if(!(method->callback==wm_on_ime_hide&&ipcbus_view_is_null(message->value))){
		if(method->fields){
			size_t count=ipcbus_view_count(message->value);
			bool activate=method->callback==wm_on_activate;
			bool optional=(activate||method->callback==wm_on_minimize)&&
				ipcbus_view_get(message->value,"birth").at;
			if(activate&&ipcbus_view_get(message->value,"rev").at)optional=true;
			if(ipcbus_view_type(message->value)!=IPCBUS_TYPE_MAP||
				(count!=method->fields&&!(optional&&count==2)))
				return wm_bus_error(call,EINVAL);
		}else if(!ipcbus_view_is_null(message->value))return wm_bus_error(call,EINVAL);
	}
	status=method->callback(bus,call,message,state);
	wm_pin_target(state,NULL);
	return status;
}

/*
 * What tells of other windows or of the user's input is read by the session's
 * components, never by its applications. A manager that cannot give the object
 * to their group leaves it to its own account.
 */
static int wm_bus_session_only(int object){
	if(ipcbus_chown(object,(uid_t)-1,WINDOW_SESSION_GID)<0)return errno==EPERM?0:-1;
	return ipcbus_chmod(object,0440);
}

/* A group filled or emptied, as an application's does when it starts or ends. */
static void wm_cgroup_changed(
	int bus,int subscription,const ipcbus_message*message,void*userdata
){
	wm_state*state=userdata;
	uint64_t newest;
	(void)bus;(void)subscription;
	/*
	 * After lost events nothing says when a launch started, and those still
	 * queued may have timed a dropped one from now: no pending launch keeps its
	 * chance.
	 */
	if(message&&message->type==IPCBUS_MSG_LOST){
		(void)wm_launch_list(state,NULL,0,&newest);
		wm_launch_end(&state->launch_focus,newest);
		return;
	}
	wm_launch_scan(state);
}

void wm_test_cgroup_changed(wm_state*state){
	wm_cgroup_changed(-1,-1,NULL,state);
}

void wm_launch_watch(wm_state*state,const char*path){
	state->launch_focus.degraded=ipcbus_subscribe(state->bus,path,"Events",wm_cgroup_changed,state)<0;
	if(state->launch_focus.degraded)aux_log(AUX_LOG_WARN,"window-manager",
		"no group events, a launched application is focused only from the desktop: %s",strerror(errno));
}

bool wm_test_focus_admits(wm_state*state,uint32_t id){
	gui_window_manager_window window;
	return !wm_manager_query_ref(state,(wm_window_ref){id,0},&window)&&wm_focus_admits(state,&window);
}

int wm_bus_open(wm_state*state){
	static const struct{
		const char*name;
		ipcbus_method_cb callback;
		bool app,shell;
		unsigned fields;
	}methods[]={
		{"AuthorizeShell",wm_on_authorize_shell,false,false,2},
		{"AuthorizeTouchpad",wm_on_authorize_touchpad,false,false,2},
		{"AttachShell",wm_on_attach_shell,false,false,1},
		{"Activate",wm_on_activate,true,false,1},
		{"Close",wm_on_close,false,true,2},
		{"RequestClose",wm_on_request_close,false,true,2},
		{"Show",wm_on_show,true,false,1},
		{"ShowFullscreen",wm_on_show_fullscreen,true,false,1},
		{"MoveWindow",wm_on_move_window,false,false,6},
		{"MigrateWindow",wm_on_migrate_window,false,false,7},
		{"FocusWindow",wm_on_focus_window,false,false,1},
		{"FreezeInput",wm_on_freeze_input,false,false,1},
		{"RouteInput",wm_on_route_input,false,false,2},
		{"Placeholder",wm_on_placeholder,false,false,2},
		{"SetTransient",wm_on_set_transient,true,false,3},
		{"ShowModal",wm_on_show_modal,false,false,1},
		{"HideModal",wm_on_hide_modal,false,false,1},
		{"LockSurface",wm_on_lock_surface,false,false,2},
		{"Minimize",wm_on_minimize,true,false,1},
		{"ToggleMaximize",wm_on_toggle_maximize,false,true,2},
		{"SnapLeft",wm_on_snap_left,false,true,2},
		{"SnapRight",wm_on_snap_right,false,true,2},
		{"SnapTopLeft",wm_on_snap_top_left,false,true,2},
		{"SnapTopRight",wm_on_snap_top_right,false,true,2},
		{"SnapBottomLeft",wm_on_snap_bottom_left,false,true,2},
		{"SnapBottomRight",wm_on_snap_bottom_right,false,true,2},
		{"RestoreOrMinimize",wm_on_restore_or_minimize,false,true,2},
		{"ShowDesktop",wm_on_show_desktop,false,true,0},
		{"ShowRecents",wm_on_show_recents,false,true,4},
		{"SetLaunchOrigin",wm_on_set_launch_origin,false,true,5},
		{"SetRecentsOrigin",wm_on_set_recents_origin,false,true,4},
		{"SetWorkarea",wm_on_set_workarea,false,true,3},
		{"ImeShow",wm_on_ime_show,true,false,1},
		{"ImeHide",wm_on_ime_hide,true,false,1},
		{"ImeRequest",wm_on_ime_request,false,true,1},
		{"ImeStatus",wm_on_ime_status,false,true,0},
		{"InjectKey",wm_on_inject_key,false,true,2},
		{"SendKey",wm_on_send_key,false,false,4},
		{"Snapshot",wm_on_snapshot,false,false,4},
		{"Screenshot",wm_on_screenshot,false,false,0},
		{"Icon",wm_on_icon,false,false,2},
		{"SetRotation",wm_on_set_rotation,false,false,1},
		{"SetRotationLock",wm_on_set_rotation_lock,false,true,2},
		{"ChooseLayout",wm_on_choose_layout,false,true,4},
		{"ArmKiosk",wm_on_arm_kiosk,false,false,0},
		{"EnterKiosk",wm_on_enter_kiosk,false,false,1},
		{"ExitKiosk",wm_on_exit_kiosk,false,false,0},
		{"KioskStatus",wm_on_kiosk_status,false,false,0},
		{"SendInput",wm_on_send_input,false,false,11},
		{"TouchpadRoute",wm_on_touchpad_route,false,false,5},
		{"HandheldLifecycle",wm_on_handheld_lifecycle,false,false,5},
		{"HandheldLifecycleAck",wm_on_handheld_lifecycle_ack,false,false,5},
		{"SetSafeArea",wm_on_set_safe_area,false,true,5},
		{"SetCutoutExtend",wm_on_set_cutout_extend,false,false,2},
		{"Split",wm_on_split,false,true,3},
		{"SetSplitRatio",wm_on_set_split_ratio,false,true,1},
		{"Float",wm_on_float,false,true,1},
	};
	wm_bus_method*bindings;
	gid_t gid=getegid();
	/* A bus of its own: the windows' waits serve the process's, and must not call the manager back. */
	if((state->bus=ipcbus_create())<0)return -1;
	/* Applications are in the manager's own group: what is not theirs starts as its account's alone. */
	if(ipcbus_set_mode(state->bus,0400)<0)return -1;
	if(wm_scene_open(state)<0||wm_bus_session_only(state->scene_property)<0)return -1;
	if((state->handheld_lifecycle_channel=ipcbus_create_channel(
		state->bus,state->bus_path,"HandheldLifecycle"))<0||
		wm_bus_session_only(state->handheld_lifecycle_channel)<0)return -1;
	if(ipcbus_set_mode(state->bus,0440)<0)return -1;
	if((state->changed_channel=ipcbus_create_channel(state->bus,state->bus_path,"Changed"))<0)return -1;
	if((state->output_event_subscription=ipcbus_subscribe(
		state->bus,state->manager.path,"Events",wm_output_event,state
	))<0)return -1;
	wm_launch_watch(state,"/kernel/cgroup");
	if(wm_state_watch_outputs(state,"/kernel/window")<0)return -1;
	{
		ipcbus_writer writer;
		gui_safe_insets safe_area={
			.left=state->safe_left,.top=state->safe_top,
			.right=state->safe_right,.bottom=state->safe_bottom,
		};
		wm_state_workarea(state,&state->workarea_shown_top,&state->workarea_shown_bottom);
		wm_bus_workarea(&writer,state->workarea_shown_top,state->workarea_shown_bottom);
		state->workarea_property=ipcbus_create_property_writer(
			state->bus,state->bus_path,"Workarea",IPCBUS_PROP_READONLY,&writer,NULL,NULL
		);
		ipcbus_writer_fini(&writer);
		if(state->workarea_property<0)return -1;
		wm_bus_safe_area(&writer,&safe_area);
		state->safe_area_property=ipcbus_create_property_writer(
			state->bus,state->bus_path,"SafeArea",IPCBUS_PROP_READONLY,&writer,NULL,NULL
		);
		ipcbus_writer_fini(&writer);
		if(state->safe_area_property<0)return -1;
		state->safe_area_shown=safe_area;
		if(ipcbus_set_mode(state->bus,0400)<0)return -1;
		wm_bus_activity(&writer,state);
		state->activity_property=ipcbus_create_property_writer(
			state->bus,state->bus_path,"Activity",IPCBUS_PROP_READONLY,&writer,NULL,NULL
		);
		ipcbus_writer_fini(&writer);
		if(state->activity_property<0||wm_bus_session_only(state->activity_property)<0)return -1;
		state->activity_shown_ms=state->last_activity_ms;
		state->activity_shown_events=state->activity_events;
		wm_bus_ime_status(&writer,state);
		state->ime_property=ipcbus_create_property_writer(
			state->bus,state->bus_path,"ImeStatus",IPCBUS_PROP_READONLY,
			&writer,NULL,NULL
		);
		ipcbus_writer_fini(&writer);
		if(state->ime_property<0||wm_bus_session_only(state->ime_property)<0)return -1;
		state->ime_shown_target=state->ime_target;
		state->ime_shown_birth=state->ime_target_birth;
		state->ime_shown_visible=wm_ime_visible_now(state);
		state->ime_shown_touch=state->touch_typing||state->ime_requested;
		state->ime_shown_field=state->ime_visible;
		state->ime_shown_keyboard=state->keyboards!=0;
		wm_bus_navigation(&writer,state);
		state->navigation_property=ipcbus_create_property_writer(
			state->bus,state->bus_path,"NavigationState",IPCBUS_PROP_READONLY,
			&writer,NULL,NULL
		);
		ipcbus_writer_fini(&writer);
		if(state->navigation_property<0||wm_bus_session_only(state->navigation_property)<0)return -1;
		state->navigation_shown_revision=state->navigation_revision;
	}
	if(!(bindings=calloc(sizeof(methods)/sizeof(methods[0]),sizeof(*bindings))))return -1;
	state->bus_methods=bindings;
	for(size_t index=0;index<sizeof(methods)/sizeof(methods[0]);index++){
		bool show=methods[index].callback==wm_on_show;
		bool input=methods[index].callback==wm_on_send_input||
			methods[index].callback==wm_on_inject_key;
		bool screenshot=methods[index].callback==wm_on_screenshot;
		/* The delegated shell is not this user's, so these are decided by who calls. */
		bool grouped=methods[index].app||methods[index].shell||
			methods[index].callback==wm_on_show_modal||
			methods[index].callback==wm_on_hide_modal||
			methods[index].callback==wm_on_lock_surface||
			methods[index].callback==wm_on_arm_kiosk||
			methods[index].callback==wm_on_enter_kiosk||
			methods[index].callback==wm_on_exit_kiosk||
			methods[index].callback==wm_on_authorize_shell||
			methods[index].callback==wm_on_authorize_touchpad||
			methods[index].callback==wm_on_attach_shell;
		gid_t method_gid=input?WINDOW_GUI_CLIENT_GID:
				screenshot?ADB_SHELL_GID:methods[index].shell?WINDOW_GUI_CLIENT_GID:
			grouped?WINDOW_GUI_CLIENT_GID:gid;
		int method,saved;
		if(ipcbus_set_mode(state->bus,input?0555:screenshot?0550:methods[index].shell?0555:
			grouped?0510:0500)<0)return -1;
		bindings[index]=(wm_bus_method){
			.state=state,
			.callback=methods[index].callback,
			.shell=methods[index].shell,
			.fields=methods[index].fields,
		};
		method=ipcbus_create_method_ex(
			state->bus,state->bus_path,methods[index].name,show?IPCBUS_REG_CANCEL:0,wm_bus_dispatch,&bindings[index]
		);
		saved=errno;
		errno=saved;
		if(method<0)return -1;
		if(method_gid!=gid&&ipcbus_chown(method,(uid_t)-1,method_gid)<0)return -1;
		if(show&&ipcbus_method_on_cancel(method,wm_bus_cancel)<0)return -1;
	}
	if((state->prefs_watch=shell_prefs_watch(state->bus,wm_prefs_saved,state))<0){
		aux_log(AUX_LOG_WARN,"window-manager","watch prefs: %s",strerror(errno));
		wm_prefs_retry_later(state);
	}
	return 0;
}

/*
 * Tell every subscriber what changed this step, in one event. The kernel
 * queues it for each; one that falls behind hears LOST and looks at
 * everything again, so the manager never waits on a slow reader.
 */
static void wm_bus_notify(wm_state*state){
	ipcbus_writer writer;
	uint32_t top,bottom;
	gui_safe_insets safe_area={
		.left=state->safe_left,.top=state->safe_top,
		.right=state->safe_right,.bottom=state->safe_bottom,
	};
	wm_bus_ime_update(state);
	if(state->activity_property>=0&&
		(state->activity_shown_ms!=state->last_activity_ms||
		 state->activity_shown_events!=state->activity_events)){
		wm_bus_activity(&writer,state);
		if(ipcbus_property_set_writer(state->activity_property,&writer)==0)
			state->activity_shown_ms=state->last_activity_ms,
			state->activity_shown_events=state->activity_events;
		ipcbus_writer_fini(&writer);
	}
	if(state->navigation_property>=0&&
		state->navigation_shown_revision!=state->navigation_revision){
		wm_bus_navigation(&writer,state);
		if(ipcbus_property_set_writer(state->navigation_property,&writer)==0)
			state->navigation_shown_revision=state->navigation_revision;
		ipcbus_writer_fini(&writer);
	}
	wm_fold_publish(state);
	wm_state_workarea(state,&top,&bottom);
	if((state->changes&(WM_CHANGE_WINDOWS|WM_CHANGE_IME|WM_CHANGE_PREFS))||
		top!=state->workarea_shown_top||bottom!=state->workarea_shown_bottom)
		state->scene_dirty=true;
	if(state->workarea_property>=0&&(top!=state->workarea_shown_top||bottom!=state->workarea_shown_bottom)){
		wm_bus_workarea(&writer,top,bottom);
		if(ipcbus_property_set_writer(state->workarea_property,&writer)==0)
			state->workarea_shown_top=top,state->workarea_shown_bottom=bottom;
		ipcbus_writer_fini(&writer);
	}
	if(state->safe_area_property>=0&&
		(state->safe_area_shown.left!=safe_area.left||
		 state->safe_area_shown.top!=safe_area.top||
		 state->safe_area_shown.right!=safe_area.right||
		 state->safe_area_shown.bottom!=safe_area.bottom)){
		wm_bus_safe_area(&writer,&safe_area);
		if(ipcbus_property_set_writer(state->safe_area_property,&writer)==0)
			state->safe_area_shown=safe_area,state->changes|=WM_CHANGE_SAFEAREA;
		ipcbus_writer_fini(&writer);
	}
	(void)wm_scene_publish(state);
	if(!state->changes||state->changed_channel<0)return;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	wm_bus_int(&writer,"epoch",(int64_t)state->scene_epoch);
	wm_bus_int(&writer,"rev",(int64_t)state->scene_rev);
	wm_bus_int(&writer,"changes",state->changes);
	ipcbus_write_map_end(&writer);
	if(!writer.error&&ipcbus_send_channel_writer(state->changed_channel,&writer)==0)state->changes=0;
	ipcbus_writer_fini(&writer);
}

/*
 * Flat vector pointer: a dark arrow with a light outline, rasterised for the
 * ui dpi so it stays sharp at any density. The tip sits at the top left.
 */
#define WM_CURSOR_BASE_HEIGHT 22U
#define WM_CURSOR_TITLE "Pointer Cursor"

static const char wm_cursor_svg[]=
	"<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"20\" height=\"30\" viewBox=\"0 0 20 30\">"
	"<path d=\"M1.5 1.5V24.2L7.4 18.7L11.3 27.6L15.2 25.9L11.3 17.2H19Z\" "
	"fill=\"#1f2328\" stroke=\"#ffffff\" stroke-width=\"1.6\" stroke-linejoin=\"round\"/>"
	"</svg>";

/* The arrow tip at (1.5,1.5) of the 20-unit-wide view box is the hotspot. */
#define WM_CURSOR_HOTSPOT_TENTHS 15U
#define WM_CURSOR_VIEW_TENTHS 200U

static gui_image wm_cursor_image;
static lv_image_dsc_t wm_cursor_dsc;
static int64_t wm_cursor_hotspot;
static bool wm_cursor_bitmap_ready;
/* The density of the pointer on screen. */
static uint32_t wm_cursor_dpi;

static int wm_cursor_prepare_bitmap(void){
	if(wm_cursor_bitmap_ready)return 0;
	if(gui_image_decode(
		wm_cursor_svg,sizeof(wm_cursor_svg)-1U,"svg",shell_prefs_px(WM_CURSOR_BASE_HEIGHT),
		&wm_cursor_image
	)<0)return -1;
	wm_cursor_dsc.header.magic=LV_IMAGE_HEADER_MAGIC;
	wm_cursor_dsc.header.cf=LV_COLOR_FORMAT_ARGB8888;
	wm_cursor_dsc.header.flags=0;
	wm_cursor_dsc.header.w=wm_cursor_image.width;
	wm_cursor_dsc.header.h=wm_cursor_image.height;
	wm_cursor_dsc.header.stride=(uint32_t)wm_cursor_image.stride;
	wm_cursor_dsc.header.reserved_2=0;
	wm_cursor_dsc.data_size=(uint32_t)wm_cursor_image.size;
	wm_cursor_dsc.data=(const uint8_t*)wm_cursor_image.pixels;
	wm_cursor_hotspot=(int64_t)((wm_cursor_image.width*WM_CURSOR_HOTSPOT_TENTHS+
		WM_CURSOR_VIEW_TENTHS/2U)/WM_CURSOR_VIEW_TENTHS);
	wm_cursor_bitmap_ready=true;
	return 0;
}

static int wm_cursor_open(wm_state*state){
	struct aux_lv_window_create options;
	lv_obj_t*screen,*image;
	int64_t x=0,y=0;
	if(!state||state->cursor_window)return 0;
	if(wm_cursor_prepare_bitmap()<0)return -1;
	if(state->output_width>wm_cursor_dsc.header.w)
		x=(int64_t)((state->output_width-wm_cursor_dsc.header.w)/2U);
	if(state->output_height>wm_cursor_dsc.header.h)
		y=(int64_t)((state->output_height-wm_cursor_dsc.header.h)/2U);
	options=(struct aux_lv_window_create){
		.output=state->output,
		.x=x,
		.y=y,
		.width=wm_cursor_dsc.header.w,
		.height=wm_cursor_dsc.header.h,
		.dpi=state->prefs.dpi,
		.title=WM_CURSOR_TITLE,
		.decorated=false,
		.disable_keypad=true,
		.disable_cursor=true,
		.no_input=true,
	};
	state->cursor_window=aux_lv_window_create(&options);
	if(!state->cursor_window)return -1;
	state->cursor_id=aux_lv_window_id(state->cursor_window);
	if(gui_window_client_manager_set_cursor(&state->manager,state->cursor_id,true,++state->cookie)<0){
		aux_lv_window_destroy(state->cursor_window);
		state->cursor_window=NULL;state->cursor_id=0;return -1;
	}
	screen=(lv_obj_t*)aux_lv_window_screen(state->cursor_window);
	if(!screen){
		aux_lv_window_destroy(state->cursor_window);
		state->cursor_window=NULL;
		state->cursor_id=0;
		errno=EINVAL;
		return -1;
	}
	lv_obj_set_style_bg_opa(screen,LV_OPA_TRANSP,0);
	lv_obj_set_style_bg_color(screen,lv_color_hex(0x000000),0);
	lv_obj_set_style_border_width(screen,0,0);
	lv_obj_set_style_pad_all(screen,0,0);
	image=lv_image_create(screen);
	state->cursor_image=image;
	lv_image_set_src(image,&wm_cursor_dsc);
	lv_obj_align(image,LV_ALIGN_TOP_LEFT,0,0);
	{
		lv_display_t*display=lv_obj_get_display(screen);
		lv_timer_t*timer=display?lv_display_get_refr_timer(display):NULL;
		if(timer){
			lv_timer_resume(timer);
			lv_refr_now(display);
			lv_display_delete_refr_timer(display);
		}
	}
	(void)aux_lv_window_present_full(state->cursor_window);
	if(wm_manager_set_visible(state,state->cursor_id,false)<0)return -1;
	wm_cursor_dpi=state->prefs.dpi;
	state->cursor_shown=false;
	state->cursor_ready=true;
	state->cursor_x=x;
	state->cursor_y=y;
	if(wm_restack_cursor(state)<0)return -1;
	if(!state->cursor_restack_pending)
		state->cursor_restack_ms=wm_now_ms();
	return 0;
}

static void wm_cursor_close(wm_state*state){
	if(!state||!state->cursor_window)return;
	aux_lv_window_destroy(state->cursor_window);
	state->cursor_window=NULL;
	state->cursor_image=NULL;
	state->cursor_id=0;
	state->cursor_ready=false;
	state->cursor_restack_pending=false;
}

static void wm_frame_clear_chrome(wm_frame*frame){
	frame->title_bar=NULL;
	frame->title_cap=NULL;
	frame->title_body=NULL;
	frame->title_label=NULL;
	frame->minimize_btn=NULL;
	frame->maximize_btn=NULL;
	frame->maximize_label=NULL;
	frame->maximize_back=NULL;
	frame->app_icon=NULL;
	frame->close_btn=NULL;
}

static int wm_frame_refresh_dpi(wm_state*state,wm_frame*frame){
	gui_window_manager_window client;
	lv_obj_t*screen;
	if(!state||!frame||!frame->alive||!frame->window)return 0;
	frame->client_border_width=WM_BORDER_WIDTH;
	if(wm_manager_set_border(
		state,frame->client_id,frame->client_border_width,
		wm_frame_border_argb(frame)
	)<0)return 0;
	if(gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,frame->client_id,0,&client
	)<0)return 0;
	if(wm_sync_client_into_frame(state,frame,&client)<0)return 0;
	if(!frame->maximized&&frame->snap==WM_FRAME_SNAP_NONE)
		wm_frame_capture_normal(frame);
	aux_lv_window_set_dpi(frame->window,state->prefs.dpi);
	if(!(screen=(lv_obj_t*)aux_lv_window_screen(frame->window)))return -1;
	/* The next layout pass must not see children that no longer exist. */
	wm_frame_clear_chrome(frame);
	lv_obj_clean(screen);
	return wm_build_chrome(state,frame);
}

/* A window that only got part of the way does not count as open on another try. */
static int wm_cursor_reopen(wm_state*state){
	wm_cursor_close(state);
	return wm_cursor_open(state);
}

/*
 * The cursor window draws once and has no refresh timer afterwards, so a new
 * density takes a new window. The old one goes only once the new one is up: a
 * pointer of the wrong size is better than none.
 */
static int wm_cursor_refresh_dpi(wm_state*state){
	aux_lv_window*window=state->cursor_window;
	lv_obj_t*object=state->cursor_image;
	uint32_t id=state->cursor_id;
	bool shown=state->cursor_shown,ready=state->cursor_ready;
	int64_t x=state->cursor_x,y=state->cursor_y,hotspot=wm_cursor_hotspot;
	gui_image image=wm_cursor_image;
	lv_image_dsc_t dsc=wm_cursor_dsc;
	int saved;
	if(!window||wm_cursor_dpi==state->prefs.dpi)return 0;
	state->cursor_window=NULL;
	wm_cursor_bitmap_ready=false;
	if(!wm_state_wait_busy(state,wm_cursor_reopen)){
		aux_lv_window_destroy(window);
		gui_image_put(&image);
		return 0;
	}
	saved=errno;
	wm_cursor_close(state);
	if(wm_cursor_bitmap_ready)gui_image_put(&wm_cursor_image);
	wm_cursor_image=image,wm_cursor_dsc=dsc,wm_cursor_hotspot=hotspot;
	wm_cursor_bitmap_ready=true;
	state->cursor_window=window,state->cursor_image=object,state->cursor_id=id;
	state->cursor_shown=shown,state->cursor_ready=ready;
	state->cursor_x=x,state->cursor_y=y;
	errno=saved;
	return -1;
}

static int wm_apply_dpi(wm_state*state){
	int result=0;
	if(!state)return -1;
	for(size_t index=0;index<state->frame_count;index++){
		wm_frame*frame=state->frames[index];
		if(!frame)continue;
		if(wm_frame_refresh_dpi(state,frame)<0){
			wm_destroy_frame(state,frame);
			result=-1;
		}
	}
	if(state->resize_preview_window)
		aux_lv_window_set_dpi(state->resize_preview_window,state->prefs.dpi);
	if(wm_cursor_refresh_dpi(state)<0)result=-1;
	return result;
}

uint64_t wm_now_ms(void){
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return 0;
	return (uint64_t)now.tv_sec*1000U+(uint64_t)(now.tv_nsec/1000000L);
}

void wm_sleep_ms(int milliseconds){
	struct timespec pause;
	if(milliseconds<=0)return;
	pause.tv_sec=milliseconds/1000;
	pause.tv_nsec=(long)(milliseconds%1000)*1000000L;
	(void)nanosleep(&pause,NULL);
}

static void wm_cursor_move(wm_state*state,int64_t x,int64_t y){
	int64_t max_x,max_y;
	if(!state||!state->cursor_window||!state->cursor_id)return;
	max_x=(int64_t)state->output_width>0?(int64_t)state->output_width-1:0;
	max_y=(int64_t)state->output_height>0?(int64_t)state->output_height-1:0;
	if(x<0)x=0;
	else if(x>max_x)x=max_x;
	if(y<0)y=0;
	else if(y>max_y)y=max_y;
	if(state->cursor_ready&&state->cursor_x==x&&state->cursor_y==y)return;
	if(gui_window_client_manager_move(
		&state->manager,state->cursor_id,x-wm_cursor_hotspot,y-wm_cursor_hotspot,++state->cookie
	)<0)return;
	state->cursor_x=x;
	state->cursor_y=y;
	state->cursor_ready=true;
}

static void wm_cursor_sync(wm_state*state){
	gui_window_manager_status status;
	bool shown;
	if(!state||!state->cursor_window||!state->cursor_id)return;
	if(state->cursor_restack_pending&&wm_restack_cursor(state)==0&&
		!state->cursor_restack_pending)
		state->cursor_restack_ms=wm_now_ms();
	if(gui_window_client_manager_status(&state->manager,&status)<0)return;
	if(!(status.flags&WINDOW_MANAGER_POINTER))return;
	/* A pointer a density change could not redraw is tried again when it moves. */
	if(wm_cursor_dpi!=state->prefs.dpi&&
		(status.pointer_x!=state->cursor_x||status.pointer_y!=state->cursor_y))
		(void)wm_cursor_refresh_dpi(state);
	wm_cursor_move(state,status.pointer_x,status.pointer_y);
	shown=(status.flags&WINDOW_MANAGER_POINTER_VISIBLE)!=0;
	if(shown!=state->cursor_shown&&wm_manager_set_visible(state,state->cursor_id,shown)==0)
		state->cursor_shown=shown;
}

int wm_state_wait_output_event(
	wm_state*state,uint32_t mask,uint64_t serial,uint64_t deadline
){
	if(!state||!mask){errno=EINVAL;return -1;}
	for(;;){
		if(state->output_event_serial!=serial&&(state->output_events&mask)){
			state->output_events&=~mask;
			return 0;
		}
		if(state->output_event_serial!=serial)
			serial=state->output_event_serial;
		uint64_t now=wm_now_ms();
		if(now>=deadline){errno=ETIMEDOUT;return -1;}
		if(state->bus<0){errno=ENOTCONN;return -1;}
		if(ipcbus_poll(state->bus,(int)(deadline-now))<0&&errno!=EINTR)return -1;
	}
}

/*
 * By when one wait for an output event is over: its own timeout, and never
 * after the end of the open budget, which whoever holds clients back for the
 * manager counts on.
 */
static uint64_t wm_output_wait_deadline(const wm_state*state){
	uint64_t deadline=wm_now_ms()+WM_OUTPUT_EVENT_TIMEOUT_MS;
	if(state->open_deadline&&deadline>state->open_deadline)
		deadline=state->open_deadline;
	return deadline;
}

int wm_state_wait_busy(wm_state*state,int(*operation)(wm_state*)){
	uint32_t mask=WM_OUTPUT_COMMIT_DONE|WM_OUTPUT_FIRMWARE_RETIRED;
	uint64_t serial;
	int r;
	if(!state||!operation){errno=EINVAL;return -1;}
	state->output_events&=~mask;
	/*
	 * A client committing at the same time keeps the compositor busy for
	 * one event at a time; each retires the EBUSY it caused, so the
	 * operation goes again after every one until none comes in time.
	 */
	for(unsigned round=0;;round++){
		serial=state->output_event_serial;
		r=operation(state);
		if(!r||errno!=EBUSY||round>=WM_OUTPUT_BUSY_ROUNDS)return r;
		if(wm_state_wait_output_event(
			state,mask,serial,wm_output_wait_deadline(state)
		)<0)return -1;
	}
}

int wm_claim_output(wm_state*state){
	gui_window_manager_status manager;
	uint64_t serial;
	int r;
	if(!state){errno=EINVAL;return -1;}
	state->output_events&=~WM_OUTPUT_CLAIM_RELEASED;
	for(unsigned round=0;;round++){
		serial=state->output_event_serial;
		r=gui_window_client_manager_claim(&state->manager,&manager);
		if(!r){
			state->manager_generation=manager.generation;
			state->keyboards=manager.keyboards;
			state->locked=state->output_locked=(manager.flags&WINDOW_MANAGER_LOCKED)!=0;
			return 0;
		}
		if(errno!=EBUSY||round>=WM_OUTPUT_BUSY_ROUNDS)return -1;
		if(wm_state_wait_output_event(
			state,WM_OUTPUT_CLAIM_RELEASED,serial,wm_output_wait_deadline(state)
		)<0)return -1;
	}
}

/*
 * Says on the bus that the manager holds its output: published once the claim
 * is made and the policy applied, at BUS_PATH/ready. Units that must not
 * touch the display before then wait for this object.
 */
int wm_state_publish_ready(wm_state*state){
	char path[WM_BUS_PATH_MAX+16];
	ipcbus_value*value;
	int r;
	/* A manager without a bus has nothing to say and nobody to say it to. */
	if(!state){errno=EINVAL;return -1;}
	if(state->bus<0)return 0;
	if(snprintf(path,sizeof(path),"%s/" WM_READY_NAME,state->bus_path)>=(int)sizeof(path)){
		errno=ENAMETOOLONG;
		return -1;
	}
	if(!(value=ipcbus_value_bool(true))){errno=ENOMEM;return -1;}
	/* Read by its owner's account alone, as the manager's other properties are. */
	if(ipcbus_set_mode(state->bus,0400)<0){
		ipcbus_value_free(value);
		return -1;
	}
	r=ipcbus_create_property(state->bus,path,"State",IPCBUS_PROP_READONLY,value,
		NULL,NULL);
	ipcbus_value_free(value);
	return r<0?-1:0;
}

int wm_state_open(
	wm_state*state,unsigned output,const char*bus_path,bool once,const shell_prefs_mode*mode
){
	gui_window_caps caps;
	int saved,length;
	if(!state||output>WINDOW_OUTPUT_INDEX_MAX){errno=EINVAL;return -1;}
	memset(state,0,sizeof(*state));
	if(mode)state->mode_set=true,state->output_mode=*mode;
	if(!(state->gesture_extra=calloc(1,sizeof(*state->gesture_extra))))return -1;
	state->navigation_property=-1;
	state->navigation_epoch=((uint64_t)(uintptr_t)state^wm_now_ms());
	if(!state->navigation_epoch)state->navigation_epoch=1;
	state->output=output;
	state->once=once;
	state->bus=state->changed_channel=state->handheld_lifecycle_channel=
		state->workarea_property=state->activity_property=state->ime_property=-1;
	state->safe_area_property=state->fold_property=-1;
	state->trust.supervisor_fd=state->trust.shell_fd=state->trust.touchpad_fd=-1;
	state->output_event_subscription=-1;
	length=snprintf(state->bus_path,sizeof(state->bus_path),WM_BUS_PREFIX "%u",output);
	if(length<0||(size_t)length>=sizeof(state->bus_path)){errno=ENAMETOOLONG;return -1;}
	if(bus_path&&bus_path[0]&&strcmp(bus_path,state->bus_path)){errno=EINVAL;return -1;}
	state->open_deadline=wm_now_ms()+WM_OPEN_BUDGET_MS;
	state->open_step="init";
	if(aux_lv_init()<0)return -1;
	gui_window_client_init(&state->manager);
	state->open_step="open output";
	if(gui_window_client_open(&state->manager,output)<0)goto fail;
	state->open_step="read output";
	if(gui_window_client_get_caps(&state->manager,&caps)<0)goto fail;
	if(!(caps.features&WINDOW_FEATURE_MANAGER)){errno=ENOTSUP;goto fail;}
	state->output_width=caps.width;
	state->output_height=caps.height;
	state->rotation=caps.rotation;
	state->output_features=caps.features;
	(void)gui_form_factor_display_info(&state->display_info,&caps);
	state->output_generation=caps.output_generation;
	state->output_check_pending=true;
	if(gui_window_caps_dpi(&caps,&state->output_dpi)<0)state->output_dpi=0;
	state->output_width_mm=caps.width_mm;
	state->output_height_mm=caps.height_mm;
	state->last_activity_ms=wm_now_ms();
	shell_prefs_init(&state->prefs);
	(void)shell_prefs_load(&state->prefs,NULL);
	state->configured_dpi=state->prefs.dpi;
	state->prefs.dpi=shell_prefs_resolve_dpi(state->configured_dpi,state->output_dpi);
	wm_state_apply_layout(state);
	state->open_step="gesture policy";
	if(wm_gesture_apply_config(state)<0)goto fail;
	wm_trust_init(state);
	state->open_step="bus";
	if(wm_bus_open(state)<0)goto fail;
	state->open_step="claim output";
	if(wm_claim_output(state)<0)goto fail;
	state->open_step="gesture regions";
	if(wm_gesture_apply_regions(state)<0)goto fail;
	state->open_step="scene sync";
	if(wm_state_wait_busy(state,wm_sync_all)<0&&errno!=EAGAIN)goto fail;
	wm_focus_restore(state);
	wm_handheld_pause_recover(state);
	state->open_step="resize preview";
	if(wm_state_wait_busy(state,wm_resize_preview_open)<0)goto fail;
	state->open_step="cursor";
	if(wm_state_wait_busy(state,wm_cursor_open)<0)goto fail;
	state->open_step=NULL;
	state->open_deadline=0;
	state->running=true;
	state->activity_pending=true;
	return 0;
fail:
	saved=errno;
	wm_state_close(state);
	errno=saved;
	return -1;
}

void wm_state_close(wm_state*state){
	if(!state)return;
	for(size_t index=0;index<WM_TOUCHPAD_GRAB_MAX;index++)wm_touchpad_forget(&state->touchpad_grabs[index]);
	free(state->kiosk_hidden);
	wm_kiosk_cover_close(state);
	state->kiosk_hidden=NULL;
	state->kiosk_hidden_count=0;
	state->kiosk_hidden_capacity=0;
	wm_gesture_abort(state);
	wm_handheld_pause_release_all(state);
	for(size_t index=0;index<state->show_count;index++)
		(void)ipcbus_reply(state->shows[index].call,-ECANCELED,NULL);
	state->show_count=0;
	wm_cursor_close(state);
	wm_resize_preview_close(state);
	for(size_t index=0;index<state->frame_count;index++)
		if(state->frames[index])wm_destroy_frame(state,state->frames[index]);
	for(size_t index=0;index<WM_MIGRATION_CLIENT_MAX;index++)
		wm_migration_client_release(state,index,true);
	free(state->frames);
	free(state->gesture);
	state->gesture=NULL;
	free(state->gesture_extra);
	state->gesture_extra=NULL;
	state->frames=NULL;
	state->frame_capacity=0;
	state->frame_count=0;
	wm_configuration_clear(state);
	wm_trust_fini(state);
	if(state->bus>=0)(void)ipcbus_destroy(state->bus);
	free(state->bus_methods);
	free(state->scene);
	state->bus=state->changed_channel=state->workarea_property=state->activity_property=
		state->ime_property=-1;
	state->safe_area_property=state->fold_property=-1;
	state->navigation_property=-1;
	state->output_event_subscription=-1;
	if(state->manager.manager_claimed)(void)gui_window_client_manager_release(&state->manager);
	(void)gui_window_client_close(&state->manager);
	state->running=false;
}

int wm_state_poll_timeout(const wm_state*state,int timeout_ms){
	int limit=timeout_ms;
	if(!state)return timeout_ms;
	if(state->show_count)return 0;
	if((state->activity_pending||state->frames_stale)&&(limit<0||limit>16))limit=16;
	if(state->cursor_restack_pending||state->launcher_restack_pending)
		if(limit<0||limit>16)limit=16;
	for(size_t index=0;index<state->frame_count;index++){
		const wm_frame*frame=state->frames[index];
		if(frame&&frame->alive&&frame->window&&frame->chrome_pending&&
			(limit<0||limit>16))limit=16;
		if(frame&&frame->alive&&!state->locked&&!state->modal_id&&frame->visible&&frame->activate_on_show&&
			(limit<0||limit>16))limit=16;
	}
	if(state->output_check_pending||(state->gesture_extra&&state->gesture_extra->back_waiting)){
		uint64_t now=wm_now_ms();
		uint64_t due=state->output_check_pending?state->output_check_ms:UINT64_MAX;
		uint64_t delay;
		if(state->gesture_extra&&state->gesture_extra->back_waiting&&
			state->gesture_extra->back_wait_deadline_ms<due)
			due=state->gesture_extra->back_wait_deadline_ms;
		delay=due>now?due-now:0;
		if(delay>INT_MAX)delay=INT_MAX;
		if(limit<0||delay<(uint64_t)limit)limit=(int)delay;
	}
	if(state->resize_preview_pending_present){
		uint64_t now=wm_now_ms();
		int retry_due=state->resize_preview_retry_ms>now?
			(int)(state->resize_preview_retry_ms-now):0;
		if(limit<0||retry_due<limit)limit=retry_due;
	}
	if(state->hinge_pending_deadline_ms){
		uint64_t now=wm_now_ms();
		int hinge_due=state->hinge_pending_deadline_ms>now?
			(int)(state->hinge_pending_deadline_ms-now):0;
		if(limit<0||hinge_due<limit)limit=hinge_due;
	}
	if(state->prefs_retry_ms){
		uint64_t now=wm_now_ms();
		int prefs_due=state->prefs_retry_ms>now?
			(int)(state->prefs_retry_ms-now):0;
		if(limit<0||prefs_due<limit)limit=prefs_due;
	}
	if(state->transition.active){
		uint64_t now=wm_now_ms();
		uint64_t due=state->transition.next_frame_ms>now?
			state->transition.next_frame_ms-now:0;
		if(due>16U)due=16U;
		if(limit<0||(int)due<limit)limit=(int)due;
	}
	return limit;
}

int wm_state_refresh_pending_output(wm_state*state){
	if(!state->output_check_pending||wm_now_ms()<state->output_check_ms)return 0;
	state->output_check_pending=false;
	if(wm_refresh_output(state)==0)return 0;
	if(errno==EAGAIN||errno==ESTALE){
		state->output_check_pending=true;
		state->output_check_ms=wm_now_ms()+16U;
	}else if(!wm_target_gone(errno))return -1;
	return 0;
}

int wm_state_step(wm_state*state,int timeout_ms){
	struct pollfd fds[2];
	nfds_t count=0;
	struct window_event event;
	int ready,result=0;
	uint64_t started;
	unsigned manager_events=0;
	struct window_event manager_event={0};
	bool configuration_refresh=false;
	bool touch_typing_before;
	bool pending;
	if(!state||!state->running){errno=EINVAL;return -1;}
	started=wm_now_ms();
	touch_typing_before=state->touch_typing;
	/* Every window's events come on the process's bus; the calls the manager serves, on its own. */
	fds[count++]=(struct pollfd){.fd=gui_window_client_poll_fd(&state->manager),.events=POLLIN};
	if(state->bus>=0)
		fds[count++]=(struct pollfd){.fd=state->bus,.events=POLLIN};
	/* Events dispatched already wait in their window's queue, where polling does not see them. */
	pending=state->hinge_dirty||gui_window_client_has_events(&state->manager);
	for(size_t index=0;index<state->frame_count&&!pending;index++){
		wm_frame*frame=state->frames[index];
		if(frame&&frame->alive&&frame->window&&
			gui_window_client_has_events(aux_lv_window_client(frame->window)))pending=true;
	}
	ready=poll(fds,count,pending?0:wm_state_poll_timeout(state,timeout_ms));
	if(ready<0)return -1;
	if(fds[0].fd>=0&&fds[0].revents&POLLIN&&gui_bus_dispatch()<0&&errno!=EINTR)return -1;
	wm_migration_clients_poll(state);
	if(state->bus>=0&&ipcbus_poll(state->bus,0)<0&&errno!=EINTR)return -1;
	wm_gesture_back_timeout(state);
	if(wm_state_refresh_pending_output(state)<0)return -1;
	wm_state_dispatch_hinge(state);
	wm_state_dispatch_prefs(state);
	/*
	 * Preserve readiness before manager events can destroy or replace a
	 * frame.  The frame object is only read again through the live array
	 * below, so a replacement never inherits the old window's readiness.
	 */
	for(size_t index=0;index<state->frame_count;index++){
		wm_frame*frame=state->frames[index];
		if(!frame)continue;
		frame->input_ready=frame->alive&&frame->window&&
			gui_window_client_has_events(aux_lv_window_client(frame->window));
	}
	{
		unsigned drained=0;
		while((result=gui_window_client_next_event(&state->manager,&event))>0){
			wm_state_note_activity(state,&event);
			/* What the display refuses for now, as behind a modal window, comes to nothing. */
			if(wm_handle_global_input(state,&event)<0&&!wm_target_gone(errno)&&errno!=EBUSY)return -1;
			if(event.type==WINDOW_EVENT_FRAME_OPPORTUNITY){
				if(state->transition.active&&!state->transition.waiting_first_frame)
					state->transition.next_frame_ms=0;
			}
			if(event.type==WINDOW_EVENT_KEYBOARDS_CHANGED){
				wm_set_keyboards(state,event.keyboards.count);
				configuration_refresh=true;
			}
			if(event.type==WINDOW_EVENT_INPUT_CAPABILITIES_CHANGED){
				wm_state_note_output_event(state,&event);
			}
			if(event.type==WINDOW_EVENT_MANAGER_ADDED||
				event.type==WINDOW_EVENT_MANAGER_REMOVED||
				event.type==WINDOW_EVENT_MANAGER_CHANGED){
				if((state->cursor_id&&event.window_id==state->cursor_id)||
					(state->resize_preview_id&&event.window_id==state->resize_preview_id)){
					if(wm_handle_manager_event(state,&event)<0)return -1;
				}else if(event.type==WINDOW_EVENT_MANAGER_CHANGED&&
					state->transition.active&&
					((event.window_id==state->transition.target.id&&event.cookie&&
					  state->transition.first_cookie&&
					  event.cookie>=state->transition.first_cookie&&
					  event.cookie<=state->transition.last_move_cookie)||
					 (state->fps_overlay_id&&event.window_id==state->fps_overlay_id))){
					if(event.manager.generation)
						state->manager_generation=event.manager.generation;
				}else{
					if(state->transition.active&&state->transition.waiting_first_frame&&
						event.window_id==state->transition.target.id)
						state->transition.next_frame_ms=0;
					if(!manager_events)manager_event=event;
					manager_events++;
				}
			}
			if(++drained>=256U)break;
		}
	}
	if(result<0&&errno!=EAGAIN)return -1;
	wm_transition_step(state);
	if(manager_events){
		wm_trust_check_shell(state);
		state->changes|=WM_CHANGE_WINDOWS;
	}
	if(manager_events){
		result=manager_events==1?wm_handle_manager_event(state,&manager_event):wm_sync_all(state);
		/* A pinned target can disappear while applying a snapshot. Start over with live windows. */
		if(result<0&&wm_target_gone(errno))result=wm_sync_all(state);
		if(result<0){
			if(errno!=EAGAIN&&!wm_target_gone(errno))return -1;
			state->manager_generation=0;
		}
	}
	if(touch_typing_before!=state->touch_typing)configuration_refresh=true;
	if(configuration_refresh&&manager_events<=1&&
		wm_sync_all(state)<0&&errno!=EAGAIN)return -1;
	/* Include calls that arrived while window events were being handled. */
	if(state->bus>=0&&ipcbus_poll(state->bus,0)<0&&errno!=EINTR)return -1;
	/* One show between RPC polls keeps queued readers ahead of the next redraw. */
	wm_show_next(state);
	if(state->bus>=0&&ipcbus_poll(state->bus,0)<0&&errno!=EINTR)return -1;
	wm_transition_step(state);
	wm_retry_frame_activations(state);
	if(state->launcher_restack_pending)(void)wm_restack_launcher(state);
	wm_cursor_sync(state);
	if(state->bus>=0&&ipcbus_poll(state->bus,0)<0&&errno!=EINTR)return -1;
	wm_raise_if_focus_changed(state);
	if(state->frames_stale){
		state->frames_stale=false;
		if(wm_sync_all(state)<0){
			if(errno!=EAGAIN&&!wm_target_gone(errno))return -1;
			state->frames_stale=true;
		}
	}
	/* Tried again with the next sync. */
	if(state->frames_unstacked&&wm_stack_frames(state)<0)state->frames_stale=true;
	if(state->activity_pending||(state->changes&WM_CHANGE_WINDOWS)){
		if(state->transition.active&&!state->transition.waiting_first_frame)
			state->activity_pending=true;
		else
			state->activity_pending=wm_sync_activity(state)<0;
	}
	if(state->bus>=0&&ipcbus_poll(state->bus,0)<0&&errno!=EINTR)return -1;
	if(state->cursor_window)(void)aux_lv_window_dispatch(state->cursor_window);
	if(state->resize_preview_window)
		(void)aux_lv_window_dispatch(state->resize_preview_window);
	if(state->resize_preview_pending_present&&wm_resize_preview_retry(state)<0&&errno!=EAGAIN)
		return -1;
	for(size_t index=0;index<state->frame_count;index++){
		/* Callbacks may replace frames; acquire the live pointer afterwards. */
		if(state->bus>=0&&ipcbus_poll(state->bus,0)<0&&errno!=EINTR)return -1;
		wm_frame*frame=state->frames[index];
		if(!frame||!frame->alive||!frame->window)continue;
		if(frame->input_ready)(void)aux_lv_window_dispatch_input(frame->window);
		if(frame->chrome_pending)(void)wm_flush_frame_chrome(frame);
	}
	if(state->bus>=0&&ipcbus_poll(state->bus,0)<0&&errno!=EINTR)return -1;
	wm_bus_notify(state);
	if(timeout_ms!=0&&!state->transition.active){
		uint64_t elapsed=wm_now_ms()-started;
		if(elapsed<8U)wm_sleep_ms((int)(8U-elapsed));
	}
	if(state->once)state->running=false;
	return 0;
}
