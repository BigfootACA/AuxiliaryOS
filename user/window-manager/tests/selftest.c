/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../wm-private.h"
#include"../kiosk-policy.h"
#include"../../atomic-write.h"
#include<adb/service.h>
#include<gui/wm-client.h>
#include<gui/lvgl-fonts.h>
#include"../../gui/tests/window-fake.h"
#include<errno.h>
#include<getopt.h>
#include<fcntl.h>
#include<limits.h>
#include<poll.h>
#include<linux/input-event-codes.h>
#include<linux/posix_acl_xattr.h>
#include<signal.h>
#include<sys/capability.h>
#include<sys/prctl.h>
#include<sys/pidfd.h>
#include<sys/wait.h>
#include<gui/bus.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/stat.h>
#include<pthread.h>

#ifndef WINDOW_GESTURE_EDGE_TOP
#define WINDOW_GESTURE_EDGE_TOP 3U
#define WINDOW_GESTURE_EDGE_BOTTOM 4U
#endif

#ifndef WM_NAVIGATION_EDGE_API
extern void wm_navigation_publish_edge(
	wm_state*,uint32_t,uint32_t,uint32_t
)__attribute__((weak));
#endif

#define WM_TEST_ACTION_CAPACITY 128U

#ifndef WM_HANDHELD_PAUSE_STORE_MAGIC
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
#endif

extern void wm_handheld_pause_recover(wm_state*state);

typedef struct wm_action_mock wm_action_mock;
typedef struct wm_action_record wm_action_record;
typedef struct wm_back_record wm_back_record;
typedef struct wm_snapshot_record wm_snapshot_record;

/* The manager's actions, numbered for the checks to compare. */
enum wm_test_action{
	WM_TEST_NONE,
	WM_TEST_ACTIVATE,
	WM_TEST_MOVE,
	WM_TEST_RESIZE,
	WM_TEST_SET_DESKTOP,
	WM_TEST_RAISE,
	WM_TEST_LOWER,
	WM_TEST_SET_VISIBLE,
	WM_TEST_CLOSE,
	WM_TEST_INJECT_KEY,
	WM_TEST_SET_BORDER,
	WM_TEST_INJECT_INPUT,
	WM_TEST_SET_LOCKED,
	WM_TEST_SET_MODAL,
	WM_TEST_TOUCHPAD,
};

/* An action as the output received it: value is its flag, desktop, key or colour. */
struct wm_action_record{
	uint32_t action;
	uint32_t id;
	uint32_t value;
	int64_t x;
	int64_t y;
	uint32_t width;
	uint32_t height;
};

struct wm_snapshot_record{
	uint32_t id;
	uint32_t width;
	uint32_t height;
};

struct wm_back_record{
	uint32_t window;
	uint64_t gesture;
	uint64_t revision;
	uint32_t action;
};

/* What the output recorded; the tests clear it between steps, the output itself stays. */
struct wm_action_mock{
	wm_action_record actions[WM_TEST_ACTION_CAPACITY];
	wm_snapshot_record last_snapshot;
	gui_window_manager_window client;
	gui_window_manager_window frame;
	bool windows_valid;
	size_t count;
	uint32_t active_desktop;
	size_t fail_at;
	uint32_t transient_action;
	uint32_t transient_id;
	unsigned transient_failures;
	int transient_error;
	/* The birth of the window that has the client's id after the first refusal, and what was done to it. */
	uint64_t reused_birth;
	unsigned reused_actions;
	unsigned snapshot_count;
	int snapshot_error;
	wm_state *claim_state;
	unsigned claim_busy;
	unsigned claim_calls;
	wm_back_record backs[16];
	size_t back_count;
	unsigned resolve_calls;
	unsigned resolve_ealready_after;
	uint64_t expected_birth;
	uint64_t last_birth;
	window_fake*output;
	bool sync_window;
	gui_window_manager_window sync_info;
	gui_window_manager_window sync_windows[4];
	size_t sync_count;
	uint32_t stale_action_id;
	int stale_action_error;
};

static void wm_mock_state_init(wm_state*state,wm_action_mock*mock);
static void wm_test_put_int(ipcbus_writer*writer,const char*key,int64_t value);
static void wm_test_put_bool(ipcbus_writer*writer,const char*key,bool value);
static bool wm_mock_action(
	const wm_action_mock*mock,size_t index,uint32_t action,uint32_t id,
	uint32_t value
);

static unsigned failures;
/* The birth of the window the output is locked behind, as the kernel keeps it. */
static uint64_t wm_test_lock_birth;
static gui_window_manager_window wm_test_windows[4];
static uint32_t wm_test_window_count;
static uint32_t wm_test_focused_id;
static uint32_t wm_test_capabilities[4];
static bool wm_test_window_fixture;
/* What a TouchpadRoute asks for, and how many of the next ManagerTouchpad calls fail. */
static bool wm_test_ungrab;
static unsigned wm_test_touchpad_fails;
static bool wm_test_resolve_estale_end;
static window_gesture_exclusion wm_test_exclusions[2];
static size_t wm_test_exclusion_count;
static wm_gesture_rect wm_test_regions[4];
static size_t wm_test_region_count;
static int wm_test_regions_error;
static uint32_t wm_test_back_window;
/* A window that cannot be read, one reborn when asked for by id, and focus that will not move. */
static uint32_t wm_test_unreadable_id,wm_test_reborn_id;
static bool wm_test_focus_stays;
/* The scene's generation: moved on the Nth window read, showing more windows, or on every read. */
static int64_t wm_test_generation=7;
static unsigned wm_test_move_in,wm_test_move_adds;
static bool wm_test_restless;
static int wm_status_blocked;
static int wm_status_entered;

static struct window_event gesture_event(
	uint32_t type,uint64_t timestamp,int64_t x,int64_t y,uint32_t slot,
	uint32_t source
);

__attribute__((weak)) int wm_handheld_pause_group_for(
	pid_t owner_pid,pid_t shell_pid,pid_t*process_group
){
	(void)owner_pid;(void)shell_pid;(void)process_group;
	errno=ENOTSUP;
	return -1;
}

__attribute__((weak)) int wm_handheld_pause_intent_next(
	uint32_t intent,bool signal_done,uint32_t*next
){
	(void)intent;(void)signal_done;(void)next;
	errno=ENOTSUP;
	return -1;
}

__attribute__((weak)) bool wm_handheld_pause_recovery_keep(
	uint32_t intent,bool acknowledged,bool shell_live
){
	(void)intent;(void)acknowledged;(void)shell_live;
	return false;
}

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void check_named(bool condition,const char*message){
	check(condition,message);
	if(condition)printf("PASS: %s\n",message);
}

static unsigned wait_calls;
static unsigned wait_busy_count;
static unsigned wait_event_count;
static int wait_error;

static int wait_operation(wm_state*state){
	wait_calls++;
	if(wait_busy_count){
		wait_busy_count--;
		if(wait_event_count){
			wait_event_count--;
			struct window_event event={.type=WINDOW_EVENT_COMMIT_DONE};
			wm_state_note_output_event(state,&event);
		}
		errno=EBUSY;
		return -1;
	}
	if(wait_error){errno=wait_error;return -1;}
	return 0;
}

static void test_output_event_waits(void){
	static wm_state state={.bus=-1};
	struct window_event capabilities={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_INPUT_CAPABILITIES_CHANGED,
	};
	check(WINDOW_EVENT_INPUT_CAPABILITIES_CHANGED!=WINDOW_EVENT_COMMIT_DONE,
		"input capability notices use a distinct window event type");
	state.output_check_pending=false;
	state.output_check_ms=UINT64_MAX;
	wm_state_note_output_event(&state,&capabilities);
	check(state.output_check_pending&&state.output_check_ms==0,
		"an input capability notice schedules a production output refresh");
	wait_calls=0;
	wait_busy_count=1;
	wait_event_count=1;
	wait_error=0;
	check(wm_state_wait_busy(&state,wait_operation)==0&&wait_calls==2,
		"an EBUSY commit waits for the output commit event before running once more");
	wait_calls=0;
	wait_busy_count=3;
	wait_event_count=3;
	errno=0;
	check(wm_state_wait_busy(&state,wait_operation)==0&&wait_calls==4,
		"an EBUSY that outlasts one event waits for the next instead of giving up");
	wait_calls=0;
	wait_busy_count=WM_OUTPUT_BUSY_ROUNDS+2U;
	wait_event_count=WM_OUTPUT_BUSY_ROUNDS+2U;
	errno=0;
	check(wm_state_wait_busy(&state,wait_operation)<0&&errno==EBUSY&&
		wait_calls==WM_OUTPUT_BUSY_ROUNDS+1U,
		"an EBUSY that every event leaves in place is reported after the rounds are spent");
	wait_calls=0;
	wait_busy_count=1;
	wait_event_count=0;
	errno=0;
	check(wm_state_wait_busy(&state,wait_operation)<0&&errno==ENOTCONN&&
		wait_calls==1,
		"an EBUSY with no bus to hear its event on is not waited for");
	wait_calls=0;
	wait_busy_count=0;
	wait_error=EPERM;
	errno=0;
	check(wm_state_wait_busy(&state,wait_operation)<0&&errno==EPERM&&
		wait_calls==1,
		"a manager that does not own the output is not retried");
	errno=0;
	check(wm_state_wait_output_event(
		&state,1,state.output_event_serial,0
	)<0&&errno==ETIMEDOUT,
		"an output event that never arrives expires with an error");
	{
		/* The open budget ends a wait, whatever time its own timeout has left. */
		static wm_state limited;
		uint64_t began;
		memset(&limited,0,sizeof(limited));
		limited.bus=ipcbus_create();
		check(limited.bus>=0,"the open budget fixture has a bus to wait on");
		if(limited.bus>=0){
			wait_calls=0;
			wait_busy_count=WM_OUTPUT_BUSY_ROUNDS+2U;
			wait_event_count=0;
			wait_error=0;
			began=wm_now_ms();
			limited.open_deadline=began+150U;
			errno=0;
			check(wm_state_wait_busy(&limited,wait_operation)<0&&errno==ETIMEDOUT&&
				wait_calls==1&&wm_now_ms()-began<WM_OUTPUT_EVENT_TIMEOUT_MS,
				"the open budget cuts the wait for an output event short of its own timeout");
			ipcbus_destroy(limited.bus);
		}
	}
}

static bool ready_object_listed(int bus,const char*path){
	ipcbus_result result={0};
	bool listed;
	if(ipcbus_list(bus,path,&result)<0)return false;
	listed=result.status>=0&&ipcbus_view_count(result.value)>0;
	ipcbus_result_release(bus,&result);
	return listed;
}

static void test_ready_object(void){
	static wm_state state;
	int reader=ipcbus_create();
	memset(&state,0,sizeof(state));
	state.bus=ipcbus_create();
	snprintf(state.bus_path,sizeof(state.bus_path),"/desktop/wm/7");
	check(state.bus>=0&&reader>=0,"the ready object fixture has two buses");
	if(state.bus<0||reader<0)goto out;
	check(!ready_object_listed(reader,"/desktop/wm/7/ready"),
		"no ready object is listed before the manager has its output");
	check(wm_state_publish_ready(&state)==0,"the manager publishes its ready object");
	check(ready_object_listed(reader,"/desktop/wm/7/ready"),
		"a unit that waits for the ready object then finds it");
	check(!ready_object_listed(reader,"/desktop/wm/8/ready"),
		"the ready object of another output is not this one's");
	errno=0;
	check(wm_state_publish_ready(NULL)<0&&errno==EINVAL,
		"a ready object needs a manager to speak for");
	if(ipcbus_destroy(state.bus)==0)state.bus=-1;
	check(!ready_object_listed(reader,"/desktop/wm/7/ready"),
		"the ready object goes with the manager's bus");
	{
		/* Made by another process first: the manager must not run on without its own. */
		static wm_state taken;
		ipcbus_value*word=ipcbus_value_bool(true);
		memset(&taken,0,sizeof(taken));
		taken.bus=ipcbus_create();
		snprintf(taken.bus_path,sizeof(taken.bus_path),"/desktop/wm/9");
		check(word&&taken.bus>=0&&ipcbus_set_mode(reader,0400)==0&&
			ipcbus_create_property(reader,"/desktop/wm/9/ready","State",
			IPCBUS_PROP_READONLY,word,NULL,NULL)>=0,
			"another process makes a manager's ready object first");
		errno=0;
		check(wm_state_publish_ready(&taken)<0&&errno!=0,
			"a manager whose ready object is another's cannot publish its own");
		ipcbus_value_free(word);
		if(taken.bus>=0)ipcbus_destroy(taken.bus);
	}
out:
	if(reader>=0)ipcbus_destroy(reader);
	if(state.bus>=0)ipcbus_destroy(state.bus);
}

static void test_send_key_authorization(void){
	static wm_state state={
		.ime_visible=true,.ime_target=77,.ime_target_active=true,.ime_target_birth=770,
		.ime_focus_active=true,
		.ime_window_id=88,.ime_window_birth=880,.ime_window_role=WINDOW_ROLE_IME,
		.ime_owner_pid=9001,.ime_window_shown=true,
		.shell_window_id=99,.shell_window_birth=990,.shell_window_role=WINDOW_ROLE_SHELL,
		.shell_window_shown=true,.shell_owner_pid=9002
	};
	gui_window_manager_window target={
		.id=77,.birth=770,.owner_pid=1234,
		.flags=WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED
	};
	gui_window_manager_window other={
		.id=78,.birth=780,.owner_pid=1234,
		.flags=WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED
	};
	check(!wm_send_key_allowed(&state,&target,4321),
		"SendKey rejects a normal caller targeting another application");
	check(wm_send_key_allowed(&state,&target,9001),
		"the active IME owner may send only to the active IME target");
	check(!wm_send_key_allowed(&state,&other,9001),
		"the active IME owner cannot target a different window ID");
	check(!wm_send_key_allowed(&state,&target,0),
		"a missing caller identity cannot use the IME broker role");
	{
		gui_window_manager_window forged=target;
		strcpy(forged.title,"System IME");
		state.ime_window_role=WINDOW_ROLE_NONE;
		check(!wm_send_key_allowed(&state,&forged,9001),
			"a forged IME title cannot grant a broker role");
		state.ime_window_role=WINDOW_ROLE_IME;
	}
	state.ime_owner_pid=9002;
	check(!wm_send_key_allowed(&state,&target,9001),
		"another root process cannot use the IME broker role");
	check(wm_send_key_allowed(&state,&other,9002),
		"the desktop shell broker may send its navigation key to an app");
	state.ime_visible=false;
	check(!wm_send_key_allowed(&state,&target,9001),
		"hiding the IME revokes its broker injection authorization");
	state.ime_visible=true;
	state.ime_target_active=false;
	check(!wm_send_key_allowed(&state,&target,9001),
		"a target that lost its active field grant cannot receive background keys");
	state.ime_target_active=true;
	state.ime_focus_active=false;
	state.ime_owner_pid=9001;
	target.flags&=~WINDOW_STATE_FOCUSED;
	check(!wm_send_key_allowed(&state,&target,9001),
		"an IME broker cannot send after its surface loses keyboard focus");
	}

static void test_resize_preview_deferred_present(void){
	check_named(wm_resize_preview_present_deferred(EINPROGRESS)&&
		wm_resize_preview_present_deferred(EAGAIN)&&
		wm_resize_preview_present_deferred(EBUSY)&&
		!wm_resize_preview_present_deferred(ETIMEDOUT),
		"E-ink resize preview treats submitted, paced, and shared-output Present as deferred");
}

static void test_resize_preview_present_path(void){
	static window_fake output;
	struct aux_lv_window_create options={
		.width=64,.height=64,.title="Resize Preview",.no_input=true,
		.no_keyboard_focus=true,.start_hidden=true,.transparent=true,
		.eink_policy=true,.ops=&window_fake_ops,.ops_opaque=&output,
	};
	static wm_state state={.output_width=64,.output_height=64};
	wm_frame frame={0};
	wm_frame_geometry geometry={.x=4,.y=4,.width=16,.height=16},next={
		.x=8,.y=8,.width=20,.height=20,
	},again={.x=12,.y=12,.width=18,.height=18},latest={
		.x=16,.y=16,.width=22,.height=20,
	};
	gui_window_client*client;
	struct window_event event;
	aux_lv_window*window;
	int result;
	unsigned calls_before,retry_wait_calls;
	uint64_t retry_deadline;
	window_fake_fini(&output);
	window_fake_init(&output,64,64);
	output.caps.supported_formats|=WINDOW_FORMAT_BIT(WINDOW_FORMAT_BGRA8888);
	window=aux_lv_window_create(&options);
	check_named(window!=NULL,"resize preview creates its production E-ink window");
	if(!window){window_fake_fini(&output);return;}
	state.resize_preview_window=window;
	client=aux_lv_window_client(window);
	errno=0;
	result=wm_resize_preview_show(&state,&frame,&geometry);
	check_named(result==0&&state.resize_preview_visible&&output.presents==1,
		"resize preview accepts a submitted E-ink Present");
	window_fake_events(&output,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_COMMIT_DONE,
		.frame=output.info.frame,
	},1);
	(void)gui_window_client_next_event(client, &event);
	check_named(!client->eink_output->state.pending,
		"resize preview provider completion retires its request");
	output.fail_method="Present",output.fail_errno=EAGAIN;
	errno=0;
	result=wm_resize_preview_show(&state,&frame,&next);
	check_named(result==0,"resize preview accepts the paced Present result");
	check_named(state.resize_preview_visible,
		"resize preview remains visible after a paced Present");
	output.fail_method=NULL;
	calls_before=output.calls;
	retry_deadline=state.resize_preview_retry_ms;
	check_named(wm_resize_preview_show(&state,&frame,&next)==0&&
		(output.calls==calls_before||wm_now_ms()>=retry_deadline),
		"resize preview waits for its bounded retry deadline");
	retry_wait_calls=output.calls;
	wm_sleep_ms(1000);
	check_named(wm_resize_preview_show(&state,&frame,&next)==0&&
		output.calls>retry_wait_calls,
		"resize preview automatically retries a deferred Present");
	window_fake_events(
		&output, &(struct window_event){
			.version = WINDOW_ABI_VERSION,
			.type = WINDOW_EVENT_COMMIT_DONE,
		}, 1
	);
	(void)gui_window_client_next_event(client, &event);
	check_named(!client->eink_output->state.pending,
		"resize preview observes completion before the next damage retry");
	output.fail_method="Damage",output.fail_errno=EBUSY;
	errno=0;
	result=wm_resize_preview_show(&state,&frame,&again);
	check_named(result==0&&state.resize_preview_visible,
		"resize preview defers shared-output EBUSY damage without hiding");
	calls_before=output.calls;
	output.fail_method="Damage",output.fail_errno=EBUSY;
	retry_deadline=state.resize_preview_retry_ms;
	check_named(wm_resize_preview_show(&state,&frame,&again)==0&&
		(output.calls==calls_before||wm_now_ms()>=retry_deadline),
		"repeated shared-output EBUSY backs off without dropping the request");
	calls_before=output.calls;
	output.fail_method="Damage",output.fail_errno=EBUSY;
	retry_deadline=state.resize_preview_retry_ms;
	check_named(wm_resize_preview_show(&state,&frame,&latest)==0&&
		(output.calls==calls_before||wm_now_ms()>=retry_deadline),
		"latest resize geometry waits for the same retry deadline");
	output.fail_method=NULL;
	calls_before=output.calls;
	wm_sleep_ms(1200);
	check_named(wm_state_poll_timeout(&state,1000)<1000,
		"deferred resize retry schedules a bounded deadline");
	check_named(wm_resize_preview_show(&state,&frame,&latest)==0&&
		output.presents==3,
		"deferred resize retry eventually presents the latest geometry");
	window_fake_events(&output,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_COMMIT_DONE,
	},1);
	check_named(gui_window_client_next_event(client,&event)==1&&
		!client->eink_output->state.pending,
		"resize preview completion retires its last request before close");
	wm_resize_preview_close(&state);
	check_named(!state.resize_preview_window&&!state.resize_preview_visible&&
		output.live_windows==0,
		"resize preview closes its fake window before freeing its buffer");
	/* Keep the fake mapping alive while later LVGL fixtures run. */
}

extern int wm_bus_open(wm_state*state);
extern void wm_state_close(wm_state*state);

static int wm_test_send_key_request(
	int bus,const char*path,uint32_t id,uint64_t birth,ipcbus_result*result
){
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	wm_test_put_int(&writer,"id",id);
	wm_test_put_int(&writer,"birth",(int64_t)birth);
	wm_test_put_int(&writer,"code",KEY_BACK);
	wm_test_put_bool(&writer,"pressed",true);
	ipcbus_write_map_end(&writer);
	int r=ipcbus_call_method_writer(bus,path,"SendKey",&writer,result);
	ipcbus_writer_fini(&writer);
	return r;
}

typedef struct wm_test_bus_pump{
	int bus;
	volatile bool stop;
}wm_test_bus_pump;

static void*wm_test_bus_pump_run(void*opaque){
	wm_test_bus_pump*pump=opaque;
	while(!pump->stop)(void)ipcbus_poll(pump->bus,20);
	return NULL;
}

static int wm_test_send_key_dispatch(
	int server,int client,const char*path,uint32_t id,uint64_t birth,
	ipcbus_result*result
){
	wm_test_bus_pump pump={.bus=server};
	pthread_t thread;
	int r;
	if(pthread_create(&thread,NULL,wm_test_bus_pump_run,&pump))return -1;
	r=wm_test_send_key_request(client,path,id,birth,result);
	pump.stop=true;
	(void)pthread_join(thread,NULL);
	return r;
}

static void test_send_key_production_authorization(void){
	static wm_state state;
	static wm_action_mock mock;
	const uint32_t shell_id=7,target_id=11;
	const uint64_t target_birth=2;
	int client=-1,dead=-1,live=-1,status;
	pid_t child;
	ipcbus_result result={.timeout_ms=1000};
	char path[WM_BUS_PATH_MAX];

	wm_mock_state_init(&state,&mock);
	state.bus=state.changed_channel=state.handheld_lifecycle_channel=-1;
	state.scene_property=state.workarea_property=state.activity_property=-1;
	state.navigation_property=state.output_event_subscription=-1;
	state.trust.supervisor_fd=state.trust.shell_fd=-1;
	state.output_width=800;
	state.output_height=600;
	state.navigation_epoch=1;
	state.navigation_revision=1;
	strcpy(state.bus_path,"/test/wm-binding");
	wm_test_window_fixture=true;
	wm_test_window_count=2;
	wm_test_focused_id=target_id;
	wm_test_windows[0]=(gui_window_manager_window){
		.id=shell_id,.birth=1,.owner_pid=getpid()+1,.owner_tgid=getpid()+1,
		.owner_uid=getuid(),.owner_bus=99,.flags=WINDOW_STATE_VISIBLE,
		.role=WINDOW_ROLE_NONE,.width=800,.height=600,
	};
	strcpy(wm_test_windows[0].title,"Untrusted Shell");
	wm_test_windows[1]=(gui_window_manager_window){
		.id=target_id,.birth=target_birth,.owner_pid=getpid(),
		.owner_tgid=getpid(),.owner_uid=getuid(),
		.flags=WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED,.desktop_id=1,
		.width=800,.height=600,
	};
	state.shell_window_id=shell_id;
	state.shell_window_birth=1;
	state.shell_owner_pid=getpid()+1;
	state.shell_window_shown=true;
	state.ime_window_id=99;
	state.ime_window_birth=1;
	state.ime_window_role=WINDOW_ROLE_IME;
	state.ime_owner_pid=getpid();
	state.ime_window_shown=true;
	state.ime_visible=true;
	state.ime_target=target_id;
	state.ime_target_birth=target_birth;
	state.ime_target_active=true;
	state.ime_focus_active=true;
	check(wm_bus_open(&state)==0,"open the real window-manager binding table");
	if(state.bus<0)goto out;
	strcpy(path,state.bus_path);
	client=ipcbus_create();
	check(client>=0,"open the SendKey client bus");
	if(client<0)goto out;
	wm_test_windows[1].owner_bus=ipcbus_bus_id(client);
	int request=wm_test_send_key_dispatch(
		state.bus,client,path,target_id,target_birth,&result
	);
	check(request==0&&
		result.status==-EACCES&&
		!mock.count,
		"a live IME broker without shell authority is denied by the SendKey handler");
	if(request==0)ipcbus_result_release(client,&result);
	mock.count=0;
	state.locked=true;
	state.lock_id=target_id;
	state.lock_birth=target_birth;
	state.trust.supervisor_tgid=getpid();
	state.trust.supervisor_bus=ipcbus_bus_id(client);
	live=pidfd_open(getpid(),0);
	state.trust.supervisor_fd=live;
	request=wm_test_send_key_dispatch(
		state.bus,client,path,target_id,target_birth,&result
	);
	check(request==0&&result.status==0&&mock.count>=2&&
		wm_mock_action(&mock,0,WM_TEST_ACTIVATE,target_id,0)&&
		wm_mock_action(&mock,1,WM_TEST_INJECT_KEY,target_id,KEY_BACK),
		"a pinned live supervisor may SendKey the locked target through the binding");
	if(request==0)ipcbus_result_release(client,&result);
	mock.count=0;
	if(live>=0)close(live);
	live=-1;
	child=fork();
	if(child==0)_exit(0);
	check(child>0,"the production lock-target fixture forks a supervisor");
	if(child<=0)goto out;
	check((dead=pidfd_open(child,0))>=0,
		"open the dead supervisor pidfd for SendKey");
	check(waitpid(child,&status,0)==child&&WIFEXITED(status),
		"the production lock-target supervisor exits cleanly");
	if(dead<0)goto out;
	state.trust.supervisor_fd=dead;
	request=wm_test_send_key_dispatch(
		state.bus,client,path,target_id,target_birth,&result
	);
	check(request==0&&result.status==-EACCES&&!mock.count,
		"SendKey rejects a locked target when its supervisor pidfd is dead");
	if(request==0)ipcbus_result_release(client,&result);
out:
	if(dead>=0)close(dead);
	if(live>=0)close(live);
	if(client>=0)ipcbus_destroy(client);
	if(state.bus>=0)wm_state_close(&state);
	wm_test_window_fixture=false;
}

static void wm_test_raw_input_args(ipcbus_writer*writer,uint32_t id,uint32_t kind){
	ipcbus_writer_init(writer,NULL,0);
	ipcbus_write_map_begin(writer);
	wm_test_put_int(writer,"id",id);
	wm_test_put_int(writer,"sourceKind",kind);
	wm_test_put_int(writer,"sourceBustype",3);
	wm_test_put_int(writer,"sourceVendor",1);
	wm_test_put_int(writer,"sourceProduct",1);
	wm_test_put_int(writer,"sourceVersion",1);
	wm_test_put_int(writer,"inputType",EV_ABS);
	wm_test_put_int(writer,"inputCode",ABS_MT_POSITION_X);
	wm_test_put_int(writer,"inputValue",100);
	wm_test_put_int(writer,"timestampMs",100);
	wm_test_put_int(writer,"sequence",1);
	ipcbus_write_map_end(writer);
}

static int wm_test_input_call(int bus,const char*path,const char*method,ipcbus_writer*args){
	ipcbus_result result={.timeout_ms=2000};
	int status;
	if(ipcbus_call_method_writer(bus,path,method,args,&result)<0)status=-errno;
	else{
		status=result.status;
		ipcbus_result_release(bus,&result);
	}
	ipcbus_writer_fini(args);
	return status;
}

/* The caller's own side of an input call: the ids it runs as, its bus, then both methods. */
static int wm_test_input_caller_run(
	int identity_fd,uid_t uid,gid_t gid,uint32_t id,uint32_t kind,
	int raw_status,int key_status,const char*path,const char*phase
){
	ipcbus_writer args;
	uint64_t shell_bus;
	int bus,raw,key;
	if(setgroups(0,NULL)<0||setgid(gid)<0||setuid(uid)<0||(bus=ipcbus_create())<0){
		printf("FAIL: input caller %u:%u credentials or bus: %s\n",uid,gid,strerror(errno));
		fflush(stdout);
		return 1;
	}
	shell_bus=ipcbus_bus_id(bus);
	if(write(identity_fd,&shell_bus,sizeof(shell_bus))!=sizeof(shell_bus))return 1;
	(void)close(identity_fd);
	wm_test_raw_input_args(&args,id,kind);
	raw=wm_test_input_call(bus,path,"SendInput",&args);
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	wm_test_put_int(&args,"code",KEY_BACK);
	wm_test_put_bool(&args,"pressed",true);
	ipcbus_write_map_end(&args);
	key=wm_test_input_call(bus,path,"InjectKey",&args);
	printf("%s: WM input %s uid=%u gid=%u SendInput=%d InjectKey=%d (want %d %d)\n",
		raw==raw_status&&key==key_status?"PASS":"FAIL",phase,uid,gid,raw,key,raw_status,key_status);
	fflush(stdout);
	(void)ipcbus_destroy(bus);
	return raw!=raw_status||key!=key_status;
}

/*
 * What a root shell is: the admin role is asked for by a service that holds the
 * grant, and takes hold at the next exec. A service runs only images of kifs,
 * so role-probe, which is one, asks for the role and runs this image as it:
 * argv is this image's name, the mode, then the arguments of
 * wm_test_input_caller_run in order.
 */
#define WM_TEST_SELF "/bin/window-manager-selftest"

static void wm_test_input_caller_exec(
	int identity_fd,uid_t uid,gid_t gid,uint32_t id,uint32_t kind,
	int raw_status,int key_status,const char*path,const char*phase
){
	char numbers[7][16];
	char*args[]={
		(char*)"/kifs/bin/role-probe",(char*)"--admin-exec",(char*)WM_TEST_SELF,
		(char*)"--input-caller",numbers[0],numbers[1],numbers[2],numbers[3],
		numbers[4],numbers[5],numbers[6],(char*)path,(char*)phase,NULL,
	};
	snprintf(numbers[0],sizeof(numbers[0]),"%d",identity_fd);
	snprintf(numbers[1],sizeof(numbers[1]),"%u",uid);
	snprintf(numbers[2],sizeof(numbers[2]),"%u",gid);
	snprintf(numbers[3],sizeof(numbers[3]),"%u",id);
	snprintf(numbers[4],sizeof(numbers[4]),"%u",kind);
	snprintf(numbers[5],sizeof(numbers[5]),"%d",raw_status);
	snprintf(numbers[6],sizeof(numbers[6]),"%d",key_status);
	execv(args[0],args);
}

static int wm_test_input_caller_main(char**argv){
	return wm_test_input_caller_run(atoi(argv[2]),(uid_t)strtoul(argv[3],NULL,10),
		(gid_t)strtoul(argv[4],NULL,10),(uint32_t)strtoul(argv[5],NULL,10),
		(uint32_t)strtoul(argv[6],NULL,10),atoi(argv[7]),atoi(argv[8]),
		argv[9],argv[10]);
}

#define WM_TEST_DELEGATED_SHELL_UID 952U

/*
 * One caller of both input methods on the real bus, as a root shell holding the
 * admin role when admin is set, else with no role at all.
 */
static void wm_test_input_caller_as(
	wm_state*state,bool admin,uid_t uid,gid_t gid,uint32_t id,uint32_t kind,
	int raw_status,int key_status,const char*phase
){
	wm_test_bus_pump pump={.bus=state->bus};
	int status;
	pthread_t thread;
	int identity_pipe[2]={-1,-1};
	uint64_t shell_bus=0;
	if(pipe(identity_pipe)<0){
		check(false,"create the shell identity handshake");
		return;
	}
	pid_t child=fork();
	if(child==0){
		(void)close(identity_pipe[0]);
		if(admin){
			if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_SERVICE,"test-role-service",
				(unsigned long)PR_AUX_GRANT_ADMIN,0)<0){
				printf("FAIL: input caller service grant: %s\n",strerror(errno));
				fflush(stdout);
				_exit(126);
			}
			wm_test_input_caller_exec(identity_pipe[1],uid,gid,id,kind,
				raw_status,key_status,state->bus_path,phase);
			printf("FAIL: input caller exec: %s\n",strerror(errno));
			fflush(stdout);
			_exit(127);
		}
		if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0,0,0)<0)_exit(126);
		_exit(wm_test_input_caller_run(identity_pipe[1],uid,gid,id,kind,
			raw_status,key_status,state->bus_path,phase));
	}
	if(child<0){
		(void)close(identity_pipe[0]);
		(void)close(identity_pipe[1]);
		check(false,"fork an input caller with distinct credentials");
		return;
	}
	(void)close(identity_pipe[1]);
	check(read(identity_pipe[0],&shell_bus,sizeof(shell_bus))==sizeof(shell_bus),
		"receive the shell caller bus identity");
	(void)close(identity_pipe[0]);
	if(state->shell_window_id&&
		(uid==0||uid==WM_TEST_DELEGATED_SHELL_UID)){
		state->shell_owner_pid=child;
		state->trust.shell_id=state->shell_window_id;
		state->trust.shell_birth=state->shell_window_birth;
		state->trust.shell_tgid=child;
		state->trust.shell_gid=gid;
		state->trust.shell_bus=shell_bus;
		if(state->trust.shell_fd>=0)close(state->trust.shell_fd);
		if(state->trust.supervisor_fd<0)state->trust.supervisor_fd=pidfd_open(getpid(),0);
		state->trust.shell_fd=pidfd_open(child,0);
		for(size_t index=0;index<wm_test_window_count;index++)
			if(wm_test_windows[index].id==state->shell_window_id){
				wm_test_windows[index].owner_pid=child;
				wm_test_windows[index].owner_tgid=child;
				wm_test_windows[index].owner_uid=uid;
				wm_test_windows[index].owner_bus=shell_bus;
			}
	}
	int started=pthread_create(&thread,NULL,wm_test_bus_pump_run,&pump);
	bool passed=waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status);
	if(!started){
		pump.stop=true;
		(void)pthread_join(thread,NULL);
	}
	check(!started&&passed,"WM input caller received the expected method status");
}

/* Root is the admin of a shell, anyone else holds no role. */
static void wm_test_input_caller(
	wm_state*state,uid_t uid,gid_t gid,uint32_t id,uint32_t kind,
	int raw_status,int key_status,const char*phase
){
	wm_test_input_caller_as(state,!uid,uid,gid,id,kind,raw_status,key_status,phase);
}

static void wm_test_screenshot_caller(
	wm_state*state,uid_t uid,gid_t gid,int expected,const char*phase
){
	wm_test_bus_pump pump={.bus=state->bus};
	pid_t child=fork();
	int child_status;
	pthread_t thread;
	if(child==0){
		int bus,status;
		ipcbus_result result={.timeout_ms=2000};
		if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_SERVICE,"test-role-service",0,0)<0||
			setgroups(0,NULL)<0||setgid(gid)<0||setuid(uid)<0||
			(bus=ipcbus_create())<0){
			printf("FAIL: screenshot caller %u:%u credentials or bus: %s\n",
				uid,gid,strerror(errno));
			fflush(stdout);
			_exit(1);
		}
		if(ipcbus_call_method(bus,state->bus_path,"Screenshot",NULL,&result)<0)
			status=-errno;
		else{
			status=result.status;
			ipcbus_result_release(bus,&result);
		}
		printf("%s: WM screenshot %s uid=%u gid=%u status=%d (want %d)\n",
			status==expected?"PASS":"FAIL",phase,uid,gid,status,expected);
		fflush(stdout);
		(void)ipcbus_destroy(bus);
		_exit(status!=expected);
	}
	if(child<0){
		check(false,"fork a screenshot caller with distinct credentials");
		return;
	}
	int started=pthread_create(&thread,NULL,wm_test_bus_pump_run,&pump);
	bool passed=waitpid(child,&child_status,0)==child&&WIFEXITED(child_status)&&
		!WEXITSTATUS(child_status);
	if(!started){
		pump.stop=true;
		(void)pthread_join(thread,NULL);
	}
	check(!started&&passed,"WM screenshot caller received the expected method status");
}

static int wm_test_modal_call(wm_state*state,int bus,const char*method,uint32_t id){
	wm_test_bus_pump pump={.bus=state->bus};
	ipcbus_writer args;
	pthread_t thread;
	if(pthread_create(&thread,NULL,wm_test_bus_pump_run,&pump))return -1;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	wm_test_put_int(&args,"id",id);
	ipcbus_write_map_end(&args);
	int status=wm_test_input_call(bus,state->bus_path,method,&args);
	pump.stop=true;
	(void)pthread_join(thread,NULL);
	return status;
}

/*
 * What the handlers of SendInput and InjectKey admit alike: root with the
 * admin role and CAP_SYS_ADMIN, and a service of a unit the session's file
 * lists, whatever capabilities it holds. A service of another unit is refused
 * while it keeps its role, and so is one that drops its role, or execs
 * another image: it is root with none, which is no administrator. A locked
 * manager answers EBUSY to one who passes and EACCES to one who does not.
 * These are the handlers alone: the InjectKey method also asks the trusted
 * shell, which the bus-level test below covers.
 */
static void test_input_caller_policy(void){
	static wm_state probe;
	static const struct{
		uid_t uid;
		unsigned role;
		const char*unit;
		bool listed;
		bool allowed;
		const char*text;
	}cases[]={
		{0,AUX_ROLE_NONE,NULL,true,false,"root with no role, which a service that dropped its role is,"},
		{0,AUX_ROLE_NONE,NULL,false,false,"root with no role, whether or not the file lists a unit,"},
		{0,AUX_ROLE_ADMIN,NULL,true,true,"a root shell with the admin role"},
		{0,AUX_ROLE_ADMIN,NULL,false,true,"a root shell with the admin role, though the file lists no unit,"},
		{0,AUX_ROLE_SERVICE,"desktop-session",true,true,"the service of a listed unit"},
		{0,AUX_ROLE_SERVICE,"confd",true,false,"the service of another unit that keeps its role"},
		{0,AUX_ROLE_SERVICE,"desktop",true,false,"the service of a unit named like the start of a listed one"},
		{0,AUX_ROLE_SERVICE,"",true,false,"a service of no unit"},
		{0,AUX_ROLE_SERVICE,NULL,true,false,"a service whose unit the message lacks"},
		{0,AUX_ROLE_SERVICE,"desktop-session",false,false,"a service of a unit its file does not list"},
		{0,AUX_ROLE_MANAGER,"desktop-session",true,false,"the manager role"},
		{0,AUX_ROLE_ACCESSIBILITY,"desktop-session",true,false,"the accessibility role"},
		{ADB_SHELL_UID,AUX_ROLE_NONE,NULL,true,false,"the ADB shell"},
		{ADB_SHELL_UID,AUX_ROLE_ADMIN,NULL,true,false,"the ADB shell with the admin role"},
		{ADB_SHELL_UID,AUX_ROLE_SERVICE,"desktop-session",true,false,"the ADB shell uid in a listed unit"},
		{1234,AUX_ROLE_NONE,NULL,true,false,"another user"},
	};
	ipcbus_writer writer;
	const void*data;
	size_t length;
	char text[160];
	wm_test_raw_input_args(&writer,0,WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	if(ipcbus_writer_finish(&writer,&data,&length)<0){
		check(false,"build the input caller request");
		return;
	}
	probe.locked=true;
	for(size_t index=0;index<sizeof(cases)/sizeof(cases[0]);index++)
		for(unsigned key=0;key<2;key++){
			ipcbus_message message={
				.uid=cases[index].uid,.role=cases[index].role,
				.role_unit=cases[index].unit,.caps=~UINT64_C(0),
			};
			int32_t status;
			message.value=ipcbus_view_root(data,length,NULL);
			if(cases[index].listed)setenv(WM_INPUT_CALLERS_ENV,"desktop-session",1);
			else unsetenv(WM_INPUT_CALLERS_ENV);
			status=key?wm_on_inject_key(0,NULL,&message,&probe):
				wm_on_send_input(0,NULL,&message,&probe);
			snprintf(text,sizeof(text),"%s %s %s",cases[index].text,
				cases[index].allowed?"may":"may not",key?"InjectKey":"SendInput");
			check(status==(cases[index].allowed?-EBUSY:-EACCES),text);
		}
	/* The admin role is the full-root one only with CAP_SYS_ADMIN in hand. */
	for(unsigned key=0;key<2;key++){
		ipcbus_message message={
			.uid=0,.role=AUX_ROLE_ADMIN,.caps=~UINT64_C(0)&~(UINT64_C(1)<<CAP_SYS_ADMIN),
		};
		message.value=ipcbus_view_root(data,length,NULL);
		check((key?wm_on_inject_key(0,NULL,&message,&probe):
			wm_on_send_input(0,NULL,&message,&probe))==-EACCES,
			key?"the admin role without CAP_SYS_ADMIN may not InjectKey":
			"the admin role without CAP_SYS_ADMIN may not SendInput");
	}
	unsetenv(WM_INPUT_CALLERS_ENV);
	ipcbus_writer_fini(&writer);
}

static void test_input_production_authorization(void){
	static wm_state state;
	static wm_action_mock mock;
	const uint32_t target=19,modal=20,shell=7;
	const uint32_t touch=WINDOW_INPUT_SOURCE_TOUCHSCREEN;
	int owner=-1;
	wm_mock_state_init(&state,&mock);
	state.bus=-1;
	state.trust.supervisor_fd=state.trust.shell_fd=-1;
	state.output_width=800;
	state.output_height=600;
	snprintf(state.bus_path,sizeof(state.bus_path),"/test/wm-input");
	wm_test_window_fixture=true;
	wm_test_window_count=3;
	wm_test_focused_id=target;
	wm_test_windows[0]=(gui_window_manager_window){
		.id=target,.birth=1,.flags=WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED,
		.width=800,.height=600,
	};
	wm_test_windows[1]=(gui_window_manager_window){
		.id=modal,.birth=2,.owner_pid=getpid(),.owner_tgid=getpid(),
		.title="System request",.width=800,.height=600,
	};
	wm_test_windows[2]=(gui_window_manager_window){
		.id=shell,.birth=1,.flags=WINDOW_STATE_VISIBLE,.role=WINDOW_ROLE_SHELL,
		.title="Desktop Shell",.width=800,.height=600,
	};
	state.shell_window_id=shell;
	state.shell_window_birth=1;
	state.shell_window_role=WINDOW_ROLE_SHELL;
	state.shell_window_shown=true;
	state.ime_target=target;
	state.ime_target_birth=1;
	int opened=wm_bus_open(&state);
	check(opened==0,"open the real WM input bindings");
	if(opened<0)goto out;
	state.manager.manager_claimed=true;
	wm_test_input_caller(&state,0,0,target,touch,0,0,"focused");
	wm_test_input_caller(&state,ADB_SHELL_UID,ADB_SHELL_GID,target,touch,-EACCES,-EPERM,"focused");
	wm_test_input_caller(&state,WM_TEST_DELEGATED_SHELL_UID,
		WINDOW_GUI_CLIENT_GID,target,touch,0,0,"delegated shell");
	check(mock.count==4&&wm_mock_action(&mock,0,WM_TEST_INJECT_INPUT,target,0)&&
		wm_mock_action(&mock,1,WM_TEST_INJECT_KEY,target,KEY_BACK)&&
		wm_mock_action(&mock,2,WM_TEST_INJECT_INPUT,target,0)&&
		wm_mock_action(&mock,3,WM_TEST_INJECT_KEY,target,KEY_BACK),
		"root and the delegated shell use both input methods while ADB shell can use neither");
	mock.count=0;
	wm_test_focused_id=WINDOW_UAPI_ID_AUTO;
	wm_test_input_caller(&state,0,0,shell,touch,0,-ENOENT,"shell without focus");
	wm_test_input_caller(&state,ADB_SHELL_UID,ADB_SHELL_GID,shell,touch,-EACCES,-EPERM,
		"shell without focus");
	wm_test_input_caller(&state,WM_TEST_DELEGATED_SHELL_UID,
		WINDOW_GUI_CLIENT_GID,shell,touch,0,-ENOENT,"delegated shell without focus");
	/* The application's field was left behind: its id stays, its grant does not. */
	mock.count=0;
	wm_test_focused_id=shell;
	wm_test_input_caller(&state,0,0,shell,touch,0,0,"desktop after an application's input field");
	check(wm_mock_action(&mock,1,WM_TEST_INJECT_KEY,shell,KEY_BACK),
		"a key typed on the desktop reaches it, not the application last typed into");
	mock.count=0;
	wm_test_focused_id=target;
	wm_test_input_caller(&state,0,0,shell,touch,-EACCES,0,
		"shell while app is focused");
	wm_test_input_caller(&state,ADB_SHELL_UID,ADB_SHELL_GID,shell,touch,-EACCES,-EPERM,
		"shell while app is focused");
	mock.count=0;
	wm_test_input_caller(&state,WINDOW_SESSION_APP_UID,WINDOW_GUI_CLIENT_GID,target,touch,-EACCES,-EPERM,"session app");
	wm_test_input_caller(&state,1234,1234,target,touch,-EACCES,-EPERM,"ordinary caller");
	wm_test_input_caller(&state,1234,ADB_SHELL_GID,target,touch,-EACCES,-EPERM,"shell group only");
	state.locked=true;
	state.lock_id=target;
	wm_test_input_caller(&state,0,0,target,touch,-EBUSY,-EBUSY,"locked focus");
	wm_test_input_caller(&state,ADB_SHELL_UID,ADB_SHELL_GID,target,touch,-EACCES,-EPERM,"locked focus");
	state.locked=false;
	state.lock_id=0;
	check(!mock.count,"denied callers and locked focus produce no injected events");
	owner=ipcbus_create();
	check(owner>=0,"open the system modal owner's bus");
	if(owner<0)goto out;
	wm_test_windows[1].owner_bus=ipcbus_bus_id(owner);
	int shown=wm_test_modal_call(&state,owner,"ShowModal",modal);
	check(shown==0&&state.modal_id==modal&&wm_test_focused_id==modal,
		"the root-owned System request is shown and focused");
	if(shown<0||state.modal_id!=modal||wm_test_focused_id!=modal)goto out;
	mock.count=0;
	wm_test_input_caller(&state,0,0,modal,touch,-EBUSY,-EBUSY,"modal focus");
	wm_test_input_caller(&state,ADB_SHELL_UID,ADB_SHELL_GID,modal,touch,-EACCES,-EPERM,"modal focus");
	check_named(!mock.count,"focused modal receives no injected events");
	check(wm_test_modal_call(&state,owner,"HideModal",modal)==0&&
		!state.modal_id&&wm_test_focused_id==target,
		"hiding the system modal restores the previous focus");
	mock.count=0;
	check(wm_kiosk_policy_enter(&state.kiosk,target+1,1)==0,"enter kiosk with a different target");
	wm_test_input_caller(&state,0,0,target,touch,-EPERM,-EPERM,"kiosk");
	wm_test_input_caller(&state,ADB_SHELL_UID,ADB_SHELL_GID,target,touch,-EACCES,-EPERM,"kiosk");
	check(!mock.count,"kiosk produces no injected events");
out:
	if(owner>=0)(void)ipcbus_destroy(owner);
	if(state.bus>=0)wm_state_close(&state);
	wm_test_window_fixture=false;
}

static void test_screenshot_production_authorization(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_mock_state_init(&state,&mock);
	state.bus=-1;
	state.trust.supervisor_fd=state.trust.shell_fd=-1;
	state.output_width=800;
	state.output_height=600;
	snprintf(state.bus_path,sizeof(state.bus_path),"/test/wm-screenshot");
	int opened=wm_bus_open(&state);
	check(opened==0,"open the real WM screenshot binding");
	if(opened<0)goto out;
	wm_test_screenshot_caller(&state,0,0,0,"root");
	wm_test_screenshot_caller(
		&state,ADB_SHELL_UID,ADB_SHELL_GID,0,"ADB shell"
	);
	wm_test_screenshot_caller(
		&state,WINDOW_SESSION_APP_UID,WINDOW_GUI_CLIENT_GID,-EACCES,"session app"
	);
out:
	if(state.bus>=0)wm_state_close(&state);
}

static uint32_t wm_mock_action_number(const char*name){
	static const char*const names[]={
		[WM_TEST_ACTIVATE]="activate",[WM_TEST_MOVE]="move",[WM_TEST_RESIZE]="resize",
		[WM_TEST_SET_DESKTOP]="setDesktop",[WM_TEST_RAISE]="raise",[WM_TEST_LOWER]="lower",
		[WM_TEST_SET_VISIBLE]="setVisible",[WM_TEST_CLOSE]="close",
		[WM_TEST_INJECT_KEY]="injectKey",[WM_TEST_SET_BORDER]="setBorder",
		[WM_TEST_INJECT_INPUT] = "injectInput",
		[WM_TEST_SET_LOCKED]="setLocked",[WM_TEST_SET_MODAL]="setModal",
	};
	if(name&&!strcmp(name,"focus"))return WM_TEST_ACTIVATE;
	if(name&&!strcmp(name,"requestClose"))return WM_TEST_CLOSE;
	for(uint32_t index=1;name&&index<sizeof(names)/sizeof(names[0]);index++)
		if(!strcmp(names[index],name))return index;
	return WM_TEST_NONE;
}

static int64_t wm_mock_number(ipcbus_view args,const char*key){
	int64_t value=0;
	bool flag;
	if(window_fake_arg_bool(args,key,&flag))return flag;
	(void)window_fake_arg_int(args,key,&value);
	return value;
}

static void wm_test_put_int(ipcbus_writer*writer,const char*key,int64_t value){
	ipcbus_write_key(writer,key);
	ipcbus_write_int(writer,value);
}

static void wm_test_put_bool(ipcbus_writer*writer,const char*key,bool value){
	ipcbus_write_key(writer,key);
	ipcbus_write_bool(writer,value);
}

static void wm_mock_window_gestures(
	ipcbus_writer*writer,const gui_window_manager_window*window,
	const window_gesture_exclusion*rects,size_t count
){
	ipcbus_write_key(writer,"GestureExclusion");
	ipcbus_write_map_begin(writer);
	wm_test_put_int(writer,"schema",1);
	wm_test_put_int(writer,"epoch",17);
	wm_test_put_int(writer,"revision",1);
	ipcbus_write_key(writer,"requestedRects");
	ipcbus_write_blob(writer,rects,count*sizeof(*rects));
	ipcbus_write_key(writer,"effectiveRects");
	ipcbus_write_blob(writer,rects,count*sizeof(*rects));
	ipcbus_write_map_end(writer);
	ipcbus_write_key(writer,"Navigation");
	ipcbus_write_map_begin(writer);
	wm_test_put_int(writer,"schema",1);
	wm_test_put_int(writer,"epoch",17);
	wm_test_put_int(writer,"revision",window->navigation_revision?:1);
	ipcbus_write_key(writer,"mode");
	ipcbus_write_string(writer,"buttons");
	wm_test_put_bool(writer,"immersive",window->navigation_immersive);
	wm_test_put_bool(writer,"handleVisible",window->navigation_handle_visible);
	wm_test_put_bool(writer,"backHandler",window->navigation_back_handler);
	ipcbus_write_map_end(writer);
}

static int wm_mock_snapshot(wm_action_mock*mock,ipcbus_view args,gui_window_answer*answer){
	ipcbus_writer*writer;
	ipcbus_shm_ref ref;
	void*pixels;
	size_t size;
	mock->snapshot_count++;
	mock->last_snapshot=(wm_snapshot_record){
		.id=(uint32_t)wm_mock_number(args,"id"),
		.width=(uint32_t)wm_mock_number(args,"width"),
		.height=(uint32_t)wm_mock_number(args,"height"),
	};
	if(mock->snapshot_error){errno=mock->snapshot_error;return -1;}
	size=(size_t)mock->last_snapshot.width*mock->last_snapshot.height*4U;
	if(wm_mock_number(args,"format")!=WINDOW_FORMAT_BGRA8888||
		!window_fake_arg_shm(args,"pixels",&ref,&pixels)){errno=EINVAL;return -1;}
	if(ref.size<size){
		(void)ipcbus_shm_unmap(&ref,pixels);
		errno=EINVAL;
		return -1;
	}
	memset(pixels,0x6c,size);
	(void)ipcbus_shm_unmap(&ref,pixels);
	writer=gui_window_answer_begin(answer);
	ipcbus_write_key(writer,"stride");
	ipcbus_write_int(writer,mock->last_snapshot.width*4U);
	ipcbus_write_key(writer,"copied");
	ipcbus_write_int(writer,(int64_t)size);
	ipcbus_write_key(writer,"frame");
	ipcbus_write_int(writer,73);
	ipcbus_write_key(writer,"generation");
	ipcbus_write_int(writer,19);
	return gui_window_answer_finish(answer);
}

static int wm_mock_capture(wm_action_mock*mock,ipcbus_view args,gui_window_answer*answer){
	ipcbus_shm_ref ref;
	void*pixels;
	ipcbus_writer*writer;
	uint32_t width=mock->output->caps.width;
	uint32_t height=mock->output->caps.height;
	size_t size=(size_t)width*height*4U;
	bool shared=window_fake_arg_shm(args,"pixels",&ref,&pixels);
	if(wm_mock_number(args,"format")!=WINDOW_FORMAT_BGRA8888){
		if(shared)(void)ipcbus_shm_unmap(&ref,pixels);
		errno=EINVAL;
		return -1;
	}
	if(shared){
		if(ref.size<size){
			(void)ipcbus_shm_unmap(&ref,pixels);
			errno=ENOSPC;
			return -1;
		}
		memset(pixels,0x5a,size);
		(void)ipcbus_shm_unmap(&ref,pixels);
	}
	writer=gui_window_answer_begin(answer);
	wm_test_put_int(writer,"width",width);
	wm_test_put_int(writer,"height",height);
	wm_test_put_int(writer,"stride",width*4U);
	if(shared)wm_test_put_int(writer,"copied",(int64_t)size);
	return gui_window_answer_finish(answer);
}

static int wm_mock_window_answer(
	const gui_window_manager_window*window,gui_window_answer*answer
){
	ipcbus_writer*writer=gui_window_answer_begin(answer);
	#define WM_MOCK_INT(_key,_value) do{ \
		ipcbus_write_key(writer,_key);ipcbus_write_int(writer,_value); \
	}while(0)
	WM_MOCK_INT("index",0);
	WM_MOCK_INT("id",window->id);
	WM_MOCK_INT("client",window->client_id?:window->id);
	WM_MOCK_INT("desktop",window->desktop_id);
	WM_MOCK_INT("pid",window->owner_pid);
	WM_MOCK_INT("ownerTgid",window->owner_tgid);
	WM_MOCK_INT("ownerSid",window->owner_sid);
	WM_MOCK_INT("ownerUid",window->owner_uid);
	WM_MOCK_INT("ownerGid",window->owner_gid);
	WM_MOCK_INT("ownerBus",window->owner_bus);
	WM_MOCK_INT("birth",window->birth?:1);
	WM_MOCK_INT("x",window->x);
	WM_MOCK_INT("y",window->y);
	WM_MOCK_INT("z",window->z);
	WM_MOCK_INT("width",window->width);
	WM_MOCK_INT("height",window->height);
	WM_MOCK_INT("border",window->border_width);
	WM_MOCK_INT("format",window->format);
	WM_MOCK_INT("opacity",window->opacity);
	WM_MOCK_INT("generation",window->generation);
	WM_MOCK_INT("capabilities",window->capabilities);
	WM_MOCK_INT("frame",window->frame);
	ipcbus_write_key(writer,"title");
	ipcbus_write_string(writer,window->title[0]?window->title:"mock");
	ipcbus_write_key(writer,"visible");
	ipcbus_write_bool(writer,(window->flags&WINDOW_STATE_VISIBLE)!=0);
	ipcbus_write_key(writer,"focused");
	ipcbus_write_bool(writer,(window->flags&WINDOW_STATE_FOCUSED)!=0);
	ipcbus_write_key(writer,"manager");
	ipcbus_write_bool(writer,(window->flags&WINDOW_STATE_MANAGER)!=0);
	ipcbus_write_key(writer,"noKeyboardFocus");
	ipcbus_write_bool(writer,window->no_keyboard_focus);
	wm_mock_window_gestures(writer,window,NULL,0);
	#undef WM_MOCK_INT
	return gui_window_answer_finish(answer);
}

static int wm_mock_hook(window_fake*fake,const char*method,ipcbus_view args,gui_window_answer*answer){
	wm_action_mock*mock=fake->hook_opaque;
	wm_action_record*record;
	const gui_window_manager_window*window;
	ipcbus_writer*writer;
	const char*value_key;
	uint32_t id;
	int64_t requested_birth=0;
	if(!strcmp(method,"ManagerSnapshot"))return wm_mock_snapshot(mock,args,answer);
	if(!strcmp(method,"ManagerCapture"))return wm_mock_capture(mock,args,answer);
	if(!strcmp(method,"DesktopGet")){
		writer=gui_window_answer_begin(answer);
		wm_test_put_int(writer,"id",mock->active_desktop?:1);
		wm_test_put_int(writer,"windows",wm_test_window_count);
		wm_test_put_int(writer,"generation",1);
		wm_test_put_bool(writer,"active",true);
		return gui_window_answer_finish(answer);
	}
	if(!strcmp(method,"ManagerStatus")&&
		__atomic_load_n(&wm_status_blocked,__ATOMIC_ACQUIRE)){
		while(__atomic_load_n(&wm_status_blocked,__ATOMIC_ACQUIRE)){
			__atomic_store_n(&wm_status_entered,1,__ATOMIC_RELEASE);
			usleep(1000);
		}
		writer=gui_window_answer_begin(answer);
		ipcbus_write_key(writer,"claimed");ipcbus_write_bool(writer,true);
		wm_test_put_bool(writer,"locked",wm_test_lock_birth!=0);
		ipcbus_write_key(writer,"generation");ipcbus_write_int(writer,1);
		ipcbus_write_key(writer,"windows");ipcbus_write_int(writer,0);
		ipcbus_write_key(writer,"focused");ipcbus_write_int(writer,0);
		ipcbus_write_key(writer,"focusSerial");ipcbus_write_int(writer,1);
		ipcbus_write_key(writer,"pointerX");ipcbus_write_int(writer,0);
		ipcbus_write_key(writer,"pointerY");ipcbus_write_int(writer,0);
		ipcbus_write_key(writer,"pointerPlaced");ipcbus_write_bool(writer,false);
		ipcbus_write_key(writer,"pointerVisible");ipcbus_write_bool(writer,false);
		return gui_window_answer_finish(answer);
	}
	if(!strcmp(method,"ManagerStatus")&&!wm_test_window_fixture){
		writer=gui_window_answer_begin(answer);
		ipcbus_write_key(writer,"claimed");
		ipcbus_write_bool(writer,true);
		wm_test_put_bool(writer,"locked",wm_test_lock_birth!=0);
		ipcbus_write_key(writer,"generation");
		ipcbus_write_int(writer,1);
		ipcbus_write_key(writer,"windows");
		ipcbus_write_int(writer,mock->sync_count?mock->sync_count:(mock->sync_window?1:0));
		ipcbus_write_key(writer,"focused");
		ipcbus_write_int(writer,0);
		ipcbus_write_key(writer,"focusSerial");
		ipcbus_write_int(writer,1);
		ipcbus_write_key(writer,"pointerX");
		ipcbus_write_int(writer,0);
		ipcbus_write_key(writer,"pointerY");
		ipcbus_write_int(writer,0);
		ipcbus_write_key(writer,"pointerPlaced");
		ipcbus_write_bool(writer,false);
		ipcbus_write_key(writer,"pointerVisible");
		ipcbus_write_bool(writer,false);
		return gui_window_answer_finish(answer);
	}
	if(!strcmp(method,"ManagerWindow")&&!wm_test_window_fixture){
		id=(uint32_t)wm_mock_number(args,"id");
		(void)window_fake_arg_int(args,"birth",&requested_birth);
		if(mock->windows_valid){
			if(id==mock->client.id||id==mock->frame.id)
				return wm_mock_window_answer(
					id==mock->client.id?&mock->client:&mock->frame,answer
				);
			errno=ENOENT;
			return -1;
		}
		if(mock->sync_count){
			uint32_t index=(uint32_t)wm_mock_number(args,"index");
			const gui_window_manager_window*window=NULL;
			if(window_fake_arg_int(args,"index",&requested_birth)&&
				index<mock->sync_count)window=&mock->sync_windows[index];
			else for(size_t item=0;item<mock->sync_count;item++)
				if(mock->sync_windows[item].id==id&&
					(!requested_birth||mock->sync_windows[item].birth==(uint64_t)requested_birth))
					window=&mock->sync_windows[item];
			if(!window){errno=ENOENT;return -1;}
			return wm_mock_window_answer(window,answer);
		}
		if(mock->sync_window)return wm_mock_window_answer(&mock->sync_info,answer);
		return wm_mock_window_answer(&(gui_window_manager_window){
			.id=id,.birth=requested_birth>0?(uint64_t)requested_birth:1,
			.owner_pid=1,.owner_tgid=1,.owner_uid=1,.owner_gid=1,.owner_bus=1,
			.width=800,.height=600,.opacity=255,.generation=1,
			.format=WINDOW_FORMAT_ARGB8888,.flags=WINDOW_STATE_VISIBLE,
			.title="mock",
		},answer);
	}
	if(!strcmp(method,"ManagerClaim")){
		mock->claim_calls++;
		if(mock->claim_busy){
			struct window_event event={.type=WINDOW_EVENT_MANAGER_CLAIM_RELEASED};
			mock->claim_busy--;
			if(mock->claim_state)wm_state_note_output_event(mock->claim_state,&event);
			errno=EBUSY;
			return -1;
		}
		writer=gui_window_answer_begin(answer);
		ipcbus_write_key(writer,"claimed");
		ipcbus_write_bool(writer,true);
		wm_test_put_bool(writer,"locked",wm_test_lock_birth!=0);
		ipcbus_write_key(writer,"generation");
		ipcbus_write_int(writer,7);
		ipcbus_write_key(writer,"windows");
		ipcbus_write_int(writer,0);
		ipcbus_write_key(writer,"focused");
		ipcbus_write_int(writer,0);
		ipcbus_write_key(writer,"focusSerial");
		ipcbus_write_int(writer,1);
		ipcbus_write_key(writer,"pointerX");
		ipcbus_write_int(writer,0);
		ipcbus_write_key(writer,"pointerY");
		ipcbus_write_int(writer,0);
		ipcbus_write_key(writer,"pointerPlaced");
		ipcbus_write_bool(writer,false);
		ipcbus_write_key(writer,"pointerVisible");
		ipcbus_write_bool(writer,false);
		return gui_window_answer_finish(answer);
	}
	if(!strcmp(method,"ManagerRelease"))return 0;
	if (!wm_test_window_fixture &&
		!strcmp(method, "ManagerWindow")) {
		uint32_t id=(uint32_t)wm_mock_number(args,"id");
		bool visible,focused,manager;
		if(!mock->windows_valid||
			(id!=mock->client.id&&id!=mock->frame.id)){errno=ENOENT;return -1;}
		window=id==mock->client.id?&mock->client:&mock->frame;
		writer=gui_window_answer_begin(answer);
		wm_test_put_int(writer,"index",window->index);
		wm_test_put_int(writer,"id",window->id);
		wm_test_put_int(writer,"desktop",window->desktop_id);
		wm_test_put_int(writer,"pid",window->owner_pid);
		wm_test_put_int(writer, "uid", window->owner_uid);
		wm_test_put_int(writer, "gid", window->owner_gid);
		wm_test_put_int(writer,"x",window->x);
		wm_test_put_int(writer,"y",window->y);
		wm_test_put_int(writer,"z",window->z);
		wm_test_put_int(writer,"width",window->width);
		wm_test_put_int(writer,"height",window->height);
		wm_test_put_int(writer,"border",window->border_width);
		wm_test_put_int(writer,"format",window->format);
		wm_test_put_int(writer,"opacity",window->opacity);
		wm_test_put_int(writer,"capabilities",7);
		wm_test_put_int(writer,"generation",(int64_t)window->generation);
		wm_test_put_int(writer,"frame",(int64_t)window->frame);
		ipcbus_write_key(writer,"title");
		ipcbus_write_string(writer,window->title);
		visible=(window->flags&WINDOW_STATE_VISIBLE)!=0;
		focused=(window->flags&WINDOW_STATE_FOCUSED)!=0;
		manager=(window->flags&WINDOW_STATE_MANAGER)!=0;
		wm_test_put_bool(writer,"visible",visible);
		wm_test_put_bool(writer,"focused",focused);
		wm_test_put_bool(writer,"manager",manager);
		ipcbus_write_key(writer,"GestureExclusion");ipcbus_write_map_begin(writer);
		ipcbus_write_key(writer,"schema");ipcbus_write_int(writer,1);
		ipcbus_write_key(writer,"epoch");ipcbus_write_int(writer,17);
		ipcbus_write_key(writer,"revision");ipcbus_write_int(writer,1);
		ipcbus_write_key(writer,"requestedRects");ipcbus_write_blob(writer,NULL,0);
		ipcbus_write_key(writer,"effectiveRects");ipcbus_write_blob(writer,NULL,0);
		ipcbus_write_map_end(writer);
		ipcbus_write_key(writer,"Navigation");ipcbus_write_map_begin(writer);
		ipcbus_write_key(writer,"schema");ipcbus_write_int(writer,1);
		ipcbus_write_key(writer,"epoch");ipcbus_write_int(writer,17);
		ipcbus_write_key(writer,"revision");ipcbus_write_int(writer,1);
		ipcbus_write_key(writer,"mode");ipcbus_write_string(writer,"buttons");
		ipcbus_write_key(writer,"immersive");ipcbus_write_bool(writer,false);
		ipcbus_write_key(writer,"handleVisible");ipcbus_write_bool(writer,true);
		ipcbus_write_key(writer,"backHandler");ipcbus_write_bool(writer,false);
		ipcbus_write_map_end(writer);
		return gui_window_answer_finish(answer);
	}
	if(!strcmp(method,"ManagerGestureRegions")){
		const void*blob;
		size_t length=0;
		if(wm_test_regions_error){
			int error=wm_test_regions_error;
			wm_test_regions_error=0;
			errno=error;
			return -1;
		}
		blob=ipcbus_view_blob(ipcbus_view_get(args,"regions"),&length);
		if(length%sizeof(wm_test_regions[0])||length/sizeof(wm_test_regions[0])>
			sizeof(wm_test_regions)/sizeof(wm_test_regions[0])){errno=EINVAL;return -1;}
		wm_test_region_count=length/sizeof(wm_test_regions[0]);
		if(length)memcpy(wm_test_regions,blob,length);
		return 0;
	}
	if(!strcmp(method,"ManagerResolveGesture")){
		mock->resolve_calls++;
		if(wm_test_resolve_estale_end&&mock->resolve_calls>=3){
			errno=ESTALE;
			return -1;
		}
		if(mock->resolve_ealready_after&&
			mock->resolve_calls>mock->resolve_ealready_after){
			errno=EALREADY;
			return -1;
		}
		return 0;
	}
	if(!strcmp(method,"ManagerBack")){
		int64_t window=0;
		int64_t gesture=0,revision=0,action=0;
		if(window_fake_arg_int(args,"window",&window))wm_test_back_window=(uint32_t)window;
		(void)window_fake_arg_int(args,"gesture",&gesture);
		(void)window_fake_arg_int(args,"revision",&revision);
		(void)window_fake_arg_int(args,"action",&action);
		if(mock->back_count<sizeof(mock->backs)/sizeof(mock->backs[0]))
			mock->backs[mock->back_count++]=(wm_back_record){
				.window=(uint32_t)window,.gesture=(uint64_t)gesture,
				.revision=(uint64_t)revision,.action=(uint32_t)action,
			};
		return 0;
	}
	if(wm_test_window_fixture&&!strcmp(method,"ManagerStatus")){
		ipcbus_writer*writer=gui_window_answer_begin(answer);
		ipcbus_write_key(writer,"claimed");ipcbus_write_bool(writer,true);
		wm_test_put_bool(writer,"locked",wm_test_lock_birth!=0);
		ipcbus_write_key(writer,"generation");ipcbus_write_int(writer,wm_test_generation);
		ipcbus_write_key(writer,"windows");ipcbus_write_int(writer,wm_test_window_count);
		ipcbus_write_key(writer,"focused");ipcbus_write_int(writer,wm_test_focused_id);
		ipcbus_write_key(writer,"focusSerial");ipcbus_write_int(writer,1);
		ipcbus_write_key(writer,"pointerX");ipcbus_write_int(writer,0);
		ipcbus_write_key(writer,"pointerY");ipcbus_write_int(writer,0);
		ipcbus_write_key(writer,"pointerPlaced");ipcbus_write_bool(writer,false);
		ipcbus_write_key(writer,"pointerVisible");ipcbus_write_bool(writer,false);
		return gui_window_answer_finish(answer);
	}
	if(wm_test_window_fixture&&!strcmp(method,"ManagerWindow")){
		uint32_t index=(uint32_t)wm_mock_number(args,"index");
		uint32_t id=(uint32_t)wm_mock_number(args,"id");
		gui_window_manager_window*window=NULL;
		int64_t asked=0;
		if(wm_test_restless)wm_test_generation++;
		if(wm_test_generation!=7&&window_fake_arg_int(args,"generation",&asked)&&
			asked!=wm_test_generation){errno=EAGAIN;return -1;}
		/* The scene moves once this read is through. */
		if(wm_test_move_in&&!--wm_test_move_in){
			wm_test_generation++;
			wm_test_window_count+=wm_test_move_adds;
		}
		for(uint32_t i=0;i<wm_test_window_count;i++)
			if((id&&wm_test_windows[i].id==id)||(!id&&i==index)){window=&wm_test_windows[i];index=i;break;}
		if(!window){errno=ENOENT;return -1;}
		if(window->id==wm_test_unreadable_id){errno=EAGAIN;return -1;}
		if(id&&id==wm_test_reborn_id)window->birth=(window->birth?:window->id)+100U,wm_test_reborn_id=0;
		ipcbus_writer*writer=gui_window_answer_begin(answer);
		ipcbus_write_key(writer,"index");ipcbus_write_int(writer,index);
		ipcbus_write_key(writer,"id");ipcbus_write_int(writer,window->id);
		wm_test_put_int(writer,"client",window->client_id?:window->id);
		ipcbus_write_key(writer,"desktop");ipcbus_write_int(writer,window->desktop_id);
		ipcbus_write_key(writer,"pid");ipcbus_write_int(writer,window->owner_pid);
		wm_test_put_int(writer,"ownerTgid",window->owner_tgid);
		wm_test_put_int(writer,"ownerSid",window->owner_sid);
		wm_test_put_int(writer,"ownerUid",window->owner_uid);
		wm_test_put_int(writer,"ownerGid",window->owner_gid);
		wm_test_put_int(writer,"ownerBus",window->owner_bus);
		wm_test_put_int(writer,"birth",window->birth?:window->id);
		wm_test_put_int(writer, "role", window->role);
		ipcbus_write_key(writer,"x");ipcbus_write_int(writer,window->x);
		ipcbus_write_key(writer,"y");ipcbus_write_int(writer,window->y);
		ipcbus_write_key(writer,"z");ipcbus_write_int(writer,window->z);
		ipcbus_write_key(writer,"width");ipcbus_write_int(writer,window->width);
		ipcbus_write_key(writer,"height");ipcbus_write_int(writer,window->height);
		ipcbus_write_key(writer,"border");ipcbus_write_int(writer,window->border_width);
		ipcbus_write_key(writer,"format");ipcbus_write_int(writer,window->format);
		ipcbus_write_key(writer,"opacity");ipcbus_write_int(writer,window->opacity);
		ipcbus_write_key(writer,"generation");ipcbus_write_int(writer,wm_test_generation);
		ipcbus_write_key(writer,"capabilities");
		ipcbus_write_int(writer,wm_test_capabilities[index]?:7);
		ipcbus_write_key(writer,"frame");ipcbus_write_int(writer,(int64_t)(window->frame?:1U));
		if(window->activity)wm_test_put_int(writer,"activity",window->activity);
		ipcbus_write_key(writer,"title");
		ipcbus_write_string(writer,window->title[0]?window->title:"mock");
		ipcbus_write_key(writer,"visible");ipcbus_write_bool(writer,(window->flags&WINDOW_STATE_VISIBLE)!=0);
		ipcbus_write_key(writer,"focused");ipcbus_write_bool(writer,window->id==wm_test_focused_id);
		ipcbus_write_key(writer,"manager");ipcbus_write_bool(writer,(window->flags&WINDOW_STATE_MANAGER)!=0);
		wm_test_put_bool(writer,"opaque",(window->flags&WINDOW_STATE_OPAQUE)!=0);
		wm_test_put_bool(writer,"noKeyboardFocus",window->no_keyboard_focus);
		wm_mock_window_gestures(writer,window,wm_test_exclusions,wm_test_exclusion_count);
		return gui_window_answer_finish(answer);
	}
	if (!wm_test_window_fixture &&
		!strcmp(method, "ManagerWindow")) {
		uint32_t id=(uint32_t)wm_mock_number(args,"id");
		bool visible,focused,manager;
		if(!mock->windows_valid||
			(id!=mock->client.id&&id!=mock->frame.id)){errno=ENOENT;return -1;}
		window=id==mock->client.id?&mock->client:&mock->frame;
		writer=gui_window_answer_begin(answer);
		wm_test_put_int(writer,"index",window->index);
		wm_test_put_int(writer,"id",window->id);
		wm_test_put_int(writer,"client",window->client_id?:window->id);
		wm_test_put_int(writer,"desktop",window->desktop_id);
		wm_test_put_int(writer,"pid",window->owner_pid);
		wm_test_put_int(writer,"ownerTgid",window->owner_tgid);
		wm_test_put_int(writer,"ownerSid",window->owner_sid);
		wm_test_put_int(writer,"ownerUid",window->owner_uid);
		wm_test_put_int(writer,"ownerGid",window->owner_gid);
		wm_test_put_int(writer,"ownerBus",window->owner_bus);
		wm_test_put_int(writer,"birth",window->birth?:window->id);
		wm_test_put_int(writer,"x",window->x);
		wm_test_put_int(writer,"y",window->y);
		wm_test_put_int(writer,"z",window->z);
		wm_test_put_int(writer,"width",window->width);
		wm_test_put_int(writer,"height",window->height);
		wm_test_put_int(writer,"border",window->border_width);
		wm_test_put_int(writer,"format",window->format);
		wm_test_put_int(writer,"opacity",window->opacity);
		wm_test_put_int(writer,"generation",(int64_t)window->generation);
		wm_test_put_int(writer,"capabilities",window->capabilities);
		wm_test_put_int(writer,"frame",(int64_t)window->frame);
		ipcbus_write_key(writer,"title");
		ipcbus_write_string(writer,window->title[0]?window->title:"mock");
		visible=(window->flags&WINDOW_STATE_VISIBLE)!=0;
		focused=(window->flags&WINDOW_STATE_FOCUSED)!=0;
		manager=(window->flags&WINDOW_STATE_MANAGER)!=0;
		wm_test_put_bool(writer,"visible",visible);
		wm_test_put_bool(writer,"focused",focused);
		wm_test_put_bool(writer,"manager",manager);
		wm_test_put_bool(writer,"noKeyboardFocus",window->no_keyboard_focus);
		wm_mock_window_gestures(writer,window,NULL,0);
		return gui_window_answer_finish(answer);
	}
	if(!strcmp(method,"ManagerTouchpad")){
		if(wm_test_touchpad_fails){wm_test_touchpad_fails--;errno=EIO;return -1;}
		if(mock->count>=WM_TEST_ACTION_CAPACITY){errno=ENOSPC;return -1;}
		mock->actions[mock->count++]=(wm_action_record){
			.action=WM_TEST_TOUCHPAD,.value=(uint32_t)wm_mock_number(args,"grabbed"),
		};
		return 0;
	}
	if(strcmp(method,"ManagerAction"))return WINDOW_FAKE_UNHANDLED;
	if(mock->count>=WM_TEST_ACTION_CAPACITY){errno=ENOSPC;return -1;}
	record=&mock->actions[mock->count++];
	*record=(wm_action_record){
		.action=wm_mock_action_number(window_fake_arg_string(args,"action")),
		.id=(uint32_t)wm_mock_number(args,"id"),
		.x=wm_mock_number(args,"x"),
		.y=wm_mock_number(args,"y"),
		.width=(uint32_t)wm_mock_number(args,"width"),
		.height=(uint32_t)wm_mock_number(args,"height"),
	};
	value_key=record->action==WM_TEST_ACTIVATE?"desktop":record->action==WM_TEST_MOVE?"defer":
		record->action==WM_TEST_SET_DESKTOP?"desktop":record->action==WM_TEST_SET_VISIBLE?"visible":
		record->action==WM_TEST_INJECT_KEY?"code":record->action==WM_TEST_SET_BORDER?"argb":
		record->action==WM_TEST_SET_LOCKED?"locked":NULL;
	if(value_key)record->value=(uint32_t)wm_mock_number(args,value_key);
	if(mock->windows_valid&&record->id==mock->frame.id){
		if(record->action==WM_TEST_MOVE)
			mock->frame.x=record->x,mock->frame.y=record->y;
		else if(record->action==WM_TEST_RESIZE)
			mock->frame.width=record->width,mock->frame.height=record->height;
		else if(record->action==WM_TEST_SET_BORDER)
			mock->frame.border_width=record->width;
	}
	if(mock->windows_valid&&record->action==WM_TEST_SET_BORDER&&
		record->id==mock->client.id)
		mock->client.border_width=record->width;
	{
		int64_t birth=0;
		if(window_fake_arg_int(args,"birth",&birth)&&birth>0)
			mock->last_birth=(uint64_t)birth;
	}
	if(mock->expected_birth&&mock->last_birth!=mock->expected_birth){
		errno=ESTALE;
		return -1;
	}
	if(mock->reused_birth&&record->id==mock->client.id){
		if(mock->last_birth!=mock->client.birth){errno=ESTALE;return -1;}
		if(mock->client.birth==mock->reused_birth)mock->reused_actions++;
	}
	if(mock->sync_window&&record->id==mock->sync_info.id){
		if(record->action==WM_TEST_MOVE){
			mock->sync_info.x=record->x;
			mock->sync_info.y=record->y;
		}else if(record->action==WM_TEST_RESIZE){
			mock->sync_info.width=record->width;
			mock->sync_info.height=record->height;
		}
	}
	if(mock->stale_action_id&&record->id==mock->stale_action_id){
		errno=mock->stale_action_error?mock->stale_action_error:ENOENT;
		return -1;
	}
	if(mock->transient_failures&&record->action==mock->transient_action&&
		record->id==mock->transient_id){
		mock->transient_failures--;
		if(mock->reused_birth)mock->client.birth=mock->reused_birth;
		errno=mock->transient_error;
		return -1;
	}
	if(mock->fail_at&&mock->count==mock->fail_at){errno=EIO;return -1;}
	if(wm_test_window_fixture&&record->action==WM_TEST_SET_VISIBLE){
		for(uint32_t index=0;index<wm_test_window_count;index++)
			if(wm_test_windows[index].id==record->id){
				if(record->value)wm_test_windows[index].flags|=WINDOW_STATE_VISIBLE;
				else wm_test_windows[index].flags&=~WINDOW_STATE_VISIBLE;
				break;
			}
	}
	if(wm_test_window_fixture&&record->action==WM_TEST_ACTIVATE){
		for(uint32_t index=0;index<wm_test_window_count;index++)
			if(wm_test_windows[index].id==record->id&&(wm_test_windows[index].birth?:record->id)!=mock->last_birth){
				errno=ESTALE;
				return -1;
			}
		if(!wm_test_focus_stays)wm_test_focused_id=record->id;
	}
	if(wm_test_window_fixture&&record->action==WM_TEST_SET_LOCKED){
		uint64_t birth=0;
		for(uint32_t index=0;index<wm_test_window_count;index++)
			if(wm_test_windows[index].id==record->id)birth=wm_test_windows[index].birth;
		if(!birth||(!record->value&&wm_test_lock_birth&&wm_test_lock_birth!=birth)){
			errno=birth?ESTALE:ENOENT;
			return -1;
		}
		wm_test_lock_birth=record->value?birth:0;
	}
	return 0;
}

static void wm_mock_state_init(wm_state*state,wm_action_mock*mock){
	static window_fake output;
	window_fake_fini(&output);
	wm_test_lock_birth=0;
	memset(state,0,sizeof(*state));
	memset(mock,0,sizeof(*mock));
	window_fake_init(&output,800,600);
	output.caps.features|=WINDOW_FEATURE_MANAGER|WINDOW_FEATURE_MANAGER_SNAPSHOT|
		WINDOW_FEATURE_MANAGER_CAPTURE;
	output.hook=wm_mock_hook;
	output.hook_opaque=mock;
	mock->output=&output;
	state->fold_property=-1;
	gui_window_client_init(&state->manager);
	if(gui_window_client_set_ops(&state->manager,&window_fake_ops,&output)<0||
		gui_window_client_open(&state->manager,0)<0)abort();
}

static bool wm_mock_action(
	const wm_action_mock*mock,size_t index,uint32_t action,uint32_t id,
	uint32_t value
){
	return index<mock->count&&mock->actions[index].action==action&&
		mock->actions[index].id==id&&mock->actions[index].value==value;
}

static bool wm_mock_action_since(
	const wm_action_mock*mock,size_t first,uint32_t action,uint32_t id,
	uint32_t value
){
	for(size_t index=first;index<mock->count;index++)
		if(wm_mock_action(mock,index,action,id,value))return true;
	return false;
}

static bool wm_mock_move(
	const wm_action_mock*mock,size_t index,uint32_t id,int64_t x,int64_t y
){
	return index<mock->count&&
		mock->actions[index].action==WM_TEST_MOVE&&
		mock->actions[index].id==id&&mock->actions[index].x==x&&
		mock->actions[index].y==y;
}

static bool wm_mock_resize(
	const wm_action_mock*mock,size_t index,uint32_t id,
	uint32_t width,uint32_t height
){
	return index<mock->count&&
		mock->actions[index].action==WM_TEST_RESIZE&&
		mock->actions[index].id==id&&mock->actions[index].width==width&&
		mock->actions[index].height==height;
}

static bool wm_mock_mobile_geometry(
	const wm_action_mock*mock,const wm_state*state,uint32_t id
){
	uint32_t bottom=state->output_height>state->nav_h?
		state->output_height-state->nav_h:0;
	uint32_t height=bottom>state->status_h?
		bottom-state->status_h:0;
	bool resized=false,moved=false;

	for(size_t index=0;index<mock->count;index++){
		if(wm_mock_resize(mock,index,id,state->output_width,height))resized=true;
		if(wm_mock_move(mock,index,id,0,state->status_h))moved=true;
	}
	return resized&&moved;
}

static bool wm_mock_saw_resize(
	const wm_action_mock*mock,uint32_t id,uint32_t width,uint32_t height
){
	for(size_t index=0;index<mock->count;index++)
		if(wm_mock_resize(mock,index,id,width,height))return true;
	return false;
}

static void test_frame_capacity(void){
	static wm_state state={0};
	for(size_t index=0;index<64U;index++){
		check(wm_frame_reserve(&state,index+1U)==0,
			"frame table grows for every managed window");
		state.frames[index]=(wm_frame*)(uintptr_t)(index+1U);
		state.frame_count++;
	}
	check(state.frame_count==64U&&state.frame_capacity>=state.frame_count&&
		state.frames[0]==(wm_frame*)(uintptr_t)1U&&
		state.frames[63]==(wm_frame*)(uintptr_t)64U,
		"frame growth preserves every managed window record");
	errno=0;
	check(wm_frame_reserve(&state,SIZE_MAX)<0&&errno==EOVERFLOW&&
		state.frame_count==64U,
		"frame growth rejects an overflowing allocation");
	free(state.frames);
}

static void activity_value(ipcbus_writer*writer,int64_t timestamp){
	ipcbus_writer_init(writer,NULL,0);
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"timestamp");
	ipcbus_write_int(writer,timestamp);
	ipcbus_write_map_end(writer);
}

static void ime_value(
	ipcbus_writer*writer,uint32_t id,bool visible,bool touch,bool field,bool keyboard
){
	ipcbus_writer_init(writer,NULL,0);
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"id");
	ipcbus_write_int(writer,id);
	ipcbus_write_key(writer,"birth");
	ipcbus_write_int(writer,1);
	ipcbus_write_key(writer,"visible");
	ipcbus_write_bool(writer,visible);
	ipcbus_write_key(writer,"touch");
	ipcbus_write_bool(writer,touch);
	ipcbus_write_key(writer,"field");
	ipcbus_write_bool(writer,field);
	ipcbus_write_key(writer,"keyboard");
	ipcbus_write_bool(writer,keyboard);
	ipcbus_write_map_end(writer);
}

static uint64_t test_now_ms(void){
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return 0;
	return (uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
}

typedef struct ime_status_observation{
	unsigned count;
	bool armed;
	bool claimed;
	bool seen;
	bool touch;
	bool request_seen;
	bool request_touch;
}ime_status_observation;

static ime_status_observation*ime_test_observation;

void wm_ime_status_test_hook(bool touch){
	ime_status_observation*observation=ime_test_observation;
	bool expected=false;
	if(!observation||!__atomic_load_n(&observation->armed,__ATOMIC_ACQUIRE))return;
	__atomic_add_fetch(&observation->count,1,__ATOMIC_ACQ_REL);
	if(!__atomic_compare_exchange_n(
			&observation->claimed,&expected,true,false,
			__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE
		))return;
	__atomic_store_n(&observation->touch,touch,__ATOMIC_RELEASE);
	__atomic_store_n(&observation->seen,true,__ATOMIC_RELEASE);
}

void wm_ime_request_test_hook(bool requested){
	ime_status_observation*observation=ime_test_observation;
	if(!observation||!__atomic_load_n(&observation->armed,__ATOMIC_ACQUIRE))return;
	__atomic_store_n(&observation->request_touch,requested,__ATOMIC_RELEASE);
	__atomic_store_n(&observation->request_seen,true,__ATOMIC_RELEASE);
}

static void ime_status_changed(
	int bus,int watch,const ipcbus_message*message,void*userdata
){
	(void)bus,(void)watch;
	(void)message,(void)userdata;
}

static int test_ime_status_read(
	int bus,const char*path,gui_wm_ime_status*status
){
	ipcbus_result result={.timeout_ms=250};
	ipcbus_view value;
	int64_t id,birth=0;
	if(!status||ipcbus_read_property(bus,path,"ImeStatus",&result)<0)return -1;
	value=result.value;
	if(!ipcbus_view_int(ipcbus_view_get(value,"id"),&id)||id<0||id>UINT32_MAX||
		(ipcbus_view_get(value,"birth").at&&
			(!ipcbus_view_int(ipcbus_view_get(value,"birth"),&birth)||birth<0))||
		!ipcbus_view_bool(ipcbus_view_get(value,"visible"),&status->visible)){
		ipcbus_result_release(bus,&result);
		*status=(gui_wm_ime_status){0};
		errno=EPROTO;
		return -1;
	}
	(void)ipcbus_view_bool(ipcbus_view_get(value,"touch"),&status->touch);
	if(!ipcbus_view_bool(ipcbus_view_get(value,"field"),&status->field))
		status->field=status->visible;
	(void)ipcbus_view_bool(ipcbus_view_get(value,"keyboard"),&status->keyboard);
	ipcbus_result_release(bus,&result);
	status->window_id=(uint32_t)id;
	status->birth=(uint64_t)birth;
	return 0;
}

static int test_ime_show_call(int bus,const char*path,uint32_t id){
	ipcbus_writer writer;
	ipcbus_result result={.timeout_ms=2000};
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");
	ipcbus_write_int(&writer,id);
	ipcbus_write_map_end(&writer);
	r=ipcbus_call_method_writer(bus,path,"ImeShow",&writer,&result);
	if(r==0&&result.status<0){errno=-result.status;r=-1;}
	if(r==0||result.value.at)ipcbus_result_release(bus,&result);
	return r;
}

static void*ime_property_dispatch(void*opaque){
	wm_state*state=opaque;
	while(__atomic_load_n(&state->running,__ATOMIC_ACQUIRE)){
		(void)wm_state_step(state,0);
		usleep(1000);
	}
	return NULL;
}

static __attribute__((noinline)) void test_ime_status_live_property(void){
	static wm_state state;
	static wm_action_mock mock;
	static ime_status_observation observation;
	char path[64];
	gui_wm_ime_status status={0};
	pthread_t dispatcher;
	pid_t requester=0;
	uint64_t deadline;
	uint64_t started;
	uint64_t client_bus;
	int request_bus=-1;
	int observer_bus=-1;
	int watch=-1;
	int dispatched;
	snprintf(path,sizeof(path),"/test/wm-live-ime-%d",getpid());
	wm_mock_state_init(&state,&mock);
	snprintf(state.bus_path,sizeof(state.bus_path),"%s",path);
	state.bus=state.changed_channel=state.workarea_property=
		state.activity_property=state.ime_property=-1;
	if(wm_bus_open(&state)!=0){
		check(false,"live IME fixture opens the real WM bus methods");
		gui_window_client_close(&state.manager);
		return;
	}
	if((request_bus=ipcbus_create())<0||
		(client_bus=ipcbus_bus_id(request_bus))==0||
		(observer_bus=ipcbus_create())<0){
		check(false,"live IME fixture opens its caller bus");
		if(request_bus>=0)ipcbus_destroy(request_bus);
		if(observer_bus>=0)ipcbus_destroy(observer_bus);
		wm_state_close(&state);
		return;
	}
	wm_test_window_fixture=true;
	wm_test_window_count=2;
	wm_test_focused_id=55;
	state.output_width=800;
	state.output_height=600;
	wm_test_windows[0]=(gui_window_manager_window){
		.id=7,.birth=1,.owner_pid=getpid(),.owner_tgid=getpid(),
		.owner_uid=getuid(),.owner_gid=getgid(),.owner_bus=client_bus,
		.desktop_id=0,.flags=WINDOW_STATE_VISIBLE,.role=WINDOW_ROLE_SHELL,
		.width=800,.height=600,.format=WINDOW_FORMAT_BGRA8888,
		.title="Desktop Shell",
	};
	wm_test_windows[1]=(gui_window_manager_window){
		.id=55,.birth=1,.owner_pid=getpid(),.owner_tgid=getpid(),
		.owner_uid=getuid(),.owner_gid=getgid(),.owner_bus=client_bus,
		.desktop_id=0,.flags=WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED,
		.width=800,.height=600,.format=WINDOW_FORMAT_BGRA8888,
		.title="IME target",
	};
	state.shell_window_id=7;
	state.shell_window_birth=1;
	state.shell_owner_pid=getpid();
	state.trust.shell_id=7;
	state.trust.shell_birth=1;
	state.trust.shell_tgid=getpid();
	state.trust.shell_gid=getgid();
	state.trust.shell_bus=client_bus;
	state.trust.shell_fd=pidfd_open(getpid(),0);
	state.trust.supervisor_tgid=getpid();
	state.trust.supervisor_fd=pidfd_open(state.trust.supervisor_tgid,0);
	state.running=true;
	memset(&observation,0,sizeof(observation));
	watch=ipcbus_watch_property(
		observer_bus,path,"ImeStatus",ime_status_changed,&observation
	);
	check(watch>=0,"watch the live ImeStatus property");
	(void)ipcbus_poll(observer_bus,0);
	dispatched=pthread_create(&dispatcher,NULL,ime_property_dispatch,&state)==0;
	check(dispatched,"live IME fixture dispatches its real WM methods");
	check(dispatched&&test_ime_show_call(request_bus,path,55)==0,
		"real WM publishes ImeStatus after ImeShow");
	(void)ipcbus_poll(observer_bus,0);
	check(dispatched&&test_ime_status_read(observer_bus,path,&status)==0&&
		status.window_id==55&&status.visible&&status.field&&
		status.touch==false,
		"cached ImeStatus is readable during the live WM update");
	while(ipcbus_poll(observer_bus,0)>0);
	__atomic_store_n(&state.running,false,__ATOMIC_RELEASE);
	if(dispatched)pthread_join(dispatcher,NULL);
	state.keyboards=1;
	wm_bus_ime_update(&state);
	if(watch>=0)ipcbus_close(watch);
	ipcbus_destroy(observer_bus);
	observer_bus=ipcbus_create();
	memset(&observation,0,sizeof(observation));
	watch=ipcbus_watch_property(
		observer_bus,path,"ImeStatus",ime_status_changed,&observation
	);
	check(observer_bus>=0&&watch>=0,"rearm the live ImeStatus watcher");
	{
		unsigned idle=0;
		while(observer_bus>=0&&idle<20U){
			if(ipcbus_poll(observer_bus,0)>0)idle=0;
			else idle++,usleep(1000);
		}
	}
	state.ime_shown_target=state.ime_target;
	state.ime_shown_birth=state.ime_target_birth;
	state.ime_shown_visible=true;
	state.ime_shown_touch=false;
	state.ime_shown_field=true;
	state.ime_shown_keyboard=true;
	state.ime_last_target=state.ime_target;
	state.ime_last_birth=state.ime_target_birth;
	started=test_now_ms();
	__atomic_store_n(&state.running,true,__ATOMIC_RELEASE);
	dispatched=pthread_create(&dispatcher,NULL,ime_property_dispatch,&state)==0;
	check(dispatched,"live IME fixture restarts its WM dispatcher");
	{
		int ready_pipe[2],go_pipe[2];
		struct{
			char ready;
			uint64_t bus;
		}handshake={0};
		int requested=false,child_status=0;
		char call_ready=0;
		bool child_done=false;
		uint64_t child_deadline=test_now_ms()+5000U;
		ready_pipe[0]=ready_pipe[1]=go_pipe[0]=go_pipe[1]=-1;
		if(!pipe(ready_pipe)&&!pipe(go_pipe)&&(requester=fork())==0){
			char ready_fd[16],go_fd[16];
			(void)close(ready_pipe[0]);
			(void)close(go_pipe[1]);
			if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_SERVICE,
				"test-role-service",0,0)<0)_exit(126);
			snprintf(ready_fd,sizeof(ready_fd),"%d",ready_pipe[1]);
			snprintf(go_fd,sizeof(go_fd),"%d",go_pipe[0]);
			{
				char*const args[]={
					"/bin/role-probe","--ime-request",path,
					ready_fd,go_fd,NULL,
				};
				execv(args[0],args);
			}
			_exit(127);
		}
		if(requester>0){
			(void)fcntl(ready_pipe[0],F_SETFL,O_NONBLOCK);
		}
		if(requester>0)for(size_t received=0;received<sizeof(handshake);){
			ssize_t n=read(
				ready_pipe[0],(char*)&handshake+received,
				sizeof(handshake)-received
			);
			if(n>0){received+=(size_t)n;continue;}
			if(n<0&&errno==EAGAIN){
				if(test_now_ms()>=child_deadline)break;
				usleep(1000);
				continue;
			}
			break;
		}
		if(requester>0&&handshake.ready=='r'&&handshake.bus){
			wm_test_windows[0].owner_pid=requester;
			wm_test_windows[0].owner_tgid=requester;
			wm_test_windows[0].owner_bus=handshake.bus;
			state.shell_window_id=7;
			state.shell_window_birth=1;
			state.shell_owner_pid=requester;
			state.trust.shell_tgid=requester;
			state.trust.shell_bus=handshake.bus;
			state.trust.shell_gid=getgid();
			if(state.trust.shell_fd>=0)close(state.trust.shell_fd);
			state.trust.shell_fd=pidfd_open(requester,0);
			(void)write(go_pipe[1],"g",1);
			while(test_now_ms()<child_deadline&&call_ready!='c'){
				ssize_t n=read(ready_pipe[0],&call_ready,1);
				if(n==1)break;
				if(n<0&&errno==EAGAIN){usleep(1000);continue;}
				break;
			}
			if(call_ready=='c'){
				unsigned idle=0;
				while(idle<20U){
					if(ipcbus_poll(observer_bus,0)>0)idle=0;
					else idle++,usleep(1000);
				}
				__atomic_store_n(&observation.claimed,false,__ATOMIC_RELEASE);
				__atomic_store_n(&observation.count,0,__ATOMIC_RELEASE);
				__atomic_store_n(&observation.seen,false,__ATOMIC_RELEASE);
				ime_test_observation=&observation;
				__atomic_store_n(&observation.armed,true,__ATOMIC_RELEASE);
				started=test_now_ms();
				deadline=started+250U;
				(void)write(go_pipe[1],"g",1);
				requested=true;
			}
		}
		(void)close(ready_pipe[0]);
		(void)close(ready_pipe[1]);
		(void)close(go_pipe[0]);
		(void)close(go_pipe[1]);
		check(requested,"real ImeRequest runs on its service bus");
		while(requested&&!__atomic_load_n(&observation.seen,__ATOMIC_ACQUIRE)&&
			test_now_ms()<deadline){
			(void)ipcbus_poll(observer_bus,0);
			usleep(1000);
		}
		check(__atomic_load_n(&observation.seen,__ATOMIC_ACQUIRE)&&
			__atomic_load_n(&observation.touch,__ATOMIC_ACQUIRE),
			"the first ImeRequest status event includes touch=true");
		check(__atomic_load_n(&observation.request_seen,__ATOMIC_ACQUIRE)&&
			__atomic_load_n(&observation.request_touch,__ATOMIC_ACQUIRE),
			"ImeRequest sets request state before publishing status");
		while(requested&&!child_done&&test_now_ms()<deadline){
			(void)ipcbus_poll(observer_bus,0);
			if(waitpid(requester,&child_status,WNOHANG)==requester)child_done=true;
			usleep(1000);
		}
		if(requested&&!child_done){
			(void)waitpid(requester,&child_status,0);
			child_done=true;
		}
		while(ipcbus_poll(observer_bus,0)>0);
		check(requested&&child_done&&WIFEXITED(child_status)&&
			WEXITSTATUS(child_status)==0,
			"ImeRequest completes through the live WM method");
		check(__atomic_load_n(&observation.count,__ATOMIC_ACQUIRE)==1,
			"ImeRequest publishes one ImeStatus value");
		check(test_ime_status_read(observer_bus,path,&status)==0&&status.visible&&
			status.field&&status.touch&&test_now_ms()-started<250U,
			"ImeRequest leaves the cached status readable within 250 ms");
	}
	ime_test_observation=NULL;
	__atomic_store_n(&state.running,false,__ATOMIC_RELEASE);
	if(dispatched)pthread_join(dispatcher,NULL);
	if(watch>=0)ipcbus_close(watch);
	if(observer_bus>=0)ipcbus_destroy(observer_bus);
	if(request_bus>=0)ipcbus_destroy(request_bus);
	wm_test_window_fixture=false;
	wm_state_close(&state);
}

typedef struct wm_blocked_status_call{
	wm_state*state;
	int result;
}wm_blocked_status_call;

static void*wm_blocked_status(void*opaque){
	wm_blocked_status_call*call=opaque;
	gui_window_manager_status status;
	call->result=gui_window_client_manager_status(&call->state->manager,&status);
	return NULL;
}

static void test_ime_status_blocked_owner(void){
	static wm_state state;
	static wm_action_mock mock;
	char path[64];
	gui_wm_ime_status status={0};
	wm_blocked_status_call list={0};
	pthread_t list_thread;
	bool have_list=false,entered=false;
	uint64_t deadline;
	snprintf(path,sizeof(path),"/test/wm-blocked-ime-%d",getpid());
	wm_mock_state_init(&state,&mock);
	list.state=&state;
	state.output_check_ms=UINT64_MAX;
	snprintf(state.bus_path,sizeof(state.bus_path),"%s",path);
	state.bus=state.changed_channel=state.workarea_property=
		state.activity_property=state.ime_property=-1;
	if(wm_bus_open(&state)!=0){
		check(false,"blocked-owner fixture opens the WM bus");
		gui_window_client_close(&state.manager);
		return;
	}
	state.ime_visible=true;
	state.ime_target=55;
	wm_bus_ime_update(&state);
	check(gui_wm_client_ime_status(path,&status)==0&&status.window_id==55,
		"blocked-owner fixture publishes its IME property");
	__atomic_store_n(&wm_status_entered,0,__ATOMIC_RELEASE);
	__atomic_store_n(&wm_status_blocked,1,__ATOMIC_RELEASE);
	have_list=pthread_create(&list_thread,NULL,wm_blocked_status,&list)==0;
	deadline=test_now_ms()+500U;
	while(have_list&&!__atomic_load_n(&wm_status_entered,__ATOMIC_ACQUIRE)&&
		test_now_ms()<deadline)usleep(1000);
	entered=__atomic_load_n(&wm_status_entered,__ATOMIC_ACQUIRE)!=0;
	check(entered,"ManagerStatus reaches the blocked owner fixture");
	if(entered){
		uint64_t started=test_now_ms();
		check(gui_wm_client_ime_status(path,&status)==0&&status.window_id==55&&
			test_now_ms()-started<250U,
			"ImeStatus remains readable while ManagerStatus is blocked");
	}
	__atomic_store_n(&wm_status_blocked,0,__ATOMIC_RELEASE);
	if(have_list)pthread_join(list_thread,NULL);
	check(have_list&&list.result==0,
		"the blocked manager status request completes after release");
	if(entered){
		state.keyboards=1;
		state.ime_requested=true;
		wm_bus_ime_update(&state);
		check(gui_wm_client_ime_status(path,&status)==0&&status.touch,
			"the queued IME request updates the cached property after release");
	}
	wm_state_close(&state);
}

static void test_ime_status_property(void){
	char path[64];
	gui_wm_ime_status status={0};
	ipcbus_writer writer;
	ipcbus_result result={.timeout_ms=250};
	int64_t id,birth;
	bool read,valid;
	int owner=ipcbus_create();
	check(owner>=0,"open the IME snapshot owner");
	if(owner<0)return;
	snprintf(path,sizeof(path),"/test/wm-ime-%d",getpid());
	ime_value(&writer,23,true,false,true,true);
	int property=ipcbus_create_property_writer(
		owner,path,"ImeStatus",IPCBUS_PROP_READONLY,&writer,NULL,NULL
	);
	ipcbus_writer_fini(&writer);
	check(property>=0,"publish a cached read-only IME snapshot");
	if(property<0)goto out;
	read=ipcbus_read_property(owner,path,"ImeStatus",&result)==0;
	valid=read&&ipcbus_view_int(ipcbus_view_get(result.value,"id"),&id)&&
		ipcbus_view_int(ipcbus_view_get(result.value,"birth"),&birth)&&
		ipcbus_view_bool(ipcbus_view_get(result.value,"visible"),&status.visible)&&
		ipcbus_view_bool(ipcbus_view_get(result.value,"field"),&status.field)&&
		ipcbus_view_bool(ipcbus_view_get(result.value,"keyboard"),&status.keyboard)&&
		!status.touch&&id==23&&birth==1;
	if(read)ipcbus_result_release(owner,&result);
	check(valid,
		"IME status reads finish without polling the manager's bus");
	ime_value(&writer,37,false,true,false,false);
	check(ipcbus_property_set_writer(property,&writer)==0,"update the IME snapshot");
	ipcbus_writer_fini(&writer);
	status=(gui_wm_ime_status){0};
	read=ipcbus_read_property(owner,path,"ImeStatus",&result)==0;
	valid=read&&ipcbus_view_int(ipcbus_view_get(result.value,"id"),&id)&&id==37&&
		ipcbus_view_bool(ipcbus_view_get(result.value,"touch"),&status.touch)&&status.touch&&
		!status.visible&&!status.field&&!status.keyboard;
	if(read)ipcbus_result_release(owner,&result);
	check(valid,
		"IME readers observe the latest cached snapshot");
out:
	(void)ipcbus_destroy(owner);
}

static void test_activity_property(void){
	char path[64];
	ipcbus_writer writer;
	uint64_t timestamp=0;
	int owner=ipcbus_create();
	check(owner>=0,"open the activity snapshot owner");
	if(owner<0)return;
	snprintf(path,sizeof(path),"/test/wm-activity-%d",getpid());
	activity_value(&writer,123);
	int property=ipcbus_create_property_writer(owner,path,"Activity",IPCBUS_PROP_READONLY,&writer,NULL,NULL);
	ipcbus_writer_fini(&writer);
	check(property>=0,"publish a cached read-only activity snapshot");
	if(property<0)goto out;
	check(gui_wm_client_activity_status(path,&timestamp)==0&&timestamp==123,
		"activity reads finish without polling the manager's bus");
	activity_value(&writer,987);
	check(ipcbus_property_set_writer(property,&writer)==0,"update both activity counters together");
	ipcbus_writer_fini(&writer);
	check(gui_wm_client_activity_status(path,&timestamp)==0&&timestamp==987,
		"activity readers observe the latest cached snapshot");
	activity_value(&writer,-1);
	check(ipcbus_property_set_writer(property,&writer)==0,"publish malformed activity for validation");
	ipcbus_writer_fini(&writer);
	errno=0;
	check(gui_wm_client_activity_status(path,&timestamp)<0&&errno==EPROTO&&!timestamp,
		"malformed cached activity cannot escape to callers");
out:
	(void)ipcbus_destroy(owner);
}

static void test_ime_layout_sync(void){
	static wm_state state;
	static wm_action_mock mock;
	int result;

	wm_test_window_fixture=true;
	wm_test_window_count=2;
	wm_test_windows[0]=(gui_window_manager_window){
		.id=11,.birth=1,.flags=WINDOW_STATE_VISIBLE,
		.x=0,.y=100,.width=480,.height=300,
		.format=WINDOW_FORMAT_ARGB8888,
	};
	wm_test_windows[1]=(gui_window_manager_window){
		.id=12,.birth=2,.flags=WINDOW_STATE_VISIBLE,
		.x=0,.y=100,.width=480,.height=300,
		.format=WINDOW_FORMAT_ARGB8888,
	};
	wm_test_focused_id=12;
	wm_mock_state_init(&state,&mock);
	state.manager.manager_claimed=true;
	state.bus=ipcbus_create();
	if(state.bus<0)abort();
	shell_prefs_init(&state.prefs);
	state.output_width=480;
	state.output_height=800;
	state.form_factor=WINDOW_FORM_FACTOR_HANDHELD;
	state.mobile_layout=true;
	state.prefs.dpi=SHELL_PREFS_DPI_DEFAULT;
	state.ime_target=11;
	state.ime_target_birth=1;
	state.ime_target_active=true;
	state.ime_visible=true;
	state.ime_requested=true;
	state.ime_h=220;
	wm_state_apply_layout(&state);
	result=wm_sync_all(&state);
	check(result==0&&
		!state.ime_target_active&&!state.ime_visible&&!state.ime_requested&&
		!state.ime_h&&wm_mock_mobile_geometry(&mock,&state,11),
		"production focus sync clears the IME inset and restores app geometry");
	ipcbus_destroy(state.bus);

	wm_mock_state_init(&state,&mock);
	state.manager.manager_claimed=true;
	state.bus=ipcbus_create();
	if(state.bus<0)abort();
	wm_test_window_count=1;
	wm_test_windows[0]=(gui_window_manager_window){
		.id=11,.birth=1,.flags=WINDOW_STATE_VISIBLE,
		.x=0,.y=100,.width=480,.height=300,
		.format=WINDOW_FORMAT_ARGB8888,
	};
	wm_test_focused_id=11;
	state.output_width=480;
	state.output_height=800;
	state.form_factor=WINDOW_FORM_FACTOR_HANDHELD;
	state.mobile_layout=true;
	state.prefs.dpi=SHELL_PREFS_DPI_DEFAULT;
	state.ime_target=11;
	state.ime_target_birth=1;
	state.ime_target_active=true;
	state.ime_visible=true;
	state.ime_requested=true;
	state.ime_h=220;
	state.ime_window_id=88;
	state.ime_window_birth=88;
	wm_state_apply_layout(&state);
	result=wm_sync_all(&state);
	check(result==0&&
		!state.ime_window_id&&!state.ime_target_active&&!state.ime_visible&&
		!state.ime_h&&wm_mock_mobile_geometry(&mock,&state,11),
		"production surface removal clears the IME inset and restores app geometry");
	ipcbus_destroy(state.bus);

	wm_mock_state_init(&state,&mock);
	state.manager.manager_claimed=true;
	state.bus=ipcbus_create();
	if(state.bus<0)abort();
	wm_test_window_count=1;
	wm_test_windows[0]=(gui_window_manager_window){
		.id=12,.birth=2,.flags=WINDOW_STATE_VISIBLE,
		.x=0,.y=100,.width=480,.height=300,
		.format=WINDOW_FORMAT_ARGB8888,
	};
	wm_test_focused_id=11;
	state.output_width=480;
	state.output_height=800;
	state.form_factor=WINDOW_FORM_FACTOR_HANDHELD;
	state.mobile_layout=true;
	state.prefs.dpi=SHELL_PREFS_DPI_DEFAULT;
	state.ime_target=11;
	state.ime_target_birth=1;
	state.ime_target_active=true;
	state.ime_visible=true;
	state.ime_requested=true;
	state.ime_h=220;
	wm_state_apply_layout(&state);
	result=wm_sync_all(&state);
	check(result==0&&!state.ime_target&&
		!state.ime_target_active&&!state.ime_visible&&!state.ime_h&&
		wm_mock_mobile_geometry(&mock,&state,12),
		"production target removal clears the IME inset and restores app geometry");
	ipcbus_destroy(state.bus);
	wm_test_window_fixture=false;
}

static void test_navigation_schema(void){
	char path[64];
	ipcbus_writer writer;
	gui_wm_navigation_state state;
	int owner=ipcbus_create();
	check(owner>=0,"open the navigation schema owner");
	if(owner<0)return;
	snprintf(path,sizeof(path),"/test/wm-navigation-%d",getpid());
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"schema");ipcbus_write_int(&writer,2);
	ipcbus_write_key(&writer,"epoch");ipcbus_write_int(&writer,4);
	ipcbus_write_key(&writer,"revision");ipcbus_write_int(&writer,9);
	ipcbus_write_key(&writer,"action");ipcbus_write_int(&writer,0);
	ipcbus_write_key(&writer,"window");ipcbus_write_int(&writer,0);
	ipcbus_write_key(&writer,"changes");ipcbus_write_int(&writer,0);
	ipcbus_write_key(&writer,"mode");ipcbus_write_string(&writer,"buttons");
	ipcbus_write_key(&writer,"immersive");ipcbus_write_bool(&writer,false);
	ipcbus_write_key(&writer,"handleVisible");ipcbus_write_bool(&writer,true);
	ipcbus_write_key(&writer,"backHandler");ipcbus_write_bool(&writer,false);
	ipcbus_write_map_end(&writer);
	int property=ipcbus_create_property_writer(owner,path,"NavigationState",
		IPCBUS_PROP_READONLY,&writer,NULL,NULL);
	ipcbus_writer_fini(&writer);
	errno=0;
	check(property>=0&&gui_wm_client_navigation_state(path,&state)<0&&errno==EPROTO,
		"a newer NavigationState schema is rejected instead of decoded");
	(void)ipcbus_destroy(owner);
}

static void test_back_timeout_target(void){
	static wm_state state;
	wm_gesture_extra extra={
		.back_waiting=true,.back_wait_gesture=9,.back_wait_revision=4,
		.back_wait_edge=WINDOW_GESTURE_EDGE_LEFT,.back_wait_window=77,
		.back_wait_deadline_ms=1,
	};
	static wm_action_mock mock;
	wm_mock_state_init(&state,&mock);
	state.manager.manager_claimed=true;
	state.gesture_extra=&extra;
	wm_test_back_window=0;
	wm_gesture_back_timeout(&state);
	check(mock.back_count==1,
		"Back timeout sends a terminal callback to its waiting window");
	check(wm_test_back_window==77,
		"Back timeout cancels the original window after focus changes");
	wm_test_window_fixture=false;
}

enum{
	WM_TEST_NOTICE_BEGIN,
	WM_TEST_NOTICE_UPDATE,
	WM_TEST_NOTICE_END,
};

static struct window_event gesture_notice(
	uint32_t kind,uint32_t contact,uint64_t timestamp,int64_t x,
	uint64_t gesture,uint64_t revision,uint32_t window
){
	return (struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_GESTURE,
		.window_id=window,
		.gesture={
			.gesture=gesture,.schema=1,.revision=revision,
			.timestamp_ms=timestamp,.global_x=x,.global_y=1200,
			.kind=kind,.slot=1,.source_kind=WINDOW_INPUT_SOURCE_TOUCHSCREEN,
			.contact_type=contact,
		},
	};
}

static void test_gesture_claim_ealready(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_gesture_config config;
	wm_gesture_state*gesture;
	struct window_event event;
	wm_mock_state_init(&state,&mock);
	state.manager.manager_claimed=true;
	wm_test_window_fixture=true;
	wm_test_window_count=1;
	wm_test_windows[0]=(gui_window_manager_window){
		.id=88,.flags=WINDOW_STATE_VISIBLE,.desktop_id=1,.width=600,
		.height=1000,.opacity=220,.navigation_revision=1,
		.navigation_back_handler=true,
	};
	gesture=wm_gesture_state_get(&state,true);
	wm_gesture_config_default(&config,1080,2400,160);
	config.nav=SHELL_PREFS_NAV_GESTURES;
	check(gesture&&wm_gesture_init(gesture,&config)==0,
		"claim retry test initializes the gesture stream");
	mock.resolve_ealready_after=1;
	event=gesture_notice(WM_TEST_NOTICE_BEGIN,WINDOW_GESTURE_CONTACT_DOWN,
		1,3,41,1,88);
	check(wm_handle_gesture_notice(&state,&event)==0&&gesture->active,
		"a predictive Back begin reaches the manager claim path");
	event=gesture_notice(WM_TEST_NOTICE_UPDATE,WINDOW_GESTURE_CONTACT_MOTION,
		2,90,41,1,88);
	check(wm_handle_gesture_notice(&state,&event)==0&&gesture->active&&
		mock.resolve_calls==1,
		"the first predictive progress claim succeeds");
	event=gesture_notice(WM_TEST_NOTICE_UPDATE,WINDOW_GESTURE_CONTACT_MOTION,
		3,120,41,1,88);
	check(wm_handle_gesture_notice(&state,&event)==0&&gesture->active&&
		mock.resolve_calls==2,
		"EALREADY on a repeated claim keeps the valid Back stream alive");
	event=gesture_notice(WM_TEST_NOTICE_END,WINDOW_GESTURE_CONTACT_UP,
		4,130,41,1,88);
	check(wm_handle_gesture_notice(&state,&event)==0&&mock.resolve_calls==3,
		"a repeated-claim stream still reaches its terminal commit");
	wm_test_window_fixture=false;
}

static void test_back_begin_serialization(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_gesture_config config;
	wm_gesture_state*gesture;
	wm_gesture_extra extra={
		.back_id=77,.back_opacity=200,.back_opacity_valid=true,
		.back_waiting=true,.back_wait_gesture=9,.back_wait_revision=4,
		.back_wait_edge=WINDOW_GESTURE_EDGE_LEFT,.back_wait_window=77,
	};
	struct window_event event;
	wm_mock_state_init(&state,&mock);
	state.manager.manager_claimed=true;
	state.gesture_extra=&extra;
	wm_test_window_fixture=true;
	wm_test_window_count=2;
	wm_test_windows[0]=(gui_window_manager_window){
		.id=77,.flags=WINDOW_STATE_VISIBLE,.desktop_id=1,.width=600,
		.height=1000,.opacity=200,.navigation_revision=4,
		.navigation_back_handler=true,
	};
	wm_test_windows[1]=(gui_window_manager_window){
		.id=88,.flags=WINDOW_STATE_VISIBLE,.desktop_id=1,.width=600,
		.height=1000,.opacity=220,.navigation_revision=5,
		.navigation_back_handler=true,
	};
	gesture=wm_gesture_state_get(&state,true);
	wm_gesture_config_default(&config,1080,2400,160);
	config.nav=SHELL_PREFS_NAV_GESTURES;
	(void)wm_gesture_init(gesture,&config);
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,1,3,1200,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	event.window_id=88;
	check(wm_handle_gesture(&state,&event)>=0,
		"a second Back begin is accepted by the manager");
	check(extra.back_wait_gesture==1&&extra.back_wait_window==88,
		"a second Back begin captures its own completion target");
	check(mock.back_count>=2&&mock.backs[0].window==77&&
		mock.backs[0].action==WINDOW_GESTURE_ACTION_BACK_CANCEL&&
		mock.backs[1].window==88&&
		mock.backs[1].action==WINDOW_GESTURE_ACTION_BACK_BEGIN,
		"a second Back begin drains the old completion window before capture");
	wm_test_window_fixture=false;
}

static void test_activity_tracking(void){
	static wm_state state={0};
	struct window_event event={
		.type=WINDOW_EVENT_KEYBOARD_KEY,
		.flags=WINDOW_EVENT_GLOBAL,
		.input={.timestamp_ms=100,.input_value=0},
	};
	check(sizeof(struct wm_snapshot_info)==64,
		"window snapshots keep a fixed versioned IPC payload");
	wm_state_note_activity(&state,&event);
	check(!state.last_activity_ms,"key releases do not advance global activity");
	event.input.input_value=1;
	event.flags=0;
	wm_state_note_activity(&state,&event);
	check(!state.last_activity_ms,"target-only input does not duplicate seat activity");
	event.flags=WINDOW_EVENT_GLOBAL;
	wm_state_note_activity(&state,&event);
	check(state.last_activity_ms==100,"global key presses advance seat activity");
	event.type=WINDOW_EVENT_POINTER_MOTION;
	event.input.timestamp_ms=90;
	wm_state_note_activity(&state,&event);
	check(state.last_activity_ms==100,
		"out-of-order global input cannot move seat activity backwards");
	event.type=WINDOW_EVENT_TOUCH_UP;
	event.input.timestamp_ms=300;
	wm_state_note_activity(&state,&event);
	check(state.last_activity_ms==300,
		"newer global touch input advances seat activity");
	event.type=WINDOW_EVENT_TOUCH_CANCEL;
	event.input.timestamp_ms=400;
	wm_state_note_activity(&state,&event);
	check(state.last_activity_ms==300,
		"global cancellation events do not extend idle time");
}

static void test_idle_poll_policy(void){
	static wm_state state={0};
	wm_frame frame={0};
	wm_frame*frames[]={&frame};
	check(wm_state_poll_timeout(&state,-1)==-1,
		"an idle window manager blocks until an event arrives");
	check(wm_state_poll_timeout(&state,0)==0&&
		wm_state_poll_timeout(&state,250)==250,
		"explicit window manager poll timeouts are preserved");
	state.show_count=1;
	check(wm_state_poll_timeout(&state,-1)==0&&wm_state_poll_timeout(&state,250)==0,
		"queued shows progress without waiting for another input event");
	state.show_count=0;
	state.cursor_restack_pending=true;
	check(wm_state_poll_timeout(&state,-1)==16,
		"a deferred cursor raise retains bounded retry polling");
	state.cursor_restack_pending=false;
	state.frames=frames;
	state.frame_count=1;
	frame.alive=true;
	frame.window=(aux_lv_window*)(uintptr_t)1;
	frame.chrome_pending=true;
	check(wm_state_poll_timeout(&state,-1)==16,
		"pending titlebar damage retains bounded retry polling");
	frame.activate_on_show=true;
	check(wm_state_poll_timeout(&state,-1)==16,
		"a window waiting for its first buffer retains bounded activation polling");
	frame.alive=false;
	check(wm_state_poll_timeout(&state,-1)==-1,
		"dead titlebars cannot keep the window manager polling");
}

static void test_deferred_frame_activation(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_frame frame={
		.alive=true,.visible=false,
		.client_id=11,.frame_id=22,.client_birth=1,.frame_birth=2,
		.client_x=0,.client_y=72,.client_width=400,.client_height=300,
		.client_border_width=WM_BORDER_WIDTH,.title="Client",
	};
	wm_frame*frames[]={&frame};
	wm_mock_state_init(&state,&mock);
	state.manager.caps.features|=WINDOW_FEATURE_DESKTOPS;
	state.frames=frames;state.frame_count=1;
	state.bus=-1;
	state.running=true;
	state.output_width=800;state.output_height=600;
	mock.windows_valid=true;
	mock.client=(gui_window_manager_window){
		.id=11,.birth=1,.desktop_id=1,.x=0,.y=72,.width=400,.height=300,
		.border_width=WM_BORDER_WIDTH,.opacity=UINT8_MAX,
		.format=WINDOW_FORMAT_ARGB8888,.flags=0,
		.title="Client",
	};
	mock.frame=(gui_window_manager_window){
		.id=22,.birth=2,.desktop_id=1,.x=0,.y=32,.width=404,.height=WM_TITLEBAR_HEIGHT,
		.opacity=UINT8_MAX-1U,.format=WINDOW_FORMAT_ARGB8888,
		.flags=0,.title="Window Frame",
	};
	mock.transient_action=WM_TEST_ACTIVATE;
	mock.transient_id=11;
	mock.transient_failures=1;
	mock.transient_error=ENOENT;
	check(wm_test_show_window(&state,11)==0&&frame.visible&&frame.activate_on_show&&
		!mock.transient_failures&&mock.count&&
		wm_mock_action(&mock,mock.count-1,WM_TEST_ACTIVATE,11,1),
		"Show retains a failed activation while the activity buffer is absent");
	check(wm_state_poll_timeout(&state,-1)==16,
		"a shown activity retries activation while it is not blocked");
	mock.transient_failures=0;
	size_t retry_start=mock.count;
	check(wm_state_step(&state,0)==0&&!frame.activate_on_show&&
		wm_mock_action_since(&mock,retry_start,WM_TEST_ACTIVATE,11,1),
		"the manager retries activation after the activity buffer is ready");
	check(wm_frame_set_visible(&state,&frame,false)==0,"hide the activity before desktop switch");
	mock.client.flags=WINDOW_STATE_VISIBLE;
	mock.transient_failures=1;mock.transient_error=ENOENT;
	check(wm_test_show_window(&state,11)==0&&frame.activate_on_show,
		"Show queues the activity activation before a desktop switch");
	mock.active_desktop=2;
	size_t actions=mock.count;
	check(wm_state_step(&state,0)==0&&!frame.activate_on_show&&
		mock.count==actions&&wm_state_poll_timeout(&state,-1)==-1,
		"a desktop switch cancels pending activation without stealing focus");
	mock.active_desktop=1;
	check(wm_frame_set_visible(&state,&frame,false)==0,"hide the activity before error retry");
	mock.client.flags=WINDOW_STATE_VISIBLE;
	mock.transient_failures=1;mock.transient_error=ENOENT;
	check(wm_test_show_window(&state,11)==0&&frame.activate_on_show,
		"Show queues the activity activation for the error retry");
	mock.transient_failures=1;mock.transient_error=EIO;
	check(wm_state_step(&state,0)==0&&
		!frame.activate_on_show&&wm_state_poll_timeout(&state,-1)==-1,
		"a non-retryable retry error does not create a polling loop");
	check(wm_frame_set_visible(&state,&frame,false)==0,"hide the activity before lock cancellation");
	mock.transient_failures=1;mock.transient_error=ENOENT;
	check(wm_test_show_window(&state,11)==0&&frame.activate_on_show,
		"Show queues the activity activation before lock cancellation");
	state.locked=true;state.lock_id=99;state.lock_return=(wm_window_ref){11,0};
	actions=mock.count;
	check(wm_state_poll_timeout(&state,-1)==-1,
		"a lock disables polling for a pending activation");
	check(wm_state_step(&state,0)==0&&!frame.activate_on_show&&
		mock.count==actions,
		"a lock cancels a pending activation without stealing focus");
	state.locked=false;state.lock_id=0;state.lock_return=(wm_window_ref){0};
	check(wm_state_step(&state,0)==0&&mock.count==actions,
		"unlocking does not replay a canceled activation over the return focus");
	check(wm_frame_set_visible(&state,&frame,false)==0,"hide the activity before modal cancellation");
	mock.transient_failures=1;mock.transient_error=ENOENT;
	check(wm_test_show_window(&state,11)==0&&frame.activate_on_show,
		"Show queues the activity activation before modal cancellation");
	state.modal_id=99;
	mock.stale_action_id=99;mock.stale_action_error=ENOENT;
	actions=mock.count;
	check(wm_state_poll_timeout(&state,-1)==-1,
		"a modal disables polling for a pending activation");
	check(wm_state_step(&state,0)==0&&!frame.activate_on_show&&
		mock.count==actions,
		"a modal cancels a pending activation without stealing focus");
	state.modal_id=0;mock.stale_action_id=0;
	mock.transient_action=WM_TEST_CLOSE;
	mock.transient_failures=3;mock.transient_error=EAGAIN;
	const struct window_event keys[]={
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,.window_id=11,
			.flags=WINDOW_EVENT_GLOBAL|WINDOW_EVENT_HAS_TARGET,
			.input={.input_code=KEY_LEFTMETA,.input_value=1}},
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,.window_id=11,
			.flags=WINDOW_EVENT_GLOBAL|WINDOW_EVENT_HAS_TARGET,
			.input={.input_code=KEY_Q,.input_value=1}},
	};
	mock.count=0;
	window_fake_events(mock.output,keys,2);
	check(wm_state_step(&state,0)==0&&!mock.transient_failures&&mock.count>=4&&
		wm_mock_action(&mock,3,WM_TEST_CLOSE,11,0),
		"a window busy with its input is asked again to close until it takes that");
	mock.transient_failures=1000;mock.transient_error=EBUSY;
	window_fake_events(mock.output,keys,2);
	check(wm_state_step(&state,0)==0&&mock.transient_failures<1000,
		"a shortcut the display refuses for now does not end the manager");
	mock.transient_failures=0;
}

static uint64_t wm_test_instances[2];

static int wm_test_app_lookup(pid_t pid,uint64_t*instance){
	*instance=pid==100?5U:pid==200?6U:0U;
	return 0;
}

static size_t wm_test_app_list(unsigned display,uint64_t above,uint64_t*instances,size_t capacity,uint64_t*left){
	size_t count=0;
	(void)display;
	*left=0;
	for(size_t index=0;index<2U;index++){
		uint64_t instance=wm_test_instances[index];
		if(instance<=above)continue;
		if(count<capacity)instances[count++]=instance;
		else if(instance>*left)*left=instance;
	}
	return count;
}

static void test_show_focus_admission(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_frame frame={
		.alive=true,.visible=false,
		.client_id=11,.frame_id=22,.client_birth=1,.frame_birth=2,
		.client_x=0,.client_y=72,.client_width=400,.client_height=300,
		.client_border_width=WM_BORDER_WIDTH,.title="Client",
	};
	wm_frame*frames[]={&frame};
	wm_mock_state_init(&state,&mock);
	state.frames=frames;state.frame_count=1;
	state.bus=-1;
	state.running=true;
	state.output_width=800;state.output_height=600;
	state.launch_focus.lookup=wm_test_app_lookup;
	state.launch_focus.list=wm_test_app_list;
	mock.windows_valid=true;
	mock.client=(gui_window_manager_window){
		.id=11,.birth=1,.owner_tgid=100,.desktop_id=1,.x=0,.y=72,.width=400,.height=300,
		.border_width=WM_BORDER_WIDTH,.opacity=UINT8_MAX,
		.format=WINDOW_FORMAT_ARGB8888,.title="Client",
	};
	mock.frame=(gui_window_manager_window){
		.id=22,.birth=2,.desktop_id=1,.x=0,.y=32,.width=404,.height=WM_TITLEBAR_HEIGHT,
		.opacity=UINT8_MAX-1U,.format=WINDOW_FORMAT_ARGB8888,.title="Window Frame",
	};
	/* Instance 5 was there before the manager started. */
	state.launch_focus.floor=5U;
	wm_test_instances[0]=5U,wm_test_instances[1]=0;
	check(wm_test_show_window(&state,11)==0&&frame.visible&&!frame.activate_on_show&&
		!wm_mock_action_since(&mock,0,WM_TEST_ACTIVATE,11,1),
		"a window shown from the background does not take the focus");
	check(wm_frame_set_visible(&state,&frame,false)==0,"hide the application before its launch");
	mock.client.flags=WINDOW_STATE_VISIBLE;
	state.launch_focus.floor=4U;
	size_t actions=mock.count;
	check(wm_test_show_window(&state,11)==0&&
		wm_mock_action_since(&mock,actions,WM_TEST_ACTIVATE,11,1),
		"the first window of a launch takes the focus");
	check(wm_frame_set_visible(&state,&frame,false)==0,"hide the launched application");
	mock.client.flags=WINDOW_STATE_VISIBLE;
	actions=mock.count;
	check(wm_test_show_window(&state,11)==0&&
		!wm_mock_action_since(&mock,actions,WM_TEST_ACTIVATE,11,1),
		"a launch gives the focus only once");
	check(wm_frame_set_visible(&state,&frame,false)==0,"hide the application before its next launch");
	mock.client.flags=WINDOW_STATE_VISIBLE;
	state.launch_focus.floor=4U;
	state.launch_focus.window=(wm_window_ref){0};
	/* First seen longer ago than a launch lasts, however its processes changed since. */
	state.launch_focus.launches[0]=(struct wm_launch){5U,wm_now_ms()-WM_LAUNCH_FOCUS_MS-1U};
	state.launch_focus.count=1;
	actions=mock.count;
	check(wm_test_show_window(&state,11)==0&&
		!wm_mock_action_since(&mock,actions,WM_TEST_ACTIVATE,11,1)&&
		state.launch_focus.floor==5U&&!state.launch_focus.count,
		"a launch ends a time after the manager first saw it");
	check(wm_frame_set_visible(&state,&frame,false)==0,"hide the application before the focus moves");
	mock.client.flags=WINDOW_STATE_VISIBLE;
	state.launch_focus.floor=4U;
	/* The titlebar's owner stands for another application the user goes to. */
	mock.frame.owner_tgid=200;
	wm_test_instances[1]=6U;
	state.frame_count=0;
	wm_test_focus_observe(&state,22,true);
	state.frame_count=1;
	actions=mock.count;
	check(state.launch_focus.floor==6U&&wm_test_show_window(&state,11)==0&&
		!wm_mock_action_since(&mock,actions,WM_TEST_ACTIVATE,11,1),
		"a launch the user left for another application does not take the focus");
	wm_test_instances[0]=wm_test_instances[1]=0;
	state.launch_focus.launches[0]=(struct wm_launch){7U,wm_now_ms()};
	state.launch_focus.count=1;
	state.launch_focus.focused=0;
	wm_test_focus_observe(&state,11,false);
	check(state.launch_focus.focused==5U&&state.launch_focus.count==1,
		"the manager's own focus change ends no launch");

	/* A system dialog over the application, then a click back on it. */
	mock.frame.owner_tgid=0;
	wm_test_instances[0]=7U,wm_test_instances[1]=0;
	state.frame_count=0;
	wm_test_focus_observe(&state,22,true);
	wm_test_focus_observe(&state,11,true);
	check(state.launch_focus.floor<7U&&state.launch_focus.count==1,
		"going back from a system dialog ends no launch");
	/* The same window as the desktop: leaving for it and coming back is the user's choice. */
	state.shell_window_id=22;
	wm_test_focus_observe(&state,22,true);
	wm_test_focus_observe(&state,11,true);
	check(state.launch_focus.floor==7U&&!state.launch_focus.count,
		"going back to an application from the desktop ends the launches");
	state.shell_window_id=0;

	/* The manager learns of an idle launch from the kernel, not from the first Show. */
	state.launch_focus.floor=4U;
	state.launch_focus.window=(wm_window_ref){0};
	state.launch_focus.focused=0;
	wm_test_instances[0]=5U;
	wm_test_cgroup_changed(&state);
	check(state.launch_focus.count==1&&state.launch_focus.launches[0].instance==5U,
		"a group event records the instance when it starts");
	state.launch_focus.launches[0].seen_ms-=WM_LAUNCH_FOCUS_MS+1U;
	state.frame_count=1;
	check(wm_frame_set_visible(&state,&frame,false)==0,"hide the application that stayed idle");
	mock.client.flags=WINDOW_STATE_VISIBLE;
	actions=mock.count;
	check(wm_test_show_window(&state,11)==0&&
		!wm_mock_action_since(&mock,actions,WM_TEST_ACTIVATE,11,1),
		"a first Show long after the start does not take the focus");

	/* The group event of a launch is lost in a full queue: it cannot be timed, so it takes no focus. */
	char path[64];
	snprintf(path,sizeof(path),"/test/window-manager/%d",(int)getpid());
	state.bus=ipcbus_create();
	int channel=ipcbus_create_channel(state.bus,path,"Events");
	wm_test_instances[0]=0;
	state.launch_focus.floor=4U;
	state.launch_focus.count=0;
	wm_launch_watch(&state,path);
	while(ipcbus_poll(state.bus,0)>0);
	for(unsigned sent=0;sent<512U;sent++)(void)ipcbus_send_channel(channel,NULL);
	wm_test_instances[0]=5U;
	check(channel>=0&&!state.launch_focus.degraded&&!state.launch_focus.count,
		"the launch has no record while its events wait");
	while(ipcbus_poll(state.bus,0)>0);
	check(state.launch_focus.floor==5U&&!state.launch_focus.count,
		"lost group events end the launches that cannot be timed");
	check(wm_frame_set_visible(&state,&frame,false)==0,"hide the application whose launch event was lost");
	mock.client.flags=WINDOW_STATE_VISIBLE;
	actions=mock.count;
	check(wm_test_show_window(&state,11)==0&&
		!wm_mock_action_since(&mock,actions,WM_TEST_ACTIVATE,11,1),
		"a first Show after lost events does not take the focus");
	ipcbus_destroy(state.bus);
	state.bus=-1;
}

/* The kernel refuses to place a window whose application is in a call of its own. */
static void test_show_busy_application(void){
	static const struct{
		uint32_t action;
		const char*what;
	}cases[]={
		{WM_TEST_RESIZE,"a frameless window is shown once its application lets it be sized"},
		{WM_TEST_MOVE,"a frameless window is shown once its application lets it be moved"},
	};
	for(size_t index=0;index<sizeof(cases)/sizeof(*cases);index++){
		static wm_state state;
		static wm_action_mock mock;
		wm_mock_state_init(&state,&mock);
		state.bus=-1;
		state.running=true;
		state.mobile_layout=true;
		state.output_width=800;state.output_height=600;
		state.launch_focus.lookup=wm_test_app_lookup;
		state.launch_focus.list=wm_test_app_list;
		mock.windows_valid=true;
		mock.client=(gui_window_manager_window){
			.id=11,.birth=1,.owner_tgid=100,.desktop_id=1,.x=0,.y=72,.width=400,.height=300,
			.opacity=UINT8_MAX,.format=WINDOW_FORMAT_ARGB8888,.title="Client",
		};
		mock.transient_action=cases[index].action;
		mock.transient_id=11;
		mock.transient_failures=3;
		mock.transient_error=EAGAIN;
		int shown=wm_test_show_window(&state,11);
		unsigned resized=0,moved=0;
		for(size_t action=0;action<mock.count;action++){
			const wm_action_record*record=&mock.actions[action];
			if(record->id!=11)continue;
			if(record->action==WM_TEST_RESIZE&&record->width==800&&record->height==600)resized++;
			if(record->action==WM_TEST_MOVE&&!record->x&&!record->y)moved++;
		}
		check(shown==0&&!mock.transient_failures&&
			resized==(cases[index].action==WM_TEST_RESIZE?4U:1U)&&
			moved==(cases[index].action==WM_TEST_MOVE?4U:1U)&&
			wm_mock_action_since(&mock,0,WM_TEST_SET_VISIBLE,11,1),cases[index].what);
	}
}

/* The refused window closes before the next try, and a new window gets its id. */
static void test_busy_window_id_reused(void){
	static const struct{
		uint32_t action;
		const char*what;
	}cases[]={
		{WM_TEST_SET_BORDER,"a window that got the id of a busy one keeps its border"},
		{WM_TEST_RESIZE,"a window that got the id of a busy one is not sized in its place"},
		{WM_TEST_MOVE,"a window that got the id of a busy one is not moved in its place"},
	};
	for(size_t index=0;index<sizeof(cases)/sizeof(*cases);index++){
		static wm_state state;
		static wm_action_mock mock;
		wm_mock_state_init(&state,&mock);
		state.bus=-1;
		state.running=true;
		state.mobile_layout=true;
		state.output_width=800;state.output_height=600;
		state.launch_focus.lookup=wm_test_app_lookup;
		state.launch_focus.list=wm_test_app_list;
		mock.windows_valid=true;
		mock.client=(gui_window_manager_window){
			.id=11,.birth=1,.owner_tgid=100,.desktop_id=1,.x=0,.y=72,.width=400,.height=300,
			.opacity=UINT8_MAX,.format=WINDOW_FORMAT_ARGB8888,.border_width=2,.title="Client",
		};
		mock.transient_action=cases[index].action;
		mock.transient_id=11;
		mock.transient_failures=1;
		mock.transient_error=EAGAIN;
		mock.reused_birth=2;
		errno=0;
		int shown=wm_test_show_window(&state,11);
		check(shown<0&&errno==ESTALE&&mock.client.birth==2&&!mock.reused_actions,cases[index].what);
	}
}

/* Only the display's own instances are listed, and the newest are kept. */
static void test_app_list(void){
	static const char*const groups[]={
		"/sys/fs/cgroup/system",
		"/sys/fs/cgroup/system/desktop-session",
		"/sys/fs/cgroup/system/desktop-session/90",
		"/sys/fs/cgroup/system/desktop-session/90/apps",
		"/sys/fs/cgroup/system/desktop-session/90/apps/4000000001",
		"/sys/fs/cgroup/system/desktop-session/90/apps/4000000002",
		"/sys/fs/cgroup/system/desktop-session/91",
		"/sys/fs/cgroup/system/desktop-session/91/apps",
		"/sys/fs/cgroup/system/desktop-session/91/apps/4000000003",
	};
	bool made[sizeof(groups)/sizeof(*groups)];
	uint64_t instance=0,left=0;
	for(size_t index=0;index<sizeof(groups)/sizeof(*groups);index++)
		made[index]=mkdir(groups[index],0755)==0;
	check(wm_app_list(90U,0,&instance,1,&left)==1&&instance==4000000002U&&left==4000000001U,
		"a full list keeps the display's newest instance and tells the newest left out");
	for(size_t index=sizeof(groups)/sizeof(*groups);index--;)
		if(made[index])(void)rmdir(groups[index]);
}

static void test_cursor_restack_contention(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_frame frame={.client_id=11,.frame_id=22};
	wm_mock_state_init(&state,&mock);
	state.cursor_id=33;
	mock.transient_action=WM_TEST_RAISE;
	mock.transient_id=33;
	mock.transient_failures=41;
	mock.transient_error=EBUSY;
	check(wm_restack_frame(&state,&frame)==0&&
		state.cursor_restack_pending&&mock.count==43,
		"exhausted transient cursor contention defers the raise without failing the manager");
	mock.transient_failures=0;
	check(wm_restack_frame(&state,&frame)==0&&
		!state.cursor_restack_pending&&mock.count==46,
		"a later frame synchronization completes the deferred cursor raise");
}

static void test_frameless_birth_pin(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_mock_state_init(&state,&mock);
	mock.expected_birth=7;
	check(wm_manager_restack_ref(&state,(wm_window_ref){33,7})==0&&
		mock.last_birth==7,
		"frameless manager actions carry the exact target birth");
	mock.expected_birth=8;
	errno=0;
	check(wm_manager_restack_ref(&state,(wm_window_ref){33,7})<0&&errno==ESTALE&&
		mock.last_birth==7,
		"an ID-reused frameless target rejects the stale manager action");
}

static void test_claim_restart_race(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_mock_state_init(&state,&mock);
	mock.claim_state=&state;
	mock.claim_busy=1;
	check(wm_claim_output(&state)==0&&mock.claim_calls==2&&
		state.manager_generation==7,
		"a restarted manager waits for the claim release event");
	mock.claim_calls=0;
	mock.claim_busy=3;
	check(wm_claim_output(&state)==0&&mock.claim_calls==4&&
		state.manager_generation==7,
		"a claim still busy after one release event waits for the next");
	mock.claim_calls=0;
	mock.claim_busy=WM_OUTPUT_BUSY_ROUNDS+2U;
	errno=0;
	check(wm_claim_output(&state)<0&&errno==EBUSY&&
		mock.claim_calls==WM_OUTPUT_BUSY_ROUNDS+1U,
		"a claim every release event leaves busy is reported after the rounds are spent");
	/* The open budget ends the wait for a release that never comes. */
	mock.claim_calls=0;
	mock.claim_busy=WM_OUTPUT_BUSY_ROUNDS+2U;
	mock.claim_state=NULL;
	state.bus=ipcbus_create();
	check(state.bus>=0,"the claim budget fixture has a bus to wait on");
	if(state.bus>=0){
		uint64_t began=wm_now_ms();
		state.open_deadline=began+150U;
		errno=0;
		check(wm_claim_output(&state)<0&&errno==ETIMEDOUT&&mock.claim_calls==1&&
			wm_now_ms()-began<WM_OUTPUT_EVENT_TIMEOUT_MS,
			"the open budget cuts the wait for a claim release short of its own timeout");
		ipcbus_destroy(state.bus);
		state.bus=-1;
	}
	state.open_deadline=0;
}

static void test_launcher_restack(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_frame frame={.client_id=11,.frame_id=22};
	wm_mock_state_init(&state,&mock);
	state.apps_launcher_id=44;
	state.cursor_id=33;
	check(wm_restack_frame(&state,&frame)==0&&mock.count==4&&
		wm_mock_action(&mock,0,WM_TEST_RAISE,11,0)&&
		wm_mock_action(&mock,1,WM_TEST_RAISE,22,0)&&
		wm_mock_action(&mock,2,WM_TEST_RAISE,44,0)&&
		wm_mock_action(&mock,3,WM_TEST_RAISE,33,0),
		"frame raises preserve the Apps launcher and pointer above ordinary windows");
	memset(&mock,0,sizeof(mock));
	mock.transient_action=WM_TEST_RAISE;
	mock.transient_id=44;
	mock.transient_failures=1;
	mock.transient_error=ENOENT;
	check(wm_restack_frame(&state,&frame)==0&&mock.count==4&&
		!state.apps_launcher_id&&!state.launcher_restack_pending,
		"a removed Apps launcher cannot poison later frame raises");
}

static void test_snapshot_capture(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_snapshot snapshot;
	wm_mock_state_init(&state,&mock);
	check(
		wm_snapshot_capture(&state,37,3,2,&snapshot)==0&&
			mock.snapshot_count==1&&mock.last_snapshot.id==37&&
			mock.last_snapshot.width==3&&mock.last_snapshot.height==2&&
			snapshot.info.version==WM_SNAPSHOT_VERSION&&
			snapshot.info.size==sizeof(snapshot.info)&&snapshot.info.window_id==37&&
			snapshot.info.format==WINDOW_FORMAT_BGRA8888&&
			snapshot.info.width==3&&snapshot.info.height==2&&snapshot.info.stride==12&&
			snapshot.info.frame==73&&snapshot.info.data_size==24&&
			snapshot.pixels&&snapshot.pixels[0]==0x6c&&snapshot.pixels[23]==0x6c,
		"window manager snapshots return owned BGRA pixels with fixed metadata"
	);
	wm_snapshot_release(&snapshot);
	check(!snapshot.pixels&&!snapshot.info.data_size,
		"window manager snapshot release clears owned storage");
	mock.snapshot_error=EBUSY;
	errno=0;
	check(
		wm_snapshot_capture(&state,37,3,2,&snapshot)<0&&errno==EBUSY&&
			mock.snapshot_count==2&&!snapshot.pixels,
		"window manager snapshots preserve transient surface contention errors"
	);
}

static void test_frame_state(void){
	static wm_state state={.output_width=1280,.output_height=720};
	wm_frame frame={.client_x=120,.client_y=140,.client_width=640,.client_height=400};
	wm_frame_geometry workspace;
	shell_prefs_set_ui_dpi(SHELL_PREFS_DPI_DEFAULT);
	int64_t fx,fy,cx,cy;
	uint32_t fw,fh;
	check(wm_frame_size_allows_decoration(
		WM_MIN_CLIENT_WIDTH,WM_MIN_CLIENT_HEIGHT
	)&&!wm_frame_size_allows_decoration(WM_MIN_CLIENT_WIDTH-1U,WM_MIN_CLIENT_HEIGHT)
		&&!wm_frame_size_allows_decoration(WM_MIN_CLIENT_WIDTH,WM_MIN_CLIENT_HEIGHT-1U),
		"window decoration policy leaves enough room for every titlebar control");
	{
		gui_window_manager_window fitting={
			.width=1276,
			.height=540,
			.border_width=WM_BORDER_WIDTH,
		};
		check(wm_frame_decoration_fits(&state,&fitting),
			"decoration fit accepts a client whose border and titlebar exactly fit the output");
		fitting.width++;
		check(!wm_frame_decoration_fits(&state,&fitting),
			"decoration fit rejects a client whose border extends one pixel past the output");
		fitting.width=792;
		fitting.height++;
		check(!wm_frame_decoration_fits(&state,&fitting),
			"decoration fit rejects a client whose titlebar and border extend below the output");
	}
	gui_window_manager_window decorated={
		.x=100,
		.y=120,
		.width=400,
		.height=300,
		.border_width=WM_BORDER_WIDTH,
	};
	gui_window_manager_window client={
		.flags=WINDOW_STATE_VISIBLE,
		.x=0,
		.y=WM_DESKTOP_PANEL_HEIGHT+WM_TITLEBAR_CLIENT_OFFSET,
		.width=1280,
		.height=720-WM_DESKTOP_PANEL_HEIGHT-WM_TITLEBAR_CLIENT_OFFSET-
			WM_DEFAULT_WORKAREA_BOTTOM_INSET,
	};
	check(wm_frame_compute_geometry(
		&decorated,&fx,&fy,&fw,&fh,&cx,&cy
	)==0&&fx==100&&fy==88&&fw==404&&fh==WM_TITLEBAR_HEIGHT&&cx==100&&cy==120,
		"frame geometry spans the complete decorated client width above its outer origin");
	decorated.width=UINT32_MAX;
	errno=0;
	check(wm_frame_compute_geometry(
		&decorated,&fx,&fy,&fw,&fh,&cx,&cy
	)<0&&errno==EOVERFLOW,"frame geometry rejects an overflowing decorated width");
	check(wm_frame_workspace_geometry(&state,&workspace)==0&&
		workspace.x==0&&workspace.y==72&&workspace.width==1280&&workspace.height==544,
		"maximized geometry fills the desktop workspace between shell chrome");
	{
		wm_frame bounded={
			.client_width=400,
			.client_height=300,
			.client_border_width=WM_BORDER_WIDTH,
		};
		gui_window_manager_window extreme={
			.flags=WINDOW_STATE_VISIBLE,
			.x=INT64_MIN,
			.y=INT64_MIN,
			.width=400,
			.height=300,
			.border_width=WM_BORDER_WIDTH,
		};
		wm_frame_observe_client(&state,&bounded,&extreme);
		check(
				bounded.client_x==0&&bounded.client_y==72&&
				bounded.normal.x==0&&bounded.normal.y==72,
			"external minimum coordinates clamp to the visible desktop workspace"
		);
		extreme.x=INT64_MAX;
		extreme.y=INT64_MAX;
		wm_frame_observe_client(&state,&bounded,&extreme);
		check(
				bounded.client_x==876&&bounded.client_y==312,
			"external maximum coordinates clamp above the desktop dock"
		);
		bounded.client_x=-200;
		bounded.client_y=616;
		bounded.client_width=400;
		bounded.client_height=300;
		extreme.x=-200;
		extreme.y=616;
		extreme.width=480;
		wm_frame_observe_client(&state,&bounded,&extreme);
		check(
			bounded.client_x==-200&&bounded.client_y==616&&
				bounded.client_width==480&&bounded.normal.x==-200&&
				bounded.normal.y==616,
			"matching configure events preserve a known partially off-screen position"
		);
		extreme.x=-201;
		extreme.y=617;
		wm_frame_observe_client(&state,&bounded,&extreme);
		check(
				bounded.client_x==0&&bounded.client_y==312,
			"unrecognized client moves still clamp to the protected desktop workspace"
		);
		{
			wm_frame_geometry oversized={
				.x=INT64_MIN,
				.y=INT64_MAX,
				.width=UINT32_MAX,
				.height=UINT32_MAX,
			};
			check(
				wm_frame_constrain_geometry(&state,&bounded,&oversized)==0&&
					oversized.x==0&&oversized.y==72&&oversized.width==1276&&
					oversized.height==540,
				"oversized decorated windows shrink to the protected desktop workspace"
			);
		}
	}
	state.mobile_layout=true;
	errno=0;
	check(wm_frame_workspace_geometry(&state,&workspace)<0&&errno==ENOSPC,
		"mobile layouts reject desktop maximization");
	state.mobile_layout=false;
	wm_frame_capture_normal(&frame);
	frame.client_x=client.x;
	frame.client_y=client.y;
	frame.client_width=client.width;
	frame.client_height=client.height;
	frame.maximized=true;
	wm_frame_observe_client(&state,&frame,&client);
	check(frame.maximized&&frame.normal.x==120&&frame.normal.y==140,
		"matching configure events preserve maximized state and restore geometry");
	client.x=16;
	client.width=1264;
	wm_frame_observe_client(&state,&frame,&client);
	check(!frame.maximized&&frame.normal.x==16&&frame.normal.width==1264,
		"external geometry changes leave maximized state and become restore geometry");
	check(!wm_frame_title_click(&frame,1000)&&wm_frame_title_click(&frame,1400)&&
		!wm_frame_title_click(&frame,1401)&&!wm_frame_title_click(&frame,2000)&&
		!wm_frame_title_click(&frame,2401),
		"titlebar double-click detection accepts only consecutive clicks within its threshold");
}

/* SetRotation goes through wm_state_request_rotation, which the shell's lock holds back. */
static uint32_t rotation_test_shown;
static int rotation_test_error;

static int rotation_test_turn(wm_state*state,const uint32_t*rotation,uint32_t*shown){
	(void)state;
	if(rotation_test_error){errno=rotation_test_error;return -1;}
	if(rotation)rotation_test_shown=*rotation;
	*shown=rotation_test_shown;
	return 0;
}

static void test_rotation_lock(void){
	static wm_state state={.output_width=1280,.output_height=720,.turn_output=rotation_test_turn};
	check(!wm_state_set_rotation_lock(&state,true)&&!wm_state_request_rotation(&state,90)&&
		rotation_test_shown==0&&state.rotation_pending,
		"a rotation requested while locked waits and the shown rotation stays");
	check(!wm_state_request_rotation(&state,0)&&!state.rotation_pending,
		"a request back to the shown rotation cancels the wait");
	(void)wm_state_request_rotation(&state,270);
	(void)wm_state_set_rotation_lock(&state,false);
	check(rotation_test_shown==270&&!state.rotation_pending&&!state.rotation_locked,
		"unlocking applies the newest waiting request");
	(void)wm_state_request_rotation(&state,90);
	check(rotation_test_shown==90,"an unlocked request turns the output at once");
	errno=0;
	check(wm_state_request_rotation(&state,45)<0&&errno==EINVAL&&rotation_test_shown==90,
		"an invalid rotation is refused");
	rotation_test_error=EACCES,errno=0;
	check(wm_state_request_rotation(&state,180)<0&&errno==EACCES,
		"an output that cannot be turned is an error to the asker");
	rotation_test_error=0;
	(void)wm_state_set_rotation_lock(&state,true);
	(void)wm_state_request_rotation(&state,180);
	rotation_test_error=EIO,errno=0;
	check(wm_state_set_rotation_lock(&state,false)<0&&errno==EIO&&!state.rotation_locked&&
		state.rotation_pending&&rotation_test_shown==90,
		"a waiting request the unlock cannot turn to is kept, and the shell told");
	rotation_test_error=0;
	check(!wm_state_set_rotation_lock(&state,false)&&!state.rotation_pending&&rotation_test_shown==180,
		"it is turned to when the shell says again that the lock is off");
	(void)wm_state_set_rotation_lock(&state,true);
	(void)wm_state_request_rotation(&state,270);
	rotation_test_error=EIO;
	(void)wm_state_set_rotation_lock(&state,false);
	rotation_test_error=0;
	check(!wm_state_request_rotation(&state,0)&&!wm_state_set_rotation_lock(&state,false)&&
		rotation_test_shown==0,
		"a newer request takes the place of the one that was kept");
}

static void test_workarea_state(void){
	static wm_state state={.output_width=1280,.output_height=720};
	wm_frame_geometry workspace;
	check(wm_state_set_workarea(&state,52,80)==0&&state.workarea_published&&
		state.workarea_top==52&&state.workarea_bottom==80,
		"desktop shell can publish explicit top and bottom work-area insets");
	check(wm_frame_workspace_geometry(&state,&workspace)==0&&workspace.x==0&&
		workspace.y==84&&workspace.width==1280&&workspace.height==556,
		"published shell insets define the decorated client workspace");
	errno=0;
	check(wm_state_set_workarea(&state,700,0)<0&&errno==ENOSPC&&
		state.workarea_published&&state.workarea_top==52&&state.workarea_bottom==80,
		"invalid shell insets preserve the previous usable workspace");
	check(wm_state_set_workarea(&state,0,0)==0&&
		wm_frame_workspace_geometry(&state,&workspace)==0&&
		workspace.y==WM_TITLEBAR_CLIENT_OFFSET&&workspace.height==688,
		"zero published insets remain distinct from the conservative fallback");
	check(wm_state_reset_workarea(&state)==0&&!state.workarea_published&&
		wm_frame_workspace_geometry(&state,&workspace)==0&&workspace.y==72&&
		workspace.height==544,
		"removing the shell restores conservative desktop work-area bounds");
}

static void test_workarea_reflow(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_frame frame={
		.client_id=11,
		.frame_id=22,
		.client_x=0,
		.client_y=72,
		.client_width=796,
		.client_height=420,
		.client_border_width=WM_BORDER_WIDTH,
		.normal={100,120,400,300},
		.normal_valid=true,
		.maximized=true,
		.visible=true,
		.alive=true,
	};
	wm_frame*frames[]={&frame};
	wm_mock_state_init(&state,&mock);
	state.output_width=800;
	state.output_height=600;
	state.frames=frames;
	state.frame_count=1;
	check(wm_state_set_workarea(&state,40,0)==0&&mock.count==2&&
		wm_mock_resize(&mock,0,22,800,WM_TITLEBAR_HEIGHT)&&
		wm_mock_resize(&mock,1,11,796,524)&&frame.client_height==524&&
		frame.maximized&&frame.normal.x==100&&frame.normal.height==300,
		"published work areas resize maximized windows without losing restore geometry");
	memset(&mock,0,sizeof(mock));
	mock.fail_at=2;
	errno=0;
	check(wm_state_set_workarea(&state,52,80)<0&&errno==EIO&&mock.count==3&&
		wm_mock_resize(&mock,0,22,800,WM_TITLEBAR_HEIGHT)&&
		wm_mock_resize(&mock,1,11,796,432)&&
		wm_mock_resize(&mock,2,22,800,WM_TITLEBAR_HEIGHT)&&
		state.workarea_published&&state.workarea_top==40&&!state.workarea_bottom&&
		frame.client_y==72&&frame.client_height==524&&frame.maximized,
		"failed work-area reflow restores both prior geometry and published insets");
	memset(&mock,0,sizeof(mock));
	check(wm_state_reset_workarea(&state)==0&&mock.count==2&&
		wm_mock_resize(&mock,0,22,800,WM_TITLEBAR_HEIGHT)&&
		wm_mock_resize(&mock,1,11,796,420)&&!state.workarea_published&&
		frame.client_y==72&&frame.client_height==420&&frame.maximized,
		"shell removal returns maximized windows to the fallback workspace");
}

static void test_output_reflow_state(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_frame frame={
		.client_id=11,.frame_id=22,.client_x=0,.client_y=72,
		.client_width=800,.client_height=424,.client_border_width=WM_BORDER_WIDTH,
		.maximized=true,.visible=true,.alive=true,
	};
	wm_frame*frames[]={&frame};
	wm_mock_state_init(&state,&mock);
	state.output_width=800;state.output_height=600;
	state.frames=frames;state.frame_count=1;
	state.workarea_published=false;
	state.output_width=1024;state.output_height=768;
	check(wm_state_reflow_output(&state)==0&&mock.count==2&&
		wm_mock_resize(&mock,0,22,1024,WM_TITLEBAR_HEIGHT)&&
		wm_mock_resize(&mock,1,11,1020,588)&&
		frame.maximized&&frame.client_width==1020&&frame.client_height==588,
		"output resize reapplies maximized geometry to the new workspace");
	memset(&mock,0,sizeof(mock));
	frame.maximized=false;frame.snap=WM_FRAME_SNAP_LEFT;
	frame.client_x=0;frame.client_y=72;frame.client_width=508;frame.client_height=524;
	state.output_width=1000;state.output_height=700;
	check(wm_state_reflow_output(&state)==0&&mock.count==2&&
		wm_mock_resize(&mock,0,22,500,WM_TITLEBAR_HEIGHT)&&
		wm_mock_resize(&mock,1,11,496,520)&&
		frame.snap==WM_FRAME_SNAP_LEFT&&frame.client_width==496,
		"output resize reapplies snapped geometry to the new workspace");
}

static void test_output_refresh_reflow(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_frame frame={
		.client_id=11,.frame_id=22,.client_x=0,.client_y=72,
		.client_width=1020,.client_height=588,
		.client_border_width=WM_BORDER_WIDTH,.client_birth=1,.frame_birth=2,
		.maximized=true,.visible=true,.alive=true,
	};
	wm_frame*frames[]={&frame};
	wm_mock_state_init(&state,&mock);
	mock.sync_window=true;
	mock.sync_info=(gui_window_manager_window){
		.id=11,.birth=1,.owner_pid=1,.owner_tgid=1,.owner_uid=1,.owner_gid=1,
		.owner_bus=1,.x=0,.y=72,.width=1020,.height=588,
		.border_width=WM_BORDER_WIDTH,.format=WINDOW_FORMAT_ARGB8888,
		.opacity=255,.generation=1,.flags=WINDOW_STATE_VISIBLE,
		.title="mock",
	};
	mock.output->caps.width=800;
	mock.output->caps.height=600;
	mock.output->caps.form_factor=WINDOW_FORM_FACTOR_DESKTOP;
	mock.output->caps.output_generation=2;
	state.output_width=1024;
	state.output_height=768;
	state.output_generation=1;
	state.output_check_ms=0;
	state.frames=frames;
	state.frame_count=1;
	shell_prefs_init(&state.prefs);
	if((state.bus=ipcbus_create())<0)abort();
	check(wm_refresh_output(&state)==0&&frame.maximized&&frame.snap==WM_FRAME_SNAP_NONE&&
		frame.client_width==796&&frame.client_height==420&&
		mock.sync_info.width==796&&mock.sync_info.height==420,
		"output shrink refresh preserves maximized placement through manager sync");
	wm_configuration_test_clear(&state);
	ipcbus_destroy(state.bus);
}

/* A half turn leaves the bounds as they are: only the output's own rotation tells of it. */
static void test_output_refresh_rotation(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_mock_state_init(&state,&mock);
	mock.sync_window=true;
	mock.sync_info=(gui_window_manager_window){
		.id=11,.birth=1,.owner_pid=1,.owner_tgid=1,.owner_uid=1,.owner_gid=1,
		.owner_bus=1,.x=0,.y=0,.width=480,.height=800,
		.format=WINDOW_FORMAT_ARGB8888,
		.opacity=255,.generation=1,.flags=WINDOW_STATE_VISIBLE,
		.title="mock",
	};
	mock.output->caps.width=480;
	mock.output->caps.height=800;
	mock.output->caps.output_generation=1;
	state.output_check_ms=0;
	shell_prefs_init(&state.prefs);
	if((state.bus=ipcbus_create())<0)abort();
	check(wm_refresh_output(&state)==0&&state.configuration_count==1&&
		state.configurations[0].bus.current.rotation==0,
		"an upright output is published as such");
	mock.output->caps.rotation=180;
	state.output_check_ms=0;
	check(wm_refresh_output(&state)==0&&state.rotation==180&&state.configuration_count==1&&
		state.configurations[0].bus.current.rotation==180,
		"a half turn of the output reaches the applications though its size is the same");
	state.hinge_selection=GUI_FOLD_TABLETOP;
	mock.output->caps.rotation=90;
	mock.output->caps.output_generation=2;
	state.output_check_ms=0;
	check(wm_refresh_output(&state)==0&&state.configuration_count==1&&
		state.configurations[0].bus.current.rotation==90&&
		!strcmp(state.configurations[0].bus.current.posture,"book"),
		"a half folded output turned on its side is a book to the applications");
	wm_configuration_test_clear(&state);
	ipcbus_destroy(state.bus);
}

static void test_output_refresh_mobile_hotplug(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_frame frame={
		.client_id=11,.frame_id=22,.client_x=0,.client_y=72,
		.client_width=1020,.client_height=588,
		.client_border_width=WM_BORDER_WIDTH,.client_birth=1,.frame_birth=2,
		.maximized=true,.visible=true,.alive=true,
	};
	wm_frame*frames[]={&frame};
	wm_mock_state_init(&state,&mock);
	mock.output->caps.width=480;
	mock.output->caps.height=800;
	mock.output->caps.output_generation=2;
	state.output_width=1024;
	state.output_height=768;
	state.output_generation=1;
	state.output_check_ms=0;
	state.frames=frames;
	state.frame_count=1;
	shell_prefs_init(&state.prefs);
	if((state.bus=ipcbus_create())<0)abort();
	check(wm_refresh_output(&state)==0&&state.mobile_layout&&state.frame_count==0,
		"mobile output hotplug removes desktop chrome before reflow can reject its workspace");
	wm_configuration_test_clear(&state);
	ipcbus_destroy(state.bus);
}

/* The settings the wrapped load reads while a test sets them, or the error it fails with. */
static const shell_prefs*wm_test_prefs;
static int wm_test_prefs_error;

extern int __real_shell_prefs_load(shell_prefs*prefs,const char*path);
extern int __wrap_shell_prefs_load(shell_prefs*prefs,const char*path);

int __wrap_shell_prefs_load(shell_prefs*prefs,const char*path){
	if(wm_test_prefs_error){errno=wm_test_prefs_error;return -1;}
	if(!wm_test_prefs)return __real_shell_prefs_load(prefs,path);
	*prefs=*wm_test_prefs;
	return 0;
}

extern int __real_shell_prefs_watch(int bus,ipcbus_event_cb callback,void*userdata);
extern int __wrap_shell_prefs_watch(int bus,ipcbus_event_cb callback,void*userdata);

int __wrap_shell_prefs_watch(int bus,ipcbus_event_cb callback,void*userdata){
	if(!wm_test_prefs)return __real_shell_prefs_watch(bus,callback,userdata);
	return 1000;
}

/* Makes a retry the manager has scheduled due, and runs it. */
static void wm_test_prefs_due(wm_state*state){
	if(state->prefs_retry_ms)state->prefs_retry_ms=1;
	wm_state_dispatch_prefs(state);
}

static void test_prefs_change_retry(void){
	static wm_state state;
	static wm_action_mock mock;
	static shell_prefs saved;
	ipcbus_message changed={.type=IPCBUS_MSG_LOST},hangup={.type=IPCBUS_MSG_HANGUP};
	uint32_t delay;
	wm_mock_state_init(&state,&mock);
	if((state.bus=ipcbus_create())<0)abort();
	state.output_width=800;
	state.output_height=600;
	shell_prefs_init(&state.prefs);
	state.prefs.mode=SHELL_PREFS_MODE_MOBILE;
	state.prefs.dpi=SHELL_PREFS_DPI_DEFAULT;
	wm_state_apply_layout(&state);
	saved=state.prefs;
	saved.theme=state.prefs.theme==SHELL_PREFS_THEME_DARK?SHELL_PREFS_THEME_LIGHT:SHELL_PREFS_THEME_DARK;
	wm_test_prefs=&saved;
	mock.sync_window=true;
	mock.sync_info=(gui_window_manager_window){
		.id=11,.birth=1,.owner_pid=1,.owner_tgid=1,.owner_uid=1,.owner_gid=1,.owner_bus=1,
		.desktop_id=1,.width=600,.height=400,.opacity=255,.generation=1,
		.format=WINDOW_FORMAT_ARGB8888,.flags=WINDOW_STATE_VISIBLE,.title="app",
	};
	/* The application's own call outlasts the manager's tries to resize its window. */
	mock.transient_action=WM_TEST_RESIZE;
	mock.transient_id=11;
	mock.transient_error=EAGAIN;
	mock.transient_failures=41;
	wm_prefs_saved(-1,-1,&changed,&state);
	check(!mock.transient_failures&&state.prefs.theme!=saved.theme,
		"a change the scene cannot take yet leaves the old settings in place");
	check(wm_state_poll_timeout(&state,-1)>0,
		"and the manager waits no longer than until it tries again");
	wm_test_prefs_due(&state);
	check(state.prefs.theme==saved.theme&&wm_state_poll_timeout(&state,-1)==-1,
		"the change applies on the next try and nothing is left to wake for");

	wm_test_prefs_error=EBUSY;
	wm_prefs_saved(-1,-1,&changed,&state);
	delay=state.prefs_retry_delay_ms;
	wm_test_prefs_due(&state);
	check(delay&&state.prefs_retry_delay_ms>delay,"settings that cannot be read are asked for less and less often");
	wm_test_prefs_error=EINVAL;
	wm_test_prefs_due(&state);
	check(!state.prefs_retry_ms&&wm_state_poll_timeout(&state,-1)==-1,
		"settings that make no sense wait for the next change");
	wm_test_prefs_error=0;

	/* The same error from the scene says nothing about the settings. */
	mock.sync_info.width=600;
	mock.transient_error=EINVAL;
	mock.transient_failures=1;
	wm_prefs_saved(-1,-1,&changed,&state);
	check(!mock.transient_failures&&state.prefs_retry_ms,"a scene that refuses a change is offered it again");
	wm_test_prefs_due(&state);
	check(!state.prefs_retry_ms,"and takes it then");

	state.prefs=saved;
	saved.theme=saved.theme==SHELL_PREFS_THEME_DARK?SHELL_PREFS_THEME_LIGHT:SHELL_PREFS_THEME_DARK;
	state.prefs_watch=1000;
	wm_prefs_saved(-1,1000,&hangup,&state);
	check(state.prefs_watch<0&&state.prefs_retry_ms,"a settings service that went away is subscribed to again");
	wm_test_prefs_due(&state);
	check(state.prefs_watch==1000&&state.prefs.theme==saved.theme,
		"and what changed meanwhile applies with the new subscription");
	wm_test_prefs=NULL;
	wm_configuration_test_clear(&state);
	ipcbus_destroy(state.bus);
}

static void test_output_refresh_stale_refs(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_frame live={
		.client_id=11,.frame_id=22,.client_x=0,.client_y=72,
		.client_width=1020,.client_height=588,
		.client_border_width=WM_BORDER_WIDTH,.client_birth=1,.frame_birth=2,
		.maximized=true,.visible=true,.alive=true,
	};
	wm_frame stale={
		.client_id=44,.frame_id=55,.client_x=0,.client_y=72,
		.client_width=1020,.client_height=588,
		.client_border_width=WM_BORDER_WIDTH,.client_birth=4,.frame_birth=5,
		.maximized=true,.visible=true,.alive=true,
	};
	wm_frame*frames[]={&live,&stale};
	wm_mock_state_init(&state,&mock);
	mock.sync_count=2;
	mock.sync_windows[0]=(gui_window_manager_window){
		.id=11,.birth=1,.owner_pid=1,.owner_tgid=1,.owner_uid=1,.owner_gid=1,
		.owner_bus=1,.x=0,.y=72,.width=796,.height=420,
		.border_width=WM_BORDER_WIDTH,.format=WINDOW_FORMAT_ARGB8888,
		.opacity=255,.generation=1,.flags=WINDOW_STATE_VISIBLE,.title="live",
	};
	mock.sync_windows[1]=(gui_window_manager_window){
		.id=22,.birth=2,.owner_pid=0,.owner_tgid=1,.owner_uid=0,.owner_gid=0,
		.owner_bus=1,.x=0,.y=40,.width=800,.height=32,
		.border_width=0,.format=WINDOW_FORMAT_ARGB8888,
		.opacity=255,.generation=1,.flags=WINDOW_STATE_VISIBLE|WINDOW_STATE_MANAGER,
		.title="frame",
	};
	mock.output->caps.width=800;
	mock.output->caps.height=600;
	mock.output->caps.form_factor=WINDOW_FORM_FACTOR_DESKTOP;
	mock.output->caps.output_generation=2;
	mock.stale_action_id=33;
	mock.stale_action_error=ENOENT;
	state.output_width=1024;
	state.output_height=768;
	state.output_generation=1;
	state.output_check_ms=0;
	state.frames=frames;
	state.frame_count=2;
	state.fullscreen_refs[0]=(wm_window_ref){33,9};
	state.fullscreen_count=1;
	shell_prefs_init(&state.prefs);
	if((state.bus=ipcbus_create())<0)abort();
	check(wm_refresh_output(&state)==0&&state.frame_count==1&&state.frames[0]==&live&&
		live.maximized&&live.client_width==796&&live.client_height==420&&
		state.fullscreen_count==0,
		"stale frame and fullscreen refs are removed before output reflow preserves live maximized geometry");
	wm_configuration_test_clear(&state);
	ipcbus_destroy(state.bus);
}

static void test_frame_move_bounds(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_frame frame={
		.client_id=11,
		.frame_id=22,
		.client_x=120,
		.client_y=140,
		.client_width=400,
		.client_height=300,
		.client_border_width=WM_BORDER_WIDTH,
		.visible=true,
	};
	wm_mock_state_init(&state,&mock);
	state.output_width=800;
	state.output_height=600;
	check(wm_move_frame(&state,&frame,INT64_MIN,INT64_MIN)==0&&mock.count==2&&
		wm_mock_move(&mock,0,22,-340,40)&&wm_mock_move(&mock,1,11,-340,72)&&
		frame.client_x==-340&&frame.client_y==72,
		"desktop moves retain a reachable titlebar strip past the left edge");
	memset(&mock,0,sizeof(mock));
	check(wm_move_frame(&state,&frame,INT64_MAX,INT64_MAX)==0&&mock.count==2&&
		wm_mock_move(&mock,0,22,736,464)&&wm_mock_move(&mock,1,11,736,496)&&
		frame.client_x==736&&frame.client_y==496,
		"desktop moves retain a reachable titlebar strip past the right and bottom edges");
	memset(&mock,0,sizeof(mock));
	frame.client_width=1000;
	frame.client_height=700;
	check(wm_move_frame(&state,&frame,INT64_MAX,INT64_MAX)==0&&mock.count==2&&
		wm_mock_move(&mock,0,22,736,464)&&wm_mock_move(&mock,1,11,736,496)&&
		frame.client_x==736&&frame.client_y==496,
		"oversized desktop windows retain the same reachable titlebar strip");
	memset(&mock,0,sizeof(mock));
	frame.client_width=400;
	frame.client_height=300;
	state.mobile_layout=true;
	check(wm_move_frame(&state,&frame,INT64_MAX,INT64_MAX)==0&&mock.count==2&&
		wm_mock_move(&mock,0,22,396,264)&&wm_mock_move(&mock,1,11,396,296)&&
		frame.client_x==396&&frame.client_y==296,
		"mobile window moves remain fully constrained to the output");
}

static void test_chrome_layout(void){
	lv_display_t*display;
	lv_obj_t*screen,*bar,*cap,*body,*title,*close;
	lv_area_t before,after,cap_area,body_area;
	lv_point_t center;
	wm_frame frame={
		.client_width=400,
		.client_border_width=WM_BORDER_WIDTH,
		.title="Terminal",
	};
	check(aux_lv_init()==0,"LVGL initializes for titlebar layout testing");
	display=lv_display_create(800,WM_TITLEBAR_HEIGHT);
	check(display!=NULL,"titlebar layout test creates a display");
	if(!display)return;
	screen=lv_display_get_screen_active(display);
	cap=lv_obj_create(screen);
	lv_obj_set_size(cap,404,WM_TITLEBAR_CAP_HEIGHT);
	lv_obj_align(cap,LV_ALIGN_TOP_LEFT,0,0);
	body=lv_obj_create(screen);
	lv_obj_set_size(body,404,WM_TITLEBAR_HEIGHT-WM_TITLEBAR_RADIUS);
	lv_obj_align(body,LV_ALIGN_TOP_LEFT,0,WM_TITLEBAR_RADIUS);
	wm_style_chrome_surfaces(cap,body);
	bar=lv_obj_create(screen);
	lv_obj_set_size(bar,404,WM_TITLEBAR_HEIGHT);
	lv_obj_align(bar,LV_ALIGN_TOP_LEFT,0,0);
	lv_obj_set_style_pad_all(bar,4,0);
	title=lv_label_create(bar);
	close=lv_button_create(bar);
	lv_obj_set_size(close,22,20);
	lv_obj_align(close,LV_ALIGN_RIGHT_MID,0,0);
	frame.title_bar=bar;
	frame.title_cap=cap;
	frame.title_body=body;
	frame.title_label=title;
	frame.close_btn=close;
	wm_update_chrome_layout(&frame);
	lv_obj_get_coords(cap,&cap_area);
	lv_obj_get_coords(body,&body_area);
	lv_obj_get_coords(close,&before);
	center=(lv_point_t){
		.x=(before.x1+before.x2)/2,
		.y=(before.y1+before.y2)/2,
	};
	check(
		before.x1>300&&before.x2<404&&lv_obj_hit_test(close,&center),
		"initial titlebar layout places the close button in its painted right-side hit region"
	);
	check(
		WM_TITLEBAR_CLIENT_OFFSET+WM_TITLEBAR_OVERLAP==WM_TITLEBAR_HEIGHT&&
		WM_TITLEBAR_OVERLAP==WM_BORDER_WIDTH&&
		lv_obj_get_style_border_width(cap,0)==WM_BORDER_WIDTH&&
		lv_obj_get_style_border_width(body,0)==WM_BORDER_WIDTH,
		"titlebar overlap and outline widths match the managed client border"
	);
	check(
		lv_obj_get_style_radius(cap,0)==WM_TITLEBAR_RADIUS&&
		lv_obj_get_style_radius(body,0)==0&&
		lv_obj_get_style_border_side(cap,0)==
			(LV_BORDER_SIDE_TOP|LV_BORDER_SIDE_LEFT|LV_BORDER_SIDE_RIGHT)&&
		lv_obj_get_style_border_side(body,0)==
			(LV_BORDER_SIDE_LEFT|LV_BORDER_SIDE_RIGHT)&&
		body_area.y1==WM_TITLEBAR_RADIUS&&body_area.y2==WM_TITLEBAR_HEIGHT-1&&
		cap_area.y1==0&&cap_area.y2==WM_TITLEBAR_CAP_HEIGHT-1,
		"titlebar keeps rounded top corners, square lower corners, and no lower border"
	);
	frame.client_width=640;
	wm_update_chrome_layout(&frame);
	lv_obj_get_coords(close,&after);
	center=(lv_point_t){
		.x=(after.x1+after.x2)/2,
		.y=(after.y1+after.y2)/2,
	};
	check(
		lv_obj_get_width(bar)==644&&lv_obj_get_width(cap)==644&&
			lv_obj_get_width(body)==644&&after.x1-before.x1==240&&
			after.x2<644&&lv_obj_hit_test(close,&center),
		"resized titlebar resolves the close button hit region after its final alignment"
	);
	{
		int32_t reserve96,reserve192;
		frame.app_icon=(lv_obj_t*)(uintptr_t)1;
		wm_update_chrome_layout(&frame);
		reserve96=644-lv_obj_get_width(title);
		shell_prefs_set_ui_dpi(SHELL_PREFS_DPI_DEFAULT*2U);
		wm_update_chrome_layout(&frame);
		reserve192=644-lv_obj_get_width(title);
		check(reserve192==reserve96*2,
			"titlebar icon reserve doubles with the ui dpi");
		frame.app_icon=NULL;
		shell_prefs_set_ui_dpi(SHELL_PREFS_DPI_DEFAULT);
	}
	lv_display_delete(display);
	aux_lv_deinit();
}

static void test_runtime_dpi(void){
	static wm_action_mock mock;
	static window_fake output;
	struct aux_lv_window_create options={
		.width=404,
		.height=34,
		.dpi=SHELL_PREFS_DPI_DEFAULT,
		.title="Window Frame",
		.transparent=true,
		.no_keyboard_focus=true,
		.own_accessibility=true,
		.ops=&window_fake_ops,
		.ops_opaque=&output,
	};
	static wm_state state;
	wm_frame frame={
		.alive=true,
		.client_id=11,
		.frame_id=22,
		.client_birth=1,
		.frame_birth=1,
		.client_x=100,
		.client_y=200,
		.client_width=400,
		.client_height=300,
		.client_border_width=WM_BORDER_WIDTH,
		.visible=true,
	};
	wm_frame*frames[1]={&frame};
	aux_lv_window*window;
	lv_display_t*display;
	uint32_t expected_border=shell_prefs_scale(
		WM_BORDER_WIDTH_BASE,SHELL_PREFS_DPI_DEFAULT*2U
	);
	uint32_t expected_close=shell_prefs_scale(
		28U,SHELL_PREFS_DPI_DEFAULT*2U
	);
	bool border_set=false,frame_moved=false,frame_resized=false;
	check(aux_lv_init()==0,"LVGL initializes for runtime dpi testing");
	shell_prefs_set_ui_dpi(SHELL_PREFS_DPI_DEFAULT);
	wm_mock_state_init(&state,&mock);
	state.output_width=1024;
	state.output_height=768;
	state.prefs.dpi=SHELL_PREFS_DPI_DEFAULT;
	state.frames=frames;
	state.frame_count=1;
	window_fake_init(&output,1024,768);
	output.create_id=22;
	window=aux_lv_window_create(&options);
	check(window!=NULL,"runtime dpi test creates a frame window");
	if(!window){
		window_fake_fini(&output);
		aux_lv_deinit();
		return;
	}
	frame.window=window;
	mock.client=(gui_window_manager_window){
		.id=11,.birth=1,.desktop_id=0,.width=400,.height=300,.x=100,.y=200,
		.border_width=WM_BORDER_WIDTH,
		.format=WINDOW_FORMAT_ARGB8888,.opacity=UINT8_MAX,
		.flags=WINDOW_STATE_VISIBLE,.title="Client",
	};
	mock.frame=(gui_window_manager_window){
		.id=22,.birth=1,.desktop_id=0,.width=404,.height=34,.x=100,.y=168,
		.border_width=0,.format=WINDOW_FORMAT_ARGB8888,.opacity=UINT8_MAX-1U,
		.flags=WINDOW_STATE_VISIBLE,.title="Window Frame",
	};
	mock.windows_valid=true;
	state.prefs.dpi=SHELL_PREFS_DPI_DEFAULT*2U;
	wm_state_apply_layout(&state);
	display=(lv_display_t*)aux_lv_window_display(window);
	check(display&&lv_display_get_dpi(display)==
		(int32_t)(SHELL_PREFS_DPI_DEFAULT*2U),
		"an existing frame display follows a runtime dpi change");
	check(frame.title_cap&&frame.close_btn&&
		lv_obj_get_width(frame.title_cap)==408&&
		lv_obj_get_width(frame.close_btn)==(int32_t)expected_close,
		"an existing frame rebuilds its chrome at the new dpi");
	check(frame.client_border_width==expected_border&&
		frame.client_x==100&&frame.client_y==200&&
		frame.client_width==400&&frame.client_height==300,
		"runtime dpi keeps client geometry and updates its border");
	for(size_t index=0;index<mock.count;index++){
		const wm_action_record*action=&mock.actions[index];
		if(action->action==WM_TEST_SET_BORDER&&action->id==11&&
			action->width==expected_border&&action->value!=0)
			border_set=true;
		if(action->action==WM_TEST_MOVE&&action->id==22&&
			action->x==100&&action->y==136)
			frame_moved=true;
		if(action->action==WM_TEST_RESIZE&&action->id==22&&
			action->width==408&&action->height==68)
			frame_resized=true;
	}
	check(border_set&&frame_moved&&frame_resized,
		"runtime dpi resizes the frame and moves it to the new titlebar offset");
	aux_lv_window_destroy(window);
	window_fake_fini(&output);
	shell_prefs_set_ui_dpi(SHELL_PREFS_DPI_DEFAULT);
	aux_lv_deinit();
}

static void test_eink_window_policy(void){
	static window_fake output;
	static wm_state state;
	wm_frame frame={0};
	wm_frame*frames[1]={&frame};
	struct aux_lv_window_create options={
		.width=64,.height=64,.dpi=SHELL_PREFS_DPI_DEFAULT,
		.title="Window Frame",.transparent=true,.no_keyboard_focus=true,
		.ops=&window_fake_ops,.ops_opaque=&output,
	};
	aux_lv_window*window;
	window_fake_fini(&output);
	window_fake_init(&output,64,64);
	shell_prefs_set_ui_dpi(SHELL_PREFS_DPI_DEFAULT);
	check(aux_lv_init()==0,"E-ink policy test initializes LVGL");
	window=aux_lv_window_create(&options);
	check(window!=NULL,"E-ink policy test creates a frame window");
	if(!window){window_fake_fini(&output);aux_lv_deinit();return;}
	state.output_width=64;
	state.output_height=64;
	state.prefs.mode=SHELL_PREFS_MODE_DESKTOP;
	state.prefs.dpi=SHELL_PREFS_DPI_DEFAULT;
	state.mode_set=true;
	state.output_mode=SHELL_PREFS_MODE_EINK;
	state.frames=frames;
	state.frame_count=1;
	frame.window=window;
	wm_state_apply_layout(&state);
	check(output.eink.enabled,
		"an explicit E-ink output mode applies the production frame policy");
	state.output_mode=SHELL_PREFS_MODE_DESKTOP;
	wm_state_apply_layout(&state);
	check(!output.eink.enabled,
		"switching away from E-ink removes the production frame policy");
	aux_lv_window_destroy(window);
	window_fake_fini(&output);
	aux_lv_deinit();
}

static void test_font_lifecycle(void){
	uint32_t original_dpi=shell_prefs_ui_dpi();
	shell_prefs_set_ui_dpi(SHELL_PREFS_DPI_DEFAULT);
	check(aux_lv_init()==0,"font lifecycle test initializes LVGL");
	check(aux_lv_fonts_init()==0,
		"font lifecycle test creates the initial FreeType bank");
	aux_lv_deinit();
	shell_prefs_set_ui_dpi(SHELL_PREFS_DPI_DEFAULT*2U);
	check(aux_lv_init()==0,
		"font lifecycle test reinitializes LVGL after deinit");
	check(aux_lv_fonts_init()==0,
		"font bank rebuilds after the LVGL FreeType context is replaced");
	aux_lv_deinit();
	shell_prefs_set_ui_dpi(original_dpi);
}

static window_fake wm_cli_output;
/* The output of the cursor a density change opens; the old one is still up then. */
static window_fake wm_cli_reopened;
static bool wm_cli_closed;
static bool wm_cli_fixture;

extern int window_manager_main(int argc,char**argv);
extern void __real_wm_state_close(wm_state*state);
extern aux_lv_window*__real_aux_lv_window_create(const struct aux_lv_window_create*options);
extern aux_lv_window*__wrap_aux_lv_window_create(const struct aux_lv_window_create*options);

/* The output a kiosk cover is made on, and whether making one fails. */
static window_fake wm_cover_output;
static bool wm_cover_fails;
/* The request of the cover's surface which the output turns down. */
static const char*wm_cover_refuses;

static int wm_cover_hook(window_fake*fake,const char*method,ipcbus_view args,gui_window_answer*answer){
	(void)fake,(void)args,(void)answer;
	if(!wm_cover_refuses||strcmp(method,wm_cover_refuses))return WINDOW_FAKE_UNHANDLED;
	errno=EIO;
	return -1;
}

aux_lv_window*__wrap_aux_lv_window_create(const struct aux_lv_window_create*options){
	struct aux_lv_window_create create;
	if(options&&!options->ops&&options->title&&!strcmp(options->title,"Kiosk Cover")){
		if(wm_cover_fails){errno=ENOMEM;return NULL;}
		create=*options;
		create.ops=&window_fake_ops;
		create.ops_opaque=&wm_cover_output;
		return __real_aux_lv_window_create(&create);
	}
	if(!wm_cli_fixture||!options||options->ops)return __real_aux_lv_window_create(options);
	create=*options;
	create.ops=&window_fake_ops;
	create.ops_opaque=&wm_cli_reopened;
	return __real_aux_lv_window_create(&create);
}

int __wrap_wm_state_open(wm_state*state,unsigned output,const char*bus_path,bool once,const shell_prefs_mode*mode){
	static wm_action_mock mock;
	struct aux_lv_window_create options={
		.width=15,.height=22,.dpi=SHELL_PREFS_DPI_DEFAULT,
		.title="Pointer Cursor",.transparent=true,.no_input=true,
		.disable_cursor=true,.ops=&window_fake_ops,.ops_opaque=&wm_cli_output,
	};
	(void)output;
	(void)bus_path;
	(void)once;
	if(mode)state->mode_set=true,state->output_mode=*mode;
	if(aux_lv_init()<0)return -1;
	wm_mock_state_init(state,&mock);
	state->bus=-1;
	state->output_width=800;
	state->output_height=600;
	shell_prefs_init(&state->prefs);
	state->prefs.dpi=SHELL_PREFS_DPI_DEFAULT;
	if(mode)state->mode_set=true,state->output_mode=*mode;
	shell_prefs_set_ui_dpi(state->prefs.dpi);
	window_fake_init(&wm_cli_output,800,600);
	window_fake_init(&wm_cli_reopened,800,600);
	state->cursor_window=aux_lv_window_create(&options);
	if(!state->cursor_window){
		__real_wm_state_close(state);
		window_fake_fini(&wm_cli_reopened);
		window_fake_fini(&wm_cli_output);
		aux_lv_deinit();
		return -1;
	}
	wm_cli_fixture = true;
	return 0;
}

void __wrap_wm_state_close(wm_state*state){
	lv_display_t*display;
	if(!state||!state->cursor_window){
		__real_wm_state_close(state);
		return;
	}
	display=aux_lv_window_display(state->cursor_window);
	if(!wm_cli_fixture){
		__real_wm_state_close(state);
		return;
	}
	check(display&&lv_display_get_dpi(display)==260,
		"--dpi at manager entry reopens the cursor at the new density");
	check(wm_cli_reopened.info.height==44,
		"--dpi at manager entry gives the new cursor its larger size");
	__real_wm_state_close(state);
	window_fake_fini(&wm_cli_reopened);
	window_fake_fini(&wm_cli_output);
	shell_prefs_set_ui_dpi(SHELL_PREFS_DPI_DEFAULT);
	aux_lv_deinit();
	wm_cli_fixture = false;
	wm_cli_closed=true;
}

static void test_cli_dpi(void){
	char *argv[]={"window-manager","--once","--dpi=260",NULL};
	struct sigaction saved_int,saved_term;

	if(sigaction(SIGINT,NULL,&saved_int)<0||sigaction(SIGTERM,NULL,&saved_term)<0){
		check(false,"save the signal handlers before running the manager");
		return;
	}
	optind=0;
	wm_cli_closed=false;
	check(window_manager_main(3,argv)==0&&wm_cli_closed,
		"the manager runs with --once and a DPI override");
	check(sigaction(SIGINT,&saved_int,NULL)==0,
		"restore the selftest interrupt handler");
	check(sigaction(SIGTERM,&saved_term,NULL)==0,
		"restore the selftest termination handler");
}

static void test_visibility_rollback(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_frame frame={.client_id=11,.frame_id=22,.visible=true};
	wm_mock_state_init(&state,&mock);
	mock.fail_at=2;
	errno=0;
	check(wm_frame_minimize(&state,&frame)<0&&errno==EIO&&mock.count==3&&
		wm_mock_action(&mock,0,WM_TEST_SET_VISIBLE,22,0)&&
		wm_mock_action(&mock,1,WM_TEST_SET_VISIBLE,11,0)&&
		wm_mock_action(&mock,2,WM_TEST_SET_VISIBLE,22,1)&&
		frame.visible&&!frame.minimized,
		"failed client minimization restores the titlebar visibility transaction");
	memset(&mock,0,sizeof(mock));
	check(wm_frame_minimize(&state,&frame)==0&&mock.count==2&&
		wm_mock_action(&mock,0,WM_TEST_SET_VISIBLE,22,0)&&
		wm_mock_action(&mock,1,WM_TEST_SET_VISIBLE,11,0)&&
		!frame.visible&&frame.minimized,
		"minimization hides the titlebar before its client and records state");
	memset(&mock,0,sizeof(mock));
	check(wm_frame_restore(&state,&frame)==0&&mock.count==2&&
		wm_mock_action(&mock,0,WM_TEST_SET_VISIBLE,11,1)&&
		wm_mock_action(&mock,1,WM_TEST_SET_VISIBLE,22,1)&&
		frame.visible&&!frame.minimized,
		"restoration shows the client before its titlebar and clears minimized state");
}

/* An application that put itself away and shows itself again is no longer minimized, frame or none. */
static void test_show_ends_minimized(void){
	static wm_state state;
	static wm_action_mock mock;
	uint32_t flags=0;
	wm_frame frame={
		.alive=true,.visible=false,.minimized=true,
		.client_id=11,.frame_id=22,.client_birth=1,.frame_birth=2,
		.client_x=0,.client_y=72,.client_width=400,.client_height=300,
		.client_border_width=WM_BORDER_WIDTH,.title="Client",
	};
	wm_frame*frames[]={&frame};
	wm_mock_state_init(&state,&mock);
	state.manager.caps.features|=WINDOW_FEATURE_DESKTOPS;
	state.bus=-1;
	state.running=true;
	state.output_width=800;state.output_height=600;
	mock.windows_valid=true;
	/* Too small for a frame. */
	mock.client=(gui_window_manager_window){
		.id=11,.birth=1,.desktop_id=1,.y=72,.width=1,.height=1,.opacity=UINT8_MAX,
		.format=WINDOW_FORMAT_ARGB8888,.flags=WINDOW_STATE_VISIBLE,.title="Client",
	};
	check(wm_dispatch_frame_request(&state,WM_FRAME_REQUEST_MINIMIZE,11)==0&&
		wm_list_window(&state,&mock.client,false,&flags)&&(flags&WM_WINDOW_FLAG_MINIMIZED),
		"a window without a frame is minimized");
	check(wm_test_show_window(&state,11)==0&&
		wm_list_window(&state,&mock.client,false,&flags)&&!(flags&WM_WINDOW_FLAG_MINIMIZED),
		"it is not once its application shows it");
	state.frames=frames;state.frame_count=1;
	mock.client.width=400,mock.client.height=300,mock.client.border_width=WM_BORDER_WIDTH;
	mock.frame=(gui_window_manager_window){
		.id=22,.birth=2,.desktop_id=1,.y=32,.width=404,.height=WM_TITLEBAR_HEIGHT,
		.opacity=UINT8_MAX-1U,.format=WINDOW_FORMAT_ARGB8888,.title="Window Frame",
	};
	check(wm_test_show_window(&state,11)==0&&frame.visible&&!frame.minimized,
		"nor is one with a frame");
}

static void test_frame_request_dispatch(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_frame frame={
		.client_id=11,
		.frame_id=22,
		.client_x=100,
		.client_y=120,
		.client_width=400,
		.client_height=300,
		.visible=true,
		.alive=true,
	};
	wm_frame*frames[]={&frame};
	wm_mock_state_init(&state,&mock);
	state.frames=frames;
	state.frame_count=1;
	state.output_width=800;
	state.output_height=600;
	errno=0;
	check(wm_dispatch_frame_request(&state,WM_FRAME_REQUEST_RESTORE_OR_MINIMIZE+1U,11)<0&&errno==EINVAL&&
		!mock.count,"frame request dispatch rejects unrelated IPC operations");
	memset(&mock,0,sizeof(mock));
	mock.windows_valid=true;
	mock.client.id=11;
	mock.frame.id=22;
	errno=0;
	check(wm_dispatch_frame_request(&state,WM_FRAME_REQUEST_MINIMIZE,99)<0&&errno==ENOENT&&
		!mock.count,"frame request dispatch rejects unknown window identifiers");
	check(wm_dispatch_frame_request(&state,WM_FRAME_REQUEST_MINIMIZE,11)==0&&
		mock.count==2&&frame.minimized&&!frame.visible,
		"client identifiers dispatch IPC minimization to the frame state machine");
	memset(&mock,0,sizeof(mock));
	frame.minimized=false;
	frame.visible=true;
	check(wm_dispatch_frame_request(&state,WM_FRAME_REQUEST_TOGGLE_MAXIMIZE,22)==0&&
		mock.count==4&&frame.maximized,
		"titlebar identifiers dispatch IPC maximization to the paired client frame");
	memset(&mock,0,sizeof(mock));
	check(wm_dispatch_frame_request(&state,WM_FRAME_REQUEST_SNAP_RIGHT,11)==0&&
		mock.count==4&&!frame.maximized&&frame.snap==WM_FRAME_SNAP_RIGHT,
		"client identifiers dispatch IPC snapping while preserving paired frame state");
	memset(&mock,0,sizeof(mock));
	check(wm_dispatch_frame_request(
		&state,WM_FRAME_REQUEST_SNAP_TOP_LEFT,11
	)==0&&mock.count==4&&frame.snap==WM_FRAME_SNAP_TOP_LEFT&&
		frame.client_x==0&&frame.client_y==72,
		"client identifiers dispatch top-left quarter placement");
	memset(&mock,0,sizeof(mock));
	check(wm_dispatch_frame_request(
		&state,WM_FRAME_REQUEST_SNAP_BOTTOM_RIGHT,11
	)==0&&mock.count>=2&&frame.snap==WM_FRAME_SNAP_BOTTOM_RIGHT&&
		frame.client_x==400&&frame.client_y==300,
		"client identifiers dispatch bottom-right quarter placement");
	memset(&mock,0,sizeof(mock));
	check(wm_dispatch_frame_request(
		&state,WM_FRAME_REQUEST_RESTORE_OR_MINIMIZE,11
	)==WM_RESTORE_RESULT_RESTORED&&mock.count==1&&
		wm_mock_action(&mock,0,WM_TEST_ACTIVATE,11,1)&&
		frame.snap==WM_FRAME_SNAP_BOTTOM_RIGHT&&!frame.maximized&&!frame.minimized&&frame.visible,
		"restore-or-minimize activates a background snapped window without changing placement");
	memset(&mock,0,sizeof(mock));
	frame.focused=true;
	check(wm_dispatch_frame_request(
		&state,WM_FRAME_REQUEST_RESTORE_OR_MINIMIZE,11
	)==WM_RESTORE_RESULT_MINIMIZED&&mock.count==2&&frame.minimized&&!frame.visible,
		"restore-or-minimize reports minimization after the window is already floating");
}

static void test_frame_request_authorization(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_frame frame={
		.owner_pid=100,
		.client_id=11,
		.frame_id=22,
		.client_x=100,
		.client_y=120,
		.client_width=400,
		.client_height=300,
		.client_border_width=WM_BORDER_WIDTH,
		.visible=true,
		.alive=true,
	};
	wm_frame*frames[]={&frame};
	ipcbus_message message={.uid=1000,.tgid=200};
	wm_mock_state_init(&state,&mock);
	state.output_width=800;
	state.output_height=600;
	state.frames=frames;
	state.frame_count=1;
	errno=0;
	check(wm_dispatch_frame_request_as(
		&state,WM_FRAME_REQUEST_SNAP_LEFT,11,&message
	)<0&&errno==EPERM&&!mock.count&&frame.snap==WM_FRAME_SNAP_NONE,
		"an unrelated application cannot snap another process's window");
	errno=0;
	check(wm_dispatch_frame_request_as(
		&state,WM_FRAME_REQUEST_MINIMIZE,11,&message
	)<0&&errno==EPERM&&!mock.count,
		"an unrelated application cannot minimize another process's window");
	errno=0;
	check(wm_dispatch_frame_request_as(
		&state,WM_FRAME_REQUEST_TOGGLE_MAXIMIZE,11,&message
	)<0&&errno==EPERM&&!mock.count,
		"an unrelated application cannot maximize another process's window");
	errno=0;
	check(wm_dispatch_frame_request_as(
		&state,WM_FRAME_REQUEST_RESTORE_OR_MINIMIZE,11,&message
	)<0&&errno==EPERM&&!mock.count,
		"an unrelated application cannot restore another process's window");
	errno=0;
	check(wm_authorize_window_request(&state,100,&message)<0&&errno==EPERM,
		"the common window request gate rejects a foreign work-area caller");
	message.tgid=100;
	check(wm_dispatch_frame_request_as(
		&state,WM_FRAME_REQUEST_SNAP_LEFT,11,&message
	)==0&&frame.snap==WM_FRAME_SNAP_LEFT,
		"the window owner can request a snap");
	check(wm_frame_restore_placement(&state,&frame)==0,
		"authorization test restores before checking the WM caller");
	memset(&mock,0,sizeof(mock));
	message.tgid=(int32_t)getpid();
	check(wm_dispatch_frame_request_as(
		&state,WM_FRAME_REQUEST_SNAP_LEFT,11,&message
	)==0&&frame.snap==WM_FRAME_SNAP_LEFT,
		"the window manager process can snap a client window");
	message=(ipcbus_message){.uid=1000,.gid=1000,.tgid=300,.bus=41};
	wm_test_windows[0]=(gui_window_manager_window){
		.id=7,.birth=5,.owner_pid=300,.owner_tgid=300,.owner_uid=1000,.owner_gid=1000,
		.owner_bus=41,.width=16,.height=16,.title="Desktop Shell",
	};
	wm_test_window_count=1;
	wm_test_window_fixture=true;
	state.trust=(wm_trust){
		.shell_id=7,.shell_birth=5,.shell_tgid=300,.shell_gid=1000,.shell_bus=41,
		.shell_fd=pidfd_open(getpid(),0),.supervisor_fd=pidfd_open(getpid(),0),
	};
	check(wm_authorize_window_request(&state,100,&message)==0,
		"the attached shell acts on windows while its surface does not cover the output");
	message.bus=42;
	errno=0;
	check(wm_authorize_window_request(&state,100,&message)<0&&errno==EPERM,
		"another bus of the shell process does not have the attached shell's authority");
	close(state.trust.shell_fd);
	close(state.trust.supervisor_fd);
	wm_test_window_fixture=false;
}

static void test_snap_output_reflow(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_frame frame={
		.client_id=11,
		.frame_id=22,
		.client_x=100,
		.client_y=120,
		.client_width=400,
		.client_height=300,
		.client_border_width=WM_BORDER_WIDTH,
		.visible=true,
		.alive=true,
	};
	wm_frame*frames[]={&frame};

	wm_mock_state_init(&state,&mock);
	state.output_width=800;
	state.output_height=600;
	state.frames=frames;
	state.frame_count=1;
	check(wm_frame_toggle_snap(&state,&frame,WM_FRAME_SNAP_LEFT)==0,
		"hotplug reflow starts from a snapped window");
	frame.client_x=123,frame.client_y=150,frame.client_width=200,frame.client_height=100;
	memset(&mock,0,sizeof(mock));
	check(wm_state_reflow_frames(&state)==0&&mock.count==4&&
		frame.client_x==0&&frame.client_y==72&&frame.client_width==396&&
		frame.client_height==420,
		"output hotplug reflows an existing half snap");

	wm_mock_state_init(&state,&mock);
	state.output_width=800;
	state.output_height=600;
	state.frames=frames;
	state.frame_count=1;
	frame=(wm_frame){
		.client_id=11,.frame_id=22,.client_x=100,.client_y=120,
		.client_width=400,.client_height=300,.client_border_width=WM_BORDER_WIDTH,
		.visible=true,.alive=true,
	};
	check(wm_frame_toggle_snap(&state,&frame,WM_FRAME_SNAP_LEFT)==0,
		"rotation reflow starts from a snapped window");
	state.output_width=600,state.output_height=800;
	frame.client_x=123,frame.client_y=150,frame.client_width=200,frame.client_height=100;
	memset(&mock,0,sizeof(mock));
	check(wm_state_reflow_frames(&state)==0&&frame.client_x==0&&
		frame.client_y==72&&frame.client_width==296&&frame.client_height==620,
		"output rotation reflows an existing half snap");

	wm_mock_state_init(&state,&mock);
	state.output_width=800;
	state.output_height=600;
	state.frames=frames;
	state.frame_count=1;
	frame=(wm_frame){
		.client_id=11,.frame_id=22,.client_x=100,.client_y=120,
		.client_width=400,.client_height=300,.client_border_width=WM_BORDER_WIDTH,
		.visible=true,.alive=true,
	};
	check(wm_frame_toggle_snap(&state,&frame,WM_FRAME_SNAP_LEFT)==0,
		"resolution reflow starts from a snapped window");
	state.output_width=1024,state.output_height=768;
	frame.client_x=123,frame.client_y=150,frame.client_width=200,frame.client_height=100;
	memset(&mock,0,sizeof(mock));
	check(wm_state_reflow_frames(&state)==0&&frame.client_x==0&&
		frame.client_y==72&&frame.client_width==508&&frame.client_height==588,
		"output resolution reflows an existing half snap");

	wm_mock_state_init(&state,&mock);
	state.output_width=800;
	state.output_height=600;
	state.frames=frames;
	state.frame_count=1;
	frame=(wm_frame){
		.client_id=11,.frame_id=22,.client_x=100,.client_y=120,
		.client_width=400,.client_height=300,.client_border_width=WM_BORDER_WIDTH,
		.visible=true,.alive=true,.snap=WM_FRAME_SNAP_LEFT,
	};
	frame.client_x=123,frame.client_y=150,frame.client_width=200,frame.client_height=100;
	memset(&mock,0,sizeof(mock));
	check(wm_state_set_workarea(&state,52,80)==0&&mock.count==4&&
		frame.client_x==0&&
		frame.client_y==84&&frame.client_width==396&&frame.client_height==432,
		"work-area changes reflow an existing half snap");

	wm_mock_state_init(&state,&mock);
	state.output_width=800;
	state.output_height=600;
	state.frames=frames;
	state.frame_count=1;
	frame=(wm_frame){
		.client_id=11,.frame_id=22,.client_x=100,.client_y=120,
		.client_width=400,.client_height=300,.client_border_width=WM_BORDER_WIDTH,
		.visible=true,.alive=true,
	};
	check(wm_frame_toggle_snap(&state,&frame,WM_FRAME_SNAP_LEFT)==0,
		"a small-workspace fallback starts from a snapped window");
	state.output_width=100;
	state.output_height=100;
	memset(&mock,0,sizeof(mock));
	check(wm_state_reflow_frames(&state)==0&&
		frame.snap==WM_FRAME_SNAP_NONE&&!frame.maximized,
		"an output too small for a snap clears placement without stopping the manager");
	frame.snap=WM_FRAME_SNAP_LEFT;
	memset(&mock,0,sizeof(mock));
	check(wm_state_reflow_output(&state)==0&&
		frame.snap==WM_FRAME_SNAP_NONE&&!frame.maximized,
		"output refresh degrades an unfittable snap without stopping the manager");

	shell_prefs_set_ui_dpi(SHELL_PREFS_DPI_DEFAULT);
	wm_mock_state_init(&state,&mock);
	shell_prefs_init(&state.prefs);
	state.output_width=800;
	state.output_height=600;
	state.frames=frames;
	state.frame_count=1;
	frame=(wm_frame){
		.client_id=11,.frame_id=22,.client_x=100,.client_y=120,
		.client_width=400,.client_height=300,.client_border_width=WM_BORDER_WIDTH,
		.visible=true,.alive=true,
	};
	check(wm_frame_toggle_snap(&state,&frame,WM_FRAME_SNAP_LEFT)==0,
		"DPI reflow starts from a snapped window");
	memset(&mock,0,sizeof(mock));
	state.prefs.dpi=SHELL_PREFS_DPI_DEFAULT*2U;
	wm_state_apply_layout(&state);
	check(wm_state_reflow_output(&state)==0&&frame.snap==WM_FRAME_SNAP_LEFT,
		"DPI changes preserve snap state through output reflow");
	{
		gui_window_manager_window stale={
			.x=17,.y=99,.width=100,.height=100,
			.border_width=WM_BORDER_WIDTH,
		};
		wm_frame_observe_client(&state,&frame,&stale);
		check(frame.snap==WM_FRAME_SNAP_LEFT,
			"the first post-DPI synchronization cannot clear a pending snap");
	}
	shell_prefs_set_ui_dpi(SHELL_PREFS_DPI_DEFAULT);
}

static void test_border_input(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_frame frame={
		.client_id=11,
		.frame_id=22,
		.client_x=100,
		.client_y=120,
		.client_width=400,
		.client_height=300,
		.client_border_width=WM_BORDER_WIDTH,
		.visible=true,
		.alive=true,
	};
	wm_frame*frames[]={&frame};
	struct window_event event={
		.type=WINDOW_EVENT_POINTER_BUTTON,
		.flags=WINDOW_EVENT_GLOBAL|WINDOW_EVENT_HAS_TARGET,
		.window_id=11,
		.input={
			.global_x=500,
			.global_y=420,
			.local_x=400,
			.local_y=300,
			.region=WINDOW_INPUT_REGION_BORDER_RIGHT|
				WINDOW_INPUT_REGION_BORDER_BOTTOM,
			.slot=UINT32_MAX,
			.input_code=BTN_LEFT,
			.input_value=1,
		},
	};
	wm_mock_state_init(&state,&mock);
	state.output_width=800;
	state.output_height=600;
	state.frames=frames;
	state.frame_count=1;
	check(wm_handle_global_input(&state,&event)==0&&state.border_drag.active&&
		state.border_drag.client_id==11&&mock.count==3&&
		wm_mock_action(&mock,0,WM_TEST_ACTIVATE,11,0)&&
		wm_mock_action(&mock,1,WM_TEST_RAISE,11,0)&&
		wm_mock_action(&mock,2,WM_TEST_RAISE,22,0),
		"border press activates and raises the paired client and titlebar before dragging");
	memset(&mock,0,sizeof(mock));
	event.type=WINDOW_EVENT_POINTER_MOTION;
	event.input.global_x=550;
	event.input.global_y=440;
	check(wm_handle_global_input(&state,&event)==0&&!mock.count&&
		frame.client_width==400&&frame.client_height==300,
		"border motion preserves both surfaces until the resize transaction is released");
	event.type=WINDOW_EVENT_POINTER_BUTTON;
	event.input.input_value=0;
	check(wm_handle_global_input(&state,&event)==0&&!state.border_drag.active&&
		mock.count==2&&wm_mock_resize(&mock,0,22,454,WM_TITLEBAR_HEIGHT)&&
		wm_mock_resize(&mock,1,11,450,320)&&frame.client_width==450&&
		frame.client_height==320,
		"left-button release commits the final client and titlebar size once");

	memset(&mock,0,sizeof(mock));
	event.type=WINDOW_EVENT_TOUCH_DOWN;
	event.input.global_x=100;
	event.input.global_y=120;
	event.input.local_x=-1;
	event.input.local_y=-1;
	event.input.region=WINDOW_INPUT_REGION_BORDER_LEFT|
		WINDOW_INPUT_REGION_BORDER_TOP;
	event.input.slot=7;
	check(wm_handle_global_input(&state,&event)==0&&state.border_drag.active&&
		state.border_drag.slot==7&&mock.count==3,
		"touch can start a corner resize with an isolated contact slot");
	memset(&mock,0,sizeof(mock));
	event.type=WINDOW_EVENT_TOUCH_MOTION;
	event.input.slot=6;
	event.input.global_x=150;
	event.input.global_y=150;
	check(wm_handle_global_input(&state,&event)==0&&!mock.count&&
		state.border_drag.active,"unrelated touch contacts cannot move an active border drag");
	event.input.slot=7;
	check(wm_handle_global_input(&state,&event)==0&&!mock.count&&
		frame.client_x==100&&frame.client_y==120&&frame.client_width==450&&
		frame.client_height==320,
		"active touch motion records its final corner without changing surface geometry");
	event.type=WINDOW_EVENT_TOUCH_UP;
	check(wm_handle_global_input(&state,&event)==0&&!state.border_drag.active&&
		mock.count==4&&wm_mock_resize(&mock,0,22,404,WM_TITLEBAR_HEIGHT)&&
		wm_mock_resize(&mock,1,11,400,290)&&
		wm_mock_move(&mock,2,22,150,118)&&wm_mock_move(&mock,3,11,150,150)&&
		frame.client_x==150&&frame.client_y==150&&frame.client_width==400&&
		frame.client_height==290,
		"touch release commits a corner resize from the original press geometry");

	memset(&mock,0,sizeof(mock));
	check(wm_border_resize_begin(
		&state,&frame,WINDOW_INPUT_REGION_BORDER_RIGHT,UINT32_MAX,550,200
	)==0&&state.border_drag.active&&mock.count==3,
		"a second resize transaction starts for cancellation coverage");
	memset(&mock,0,sizeof(mock));
	check(wm_border_resize_update(&state,UINT32_MAX,700,200)==0&&!mock.count,
		"a pending resize remains geometry-free before cancellation");
	event=(struct window_event){.flags=WINDOW_EVENT_OVERFLOW};
	check(wm_handle_global_input(&state,&event)==0&&state.border_drag.active&&
		!mock.count&&frame.client_width==400,
		"manager event overflow preserves the pointer grab across focus and restack traffic");
	wm_border_resize_cancel(&state,UINT32_MAX);
	check(!state.border_drag.active&&frame.client_width==400,
		"explicit pointer cancellation discards the preserved resize transaction");

	memset(&mock,0,sizeof(mock));
	check(wm_border_resize_begin(
		&state,&frame,WINDOW_INPUT_REGION_BORDER_TOP,UINT32_MAX,200,120
	)==0&&state.border_drag.active&&mock.count==3,
		"overlapped titlebar edge starts the same resize transaction as a client border");
	memset(&mock,0,sizeof(mock));
	check(wm_border_resize_update(
		&state,UINT32_MAX,200,INT64_MAX
	)==0&&!mock.count&&frame.client_y==150&&frame.client_height==290,
		"titlebar-edge motion defers its constrained geometry until release");
	check(wm_border_resize_end(&state,UINT32_MAX)==0&&mock.count==4&&
		wm_mock_resize(&mock,0,22,404,WM_TITLEBAR_HEIGHT)&&
		wm_mock_resize(&mock,1,11,400,WM_MIN_CLIENT_HEIGHT)&&
		wm_mock_move(&mock,2,22,150,344)&&wm_mock_move(&mock,3,11,150,376)&&
		frame.client_y==376&&frame.client_height==WM_MIN_CLIENT_HEIGHT,
		"top-edge release clamps to the minimum height while keeping its opposite edge fixed");

	memset(&mock,0,sizeof(mock));
	event=(struct window_event){
		.type=WINDOW_EVENT_POINTER_BUTTON,
		.flags=WINDOW_EVENT_GLOBAL|WINDOW_EVENT_HAS_TARGET,
		.window_id=11,
		.input={
			.local_x=WM_RESIZE_HIT_WIDTH-1U,
			.local_y=WM_RESIZE_HIT_WIDTH+4U,
			.region=WINDOW_INPUT_REGION_CLIENT,
			.slot=UINT32_MAX,
			.input_code=BTN_LEFT,
			.input_value=1,
		},
	};
	check(wm_handle_global_input(&state,&event)==0&&state.border_drag.active&&
		state.border_drag.region==WINDOW_INPUT_REGION_BORDER_LEFT&&mock.count==3,
		"the resize hit target extends twenty pixels inside the visible client edge");
	wm_border_resize_cancel(&state,UINT32_MAX);
}

static void test_decorated_maximize(void){
	static wm_state state,small;
	static wm_action_mock mock;
	wm_frame frame={
		.client_id=11,
		.frame_id=22,
		.client_x=100,
		.client_y=120,
		.client_width=400,
		.client_height=300,
		.client_border_width=WM_BORDER_WIDTH,
		.visible=true,
	};
	wm_mock_state_init(&state,&mock);
	state.output_width=800;
	state.output_height=600;
	{
		memset(&small,0,sizeof(small));
		small.output_width=WM_MIN_CLIENT_WIDTH;
		small.output_height=WM_DESKTOP_PANEL_HEIGHT+WM_TITLEBAR_HEIGHT+
			WM_MIN_CLIENT_HEIGHT;
		errno=0;
		check(wm_frame_toggle_maximize(&small,&frame)<0&&errno==ENOSPC,
			"decorated maximization rejects a workspace that cannot fit the minimum content area");
	}
	check(wm_frame_toggle_maximize(&state,&frame)==0&&mock.count==4&&
		wm_mock_resize(&mock,0,22,800,WM_TITLEBAR_HEIGHT)&&
		wm_mock_resize(&mock,1,11,796,420)&&
		wm_mock_move(&mock,2,22,0,40)&&wm_mock_move(&mock,3,11,0,72)&&
		frame.maximized,
		"decorated maximization fills the workspace with border-inclusive outer geometry");
}

static void test_snap_placement(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_frame frame={
		.client_id=11,
		.frame_id=22,
		.client_x=100,
		.client_y=120,
		.client_width=400,
		.client_height=300,
		.client_border_width=WM_BORDER_WIDTH,
		.visible=true,
	};
	wm_mock_state_init(&state,&mock);
	state.output_width=801;
	state.output_height=600;
	check(wm_frame_toggle_snap(&state,&frame,WM_FRAME_SNAP_LEFT)==0&&
		mock.count==4&&wm_mock_resize(&mock,0,22,400,WM_TITLEBAR_HEIGHT)&&
		wm_mock_resize(&mock,1,11,396,420)&&
		wm_mock_move(&mock,2,22,0,40)&&wm_mock_move(&mock,3,11,0,72)&&
		frame.snap==WM_FRAME_SNAP_LEFT&&!frame.maximized&&frame.normal_valid&&
		frame.normal.x==100&&frame.normal.y==120&&frame.normal.width==400&&
		frame.normal.height==300,
		"left snap preserves floating geometry and fits the decorated outer window into half the workspace");
	memset(&mock,0,sizeof(mock));
	check(wm_frame_toggle_snap(&state,&frame,WM_FRAME_SNAP_RIGHT)==0&&
		mock.count==4&&wm_mock_resize(&mock,0,22,401,WM_TITLEBAR_HEIGHT)&&
		wm_mock_resize(&mock,1,11,397,420)&&
		wm_mock_move(&mock,2,22,400,40)&&wm_mock_move(&mock,3,11,400,72)&&
		frame.snap==WM_FRAME_SNAP_RIGHT&&frame.normal.x==100,
		"opposite snap uses the odd workspace remainder without replacing floating geometry");
	memset(&mock,0,sizeof(mock));
	check(wm_frame_toggle_snap(&state,&frame,WM_FRAME_SNAP_RIGHT)==0&&
		mock.count==4&&wm_mock_resize(&mock,0,22,404,WM_TITLEBAR_HEIGHT)&&
		wm_mock_resize(&mock,1,11,400,300)&&
		wm_mock_move(&mock,2,22,100,88)&&wm_mock_move(&mock,3,11,100,120)&&
		frame.snap==WM_FRAME_SNAP_NONE&&!frame.maximized,
		"repeating the same snap direction restores the exact floating geometry");
	memset(&mock,0,sizeof(mock));
	check(wm_frame_toggle_snap(&state,&frame,WM_FRAME_SNAP_TOP_LEFT)==0&&
		mock.count==4&&wm_mock_resize(&mock,0,22,400,WM_TITLEBAR_HEIGHT)&&
		wm_mock_resize(&mock,1,11,396,192)&&
		wm_mock_move(&mock,2,22,0,40)&&wm_mock_move(&mock,3,11,0,72)&&
		frame.snap==WM_FRAME_SNAP_TOP_LEFT&&frame.normal.x==100&&
		frame.normal.y==120&&
		frame.client_y-WM_TITLEBAR_CLIENT_OFFSET==WM_DESKTOP_PANEL_HEIGHT,
		"top-left snap splits the workspace in frame coordinates");
	memset(&mock,0,sizeof(mock));
	check(wm_frame_toggle_snap(&state,&frame,WM_FRAME_SNAP_BOTTOM_RIGHT)==0&&
		mock.count==4&&wm_mock_resize(&mock,0,22,401,WM_TITLEBAR_HEIGHT)&&
		wm_mock_resize(&mock,1,11,397,192)&&
		wm_mock_move(&mock,2,22,400,268)&&wm_mock_move(&mock,3,11,400,300)&&
		frame.snap==WM_FRAME_SNAP_BOTTOM_RIGHT&&frame.normal.x==100,
		"bottom-right snap keeps the odd half-width remainder without titlebar overlap");
	memset(&mock,0,sizeof(mock));
	check(wm_frame_toggle_snap(&state,&frame,WM_FRAME_SNAP_BOTTOM_RIGHT)==0&&
		mock.count==4&&frame.snap==WM_FRAME_SNAP_NONE&&frame.client_x==100&&
		frame.client_y==120&&frame.client_width==400&&frame.client_height==300,
		"repeating a quarter snap restores the exact floating geometry");
	errno=0;
	check(wm_frame_toggle_snap(&state,&frame,WM_FRAME_SNAP_NONE)<0&&
		errno==EINVAL,"snap placement rejects an invalid direction");
	memset(&mock,0,sizeof(mock));
	state.output_width=198;
	errno=0;
	check(wm_frame_toggle_snap(&state,&frame,WM_FRAME_SNAP_LEFT)<0&&
		errno==ENOSPC&&!mock.count&&frame.snap==WM_FRAME_SNAP_NONE,
		"snap placement rejects a half workspace that cannot fit the minimum decorated content area");
	errno=0;
	check(wm_frame_toggle_snap(&state,&frame,WM_FRAME_SNAP_TOP_LEFT)<0&&
		errno==ENOSPC&&!mock.count&&frame.snap==WM_FRAME_SNAP_NONE,
		"snap placement rejects a quarter workspace that cannot fit "
		"decorated content");
}

static void test_drag_edge_placement(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_frame frame={
		.client_id=11,
		.frame_id=22,
		.client_x=100,
		.client_y=120,
		.client_width=400,
		.client_height=300,
		.client_border_width=WM_BORDER_WIDTH,
		.visible=true,
	};
	wm_mock_state_init(&state,&mock);
	state.output_width=801;
	state.output_height=600;
	check(wm_frame_snap_at_edge(
		&state,&frame,WM_EDGE_SNAP_THRESHOLD,WM_EDGE_SNAP_THRESHOLD
	)==0&&!mock.count&&frame.snap==WM_FRAME_SNAP_NONE&&!frame.maximized,
		"drag placement ignores the first coordinate outside both edge thresholds");
	check(wm_frame_snap_at_edge(&state,&frame,15,200)==1&&mock.count==4&&
		frame.snap==WM_FRAME_SNAP_LEFT&&frame.client_x==0&&
		frame.client_width==396,
		"drag placement snaps the floating window at the left output edge");
	check(wm_frame_restore_placement(&state,&frame)==0,
		"left edge placement restores before the next drag transaction");
	memset(&mock,0,sizeof(mock));
	check(wm_frame_snap_at_edge(&state,&frame,800,200)==1&&mock.count==4&&
		frame.snap==WM_FRAME_SNAP_RIGHT&&frame.client_x==400&&
		frame.client_width==397,
		"right edge placement retains the odd output-width remainder");
	check(wm_frame_restore_placement(&state,&frame)==0,
		"right edge placement restores before the top-edge transaction");
	memset(&mock,0,sizeof(mock));
	check(wm_frame_snap_at_edge(&state,&frame,0,0)==1&&mock.count==4&&
		frame.snap==WM_FRAME_SNAP_TOP_LEFT&&!frame.maximized&&
		frame.client_x==0&&frame.client_y==72&&frame.client_width==396&&
		frame.client_height==192,
		"drag placement snaps the top-left output corner to a quarter workspace");
	check(wm_frame_restore_placement(&state,&frame)==0,
		"top edge placement restores before layout policy checks");
	memset(&mock,0,sizeof(mock));
	check(wm_frame_snap_at_edge(&state,&frame,800,0)==1&&mock.count==4&&
		frame.snap==WM_FRAME_SNAP_TOP_RIGHT&&frame.client_x==400&&
		frame.client_width==397&&frame.client_y==72,
		"drag placement snaps the top-right output corner to a quarter workspace");
	check(wm_frame_restore_placement(&state,&frame)==0,
		"top-right placement restores before the lower corners");
	memset(&mock,0,sizeof(mock));
	check(wm_frame_snap_at_edge(&state,&frame,0,599)==1&&mock.count==4&&
		frame.snap==WM_FRAME_SNAP_BOTTOM_LEFT&&frame.client_x==0&&
		frame.client_y==300&&frame.client_width==396&&frame.client_height==192,
		"drag placement snaps the bottom-left output corner to a quarter workspace");
	check(wm_frame_restore_placement(&state,&frame)==0,
		"bottom-left placement restores before the final corner");
	memset(&mock,0,sizeof(mock));
	check(wm_frame_snap_at_edge(&state,&frame,800,599)==1&&mock.count==4&&
		frame.snap==WM_FRAME_SNAP_BOTTOM_RIGHT&&frame.client_x==400&&
		frame.client_y==300&&frame.client_width==397&&frame.client_height==192,
		"drag placement snaps the bottom-right corner to a quarter workspace");
	check(wm_frame_restore_placement(&state,&frame)==0,
		"bottom-right placement restores before the top edge");
	memset(&mock,0,sizeof(mock));
	check(wm_frame_snap_at_edge(&state,&frame,400,0)==1&&mock.count==4&&
		frame.maximized&&frame.snap==WM_FRAME_SNAP_NONE&&
		frame.client_width==797&&frame.client_height==420,
		"drag placement maximizes when only the top edge is reached");
	check(wm_frame_restore_placement(&state,&frame)==0,
		"top edge placement restores before layout policy checks");
	memset(&mock,0,sizeof(mock));
	state.mobile_layout=true;
	check(wm_frame_snap_at_edge(&state,&frame,0,0)==0&&!mock.count&&
		!frame.maximized&&frame.snap==WM_FRAME_SNAP_NONE,
		"mobile layout ignores desktop drag placement edges");
	state.mobile_layout=false;
	state.output_width=198;
	errno=0;
	check(wm_frame_snap_at_edge(&state,&frame,0,200)<0&&errno==ENOSPC&&
		!mock.count&&!frame.maximized&&frame.snap==WM_FRAME_SNAP_NONE,
		"drag placement preserves floating state when an edge workspace is too small");
}

static void test_snap_shortcuts(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_frame frame={
		.client_id=11,
		.frame_id=22,
		.client_x=100,
		.client_y=120,
		.client_width=400,
		.client_height=300,
		.client_border_width=WM_BORDER_WIDTH,
		.visible=true,
		.alive=true,
	};
	wm_frame*frames[]={&frame};
	struct window_event event={
		.type=WINDOW_EVENT_KEYBOARD_KEY,
		.flags=WINDOW_EVENT_GLOBAL|WINDOW_EVENT_HAS_TARGET,
		.window_id=11,
		.input={.input_value=1},
	};
	wm_mock_state_init(&state,&mock);
	state.output_width=801;
	state.output_height=600;
	state.frames=frames;
	state.frame_count=1;
	event.input.input_code=KEY_LEFTMETA;
	check(wm_handle_global_key(&state,&event)==0&&state.meta_pressed,
		"Meta key press arms desktop window shortcuts");
	memset(&mock,0,sizeof(mock));
	event.input.input_code=KEY_LEFT;
	check(wm_handle_global_key(&state,&event)==0&&mock.count==4&&
		frame.snap==WM_FRAME_SNAP_LEFT&&frame.client_width==396,
		"Meta+Left snaps the focused window to the left half");
	memset(&mock,0,sizeof(mock));
	event.input.input_code=KEY_UP;
	check(wm_handle_global_key(&state,&event)==0&&mock.count>=2&&
		frame.snap==WM_FRAME_SNAP_TOP_LEFT&&frame.client_x==0&&
		frame.client_y==72&&frame.client_height==192,
		"Meta+Up after a left snap selects the top-left quarter");
	check(wm_frame_restore_placement(&state,&frame)==0,
		"shortcut quarter placement restores its floating geometry");
	memset(&mock,0,sizeof(mock));
	event.input.input_code=KEY_RIGHT;
	check(wm_handle_global_key(&state,&event)==0&&mock.count==4&&
		frame.snap==WM_FRAME_SNAP_RIGHT&&frame.client_x==400&&
		frame.client_width==397,
		"Meta+Right snaps the focused window to the right half");
	memset(&mock,0,sizeof(mock));
	event.input.input_code=KEY_DOWN;
	check(wm_handle_global_key(&state,&event)==0&&mock.count==4&&
		frame.snap==WM_FRAME_SNAP_BOTTOM_RIGHT&&frame.client_x==400&&
		frame.client_y==300&&frame.client_height==192,
		"Meta+Down after a right snap selects the bottom-right quarter");
	check(wm_frame_restore_placement(&state,&frame)==0,
		"shortcut bottom quarter restores its floating geometry");
	memset(&mock,0,sizeof(mock));
	event.flags=WINDOW_EVENT_HAS_TARGET;
	event.input.input_code=KEY_LEFT;
	check(wm_handle_global_input(&state,&event)==0&&!mock.count&&
		frame.snap==WM_FRAME_SNAP_NONE,
		"target-only arrow input cannot trigger a global snap shortcut");
	event.flags=WINDOW_EVENT_GLOBAL|WINDOW_EVENT_HAS_TARGET;
	event.input.input_code=KEY_LEFTMETA;
	event.input.input_value=0;
	check(wm_handle_global_key(&state,&event)==0&&!state.meta_pressed,
		"Meta release disarms desktop window shortcuts");
	memset(&mock,0,sizeof(mock));
	event.input.input_code=KEY_LEFT;
	event.input.input_value=1;
	check(wm_handle_global_key(&state,&event)==0&&!mock.count&&
		frame.snap==WM_FRAME_SNAP_NONE,
		"an arrow without Meta leaves floating placement unchanged");
	state.mobile_layout=true;
	event.input.input_code=KEY_LEFTMETA;
	event.input.input_value=1;
	check(wm_handle_global_key(&state,&event)==0&&state.meta_pressed,
		"mobile shortcut test can arm the same modifier state");
	memset(&mock,0,sizeof(mock));
	event.input.input_code=KEY_LEFT;
	check(wm_handle_global_key(&state,&event)==0&&!mock.count&&
		frame.snap==WM_FRAME_SNAP_NONE,
		"mobile layout rejects desktop snap shortcuts");
}

static void wm_test_key(wm_state*state,uint32_t target,uint16_t code,int32_t value){
	struct window_event event={
		.type=WINDOW_EVENT_KEYBOARD_KEY,
		.flags=WINDOW_EVENT_GLOBAL|WINDOW_EVENT_HAS_TARGET,
		.window_id=target,
		.input={.input_code=code,.input_value=value},
	};
	check(wm_handle_global_key(state,&event)==0,"a shortcut never stops the manager");
}

/* One Tab: what the focus is on after it. */
static uint32_t wm_test_tab(wm_state*state){
	wm_test_key(state,wm_test_focused_id,KEY_TAB,1);
	wm_test_key(state,wm_test_focused_id,KEY_TAB,0);
	return wm_test_focused_id;
}

/* Applications that fill the screen have no frame, and a keyboard still reaches them. */
static void test_frameless_shortcuts(void){
	static wm_state state;
	static wm_action_mock mock;
	const uint32_t visible=WINDOW_STATE_VISIBLE;
	wm_mock_state_init(&state,&mock);
	state.mobile_layout=true;
	state.output_width=1000;
	state.output_height=700;
	wm_test_window_fixture=true;
	wm_test_window_count=4;
	wm_test_windows[0]=(gui_window_manager_window){.id=11,.birth=111,.index=0,.flags=visible,
		.desktop_id=2,.z=1,.width=1000,.height=700,.title="First"};
	wm_test_windows[1]=(gui_window_manager_window){.id=12,.birth=112,.index=1,.flags=visible,
		.desktop_id=2,.z=5,.width=1000,.height=700,.title="Second"};
	wm_test_windows[2]=(gui_window_manager_window){.id=13,.birth=113,.index=2,
		.desktop_id=2,.z=3,.width=1000,.height=700,.title="Third"};
	wm_test_windows[3]=(gui_window_manager_window){.id=14,.birth=114,.index=3,.flags=visible,
		.desktop_id=2,.z=9,.width=1000,.height=700,.role=WINDOW_ROLE_SHELL,.title="Shell"};
	state.shell_window_id=14;
	wm_test_focused_id=12;
	check(wm_test_tab(&state)==12&&!mock.count,"Tab without Alt belongs to the application");
	wm_test_key(&state,12,KEY_LEFTALT,1);
	check(wm_test_tab(&state)==13&&(wm_test_windows[2].flags&visible)&&
		state.navigation_action==WM_NAV_ACTION_QUICK&&state.navigation_window==13,
		"Alt+Tab brings up the application used before, put away or not, and tells the shell");
	check(wm_test_tab(&state)==11,"another Tab with Alt held goes one further back");
	check(wm_test_tab(&state)==12,"Alt+Tab goes round without stopping at the shell");
	wm_test_key(&state,12,KEY_LEFTALT,0);
	wm_test_windows[2].z=6;
	wm_test_windows[1].z=7;
	wm_test_windows[2].flags|=visible;
	wm_test_key(&state,12,KEY_LEFTALT,1);
	check(wm_test_tab(&state)==13,"letting Alt go starts again from the latest used");
	wm_test_key(&state,13,KEY_LEFTALT,0);
	wm_test_key(&state,13,KEY_LEFTALT,1);
	mock.transient_action=WM_TEST_ACTIVATE;
	mock.transient_id=12;
	mock.transient_failures=1;
	mock.transient_error=ENOENT;
	check(wm_test_tab(&state)==11,"an application that just ended is passed over");
	wm_test_key(&state,11,KEY_LEFTALT,0);
	wm_test_key(&state,14,KEY_LEFTALT,1);
	wm_test_focused_id=14;
	mock.count=0;
	check(wm_test_tab(&state)==14&&!mock.count,"the shell handles the key itself while in front");
	wm_test_focused_id=11;
	strcpy(wm_test_windows[3].title,"Lock Screen");
	wm_test_windows[3].role=WINDOW_ROLE_NONE;
	check(wm_test_tab(&state)==11&&!mock.count,"nothing is switched under a lock screen");
	wm_test_key(&state,11,KEY_LEFTALT,0);
	strcpy(wm_test_windows[3].title,"Shell");
	wm_test_windows[3].role=WINDOW_ROLE_SHELL;
	wm_test_key(&state,11,KEY_Q,1);
	check(!mock.count,"Q without Meta belongs to the application");
	wm_test_key(&state,11,KEY_LEFTMETA,1);
	wm_test_key(&state,11,KEY_Q,1);
	check(mock.count==1&&wm_mock_action(&mock,0,WM_TEST_CLOSE,11,0)&&mock.last_birth==111,
		"Meta+Q asks an application without a frame to close");
	mock.count=0;
	mock.transient_action=WM_TEST_CLOSE;
	mock.transient_id=11;
	mock.transient_failures=2;
	mock.transient_error=EAGAIN;
	wm_test_key(&state,11,KEY_Q,1);
	check(!mock.transient_failures&&mock.count==3&&wm_mock_action(&mock,2,WM_TEST_CLOSE,11,0),
		"and asks again while the display still hands it the key");
	mock.count=0;
	wm_test_key(&state,14,KEY_Q,1);
	check(!mock.count,"Meta+Q leaves the shell alone");
	state.locked=true;
	wm_test_key(&state,11,KEY_Q,1);
	state.locked=false;
	state.kiosk.active=true;
	wm_test_key(&state,11,KEY_Q,1);
	state.kiosk.active=false;
	check(!mock.count,"neither a lock nor a kiosk lets Meta+Q close anything");
	wm_test_window_fixture=false;
	wm_test_window_count=0;
	wm_test_focused_id=0;
}

static void test_maximize_rollback(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_frame frame={
		.client_id=11,
		.frame_id=22,
		.client_x=100,
		.client_y=120,
		.client_width=400,
		.client_height=300,
		.visible=true,
	};
	wm_mock_state_init(&state,&mock);
	state.output_width=800;
	state.output_height=600;
	mock.fail_at=4;
	errno=0;
	check(wm_frame_toggle_maximize(&state,&frame)<0&&errno==EIO&&mock.count==7&&
		wm_mock_resize(&mock,0,22,800,WM_TITLEBAR_HEIGHT)&&
		wm_mock_resize(&mock,1,11,800,424)&&
		wm_mock_move(&mock,2,22,0,40)&&wm_mock_move(&mock,3,11,0,72)&&
		wm_mock_move(&mock,4,22,100,88)&&
		wm_mock_resize(&mock,5,22,400,WM_TITLEBAR_HEIGHT)&&
		wm_mock_resize(&mock,6,11,400,300)&&
		frame.client_x==100&&frame.client_y==120&&frame.client_width==400&&
		frame.client_height==300&&!frame.maximized&&!frame.normal_valid,
		"failed client move rolls back the titlebar position and both resized surfaces");
	memset(&mock,0,sizeof(mock));
	check(wm_frame_toggle_maximize(&state,&frame)==0&&mock.count==4&&
		wm_mock_resize(&mock,0,22,800,WM_TITLEBAR_HEIGHT)&&
		wm_mock_resize(&mock,1,11,800,424)&&
		wm_mock_move(&mock,2,22,0,40)&&wm_mock_move(&mock,3,11,0,72)&&
		frame.client_x==0&&frame.client_y==72&&frame.client_width==800&&
		frame.client_height==424&&frame.maximized&&frame.normal_valid&&
		frame.normal.x==100&&frame.normal.y==120&&frame.normal.width==400&&
		frame.normal.height==300,
		"maximization saves normal geometry and applies the desktop workspace atomically");
	memset(&mock,0,sizeof(mock));
	check(wm_frame_toggle_maximize(&state,&frame)==0&&mock.count==4&&
		wm_mock_resize(&mock,0,22,400,WM_TITLEBAR_HEIGHT)&&
		wm_mock_resize(&mock,1,11,400,300)&&
		wm_mock_move(&mock,2,22,100,88)&&wm_mock_move(&mock,3,11,100,120)&&
		frame.client_x==100&&frame.client_y==120&&frame.client_width==400&&
		frame.client_height==300&&!frame.maximized,
		"restore reapplies the exact saved client geometry");
}

static void test_nested_transient_geometry(void){
	static wm_state state={.transients={
		{.child={20,2},.parent={10,1},.modal=true},
		{.child={30,3},.parent={20,2},.modal=true},
		{.child={40,4},.parent={30,3},.modal=true},
	},.transient_count=3};
	int64_t x=0,y=0;
	check(wm_state_transient_modal_leaf(&state,(wm_window_ref){10,1}).id==40&&
		wm_state_transient_modal_leaf(&state,(wm_window_ref){20,2}).id==40&&
		!wm_state_transient_modal_leaf(&state,(wm_window_ref){40,4}).id,
		"activation follows the complete nested modal chain");
	wm_state_transient_position(10,20,800,600,300,200,&x,&y);
	check(x==260&&y==220,"transients center against the current parent geometry");
	wm_state_transient_position(0,0,480,800,360,500,&x,&y);
	check(x==60&&y==150,"portrait output geometry centers a nested transient");
}

static void test_nested_transient_cleanup(void){
	static wm_state state={.transients={
		{.child={20,2},.parent={10,1},.modal=true},
		{.child={30,3},.parent={20,2},.modal=true},
		{.child={40,4},.parent={30,3},.modal=true},
	},.transient_count=3};
	wm_state_transient_remove(&state,20);
	check(!state.transient_count,"removing a transient owner clears its entire descendant chain");
}

static void test_configuration_retry_path(void){
	static wm_state state={0};
	gui_window_manager_window window={
		.id=17,.birth=19,.width=640,.height=480,.flags=WINDOW_STATE_VISIBLE,
		.owner_uid=4242,.owner_gid=4242,
	};
	int owner,channel;
	uid_t object_uid;
	gid_t object_gid;
	mode_t object_mode;
	uint8_t acl[posix_acl_xattr_size(8)];
	size_t acl_length=sizeof(acl);
	state.output=0;
	state.bus=owner=ipcbus_create();
	state.prefs.dpi=160;
	state.output_generation=1;
	check(owner>=0&&wm_configuration_test_update(&state,&window)==0&&
		state.configuration_count==1,
		"window manager publishes the initial configuration");
	if(owner<0||state.configuration_count!=1)goto out;
	check(ipcbus_get_perm(state.configurations[0].bus.property,&object_uid,
		&object_gid,&object_mode,acl,&acl_length)==0&&
		(object_mode&0400)&&acl_length==posix_acl_xattr_size(6),
		"window configuration objects use the owner and shell ACL mask");
	check(state.configurations[0].bus.current.content_height==480&&
		state.configurations[0].bus.current.height_dp==480,
		"configuration classing uses the committed window allocation");
	state.mobile_layout=true,state.output_width=640,state.output_height=1000;
	state.status_h=40,state.nav_h=40,state.ime_h=220;
	check(wm_configuration_test_update(&state,&window)==0&&
		state.configurations[0].bus.current.content_width==640&&
		state.configurations[0].bus.current.content_height==480&&
		state.configurations[0].bus.current.height_dp==920,
		"mobile content bounds stay within the window while size class area stays stable");
	state.transients[0]=(struct wm_transient){.child={17,19},.parent={1,2}};
	state.transient_count=1;
	check(wm_configuration_test_update(&state,&window)==0&&
		state.configurations[0].bus.current.content_width==640&&
		state.configurations[0].bus.current.content_height==480&&
		state.configurations[0].bus.current.height_dp==480,
		"transient windows use their actual bounds for size class calculation");
	state.transient_count=0;
	state.mobile_layout=false,state.output_width=0,state.output_height=0;
	state.rotation=180;
	check(wm_configuration_test_update(&state,&window)==0&&
		state.configurations[0].bus.current.rotation==180,
		"a rotation change with unchanged bounds publishes a configuration event");
	window.width=641;
	channel=state.configurations[0].bus.channel;
	state.configurations[0].bus.channel=-1;
	errno=0;
	check(wm_configuration_test_update(&state,&window)<0&&
		state.configurations[0].bus.event_pending&&errno==EBADF,
		"a failed configuration event is retained by the manager path");
	state.configurations[0].bus.channel=channel;
	check(wm_configuration_test_update(&state,&window)==0&&
		!state.configurations[0].bus.event_pending,
		"the next manager synchronization retries the pending event");
out:
	wm_configuration_test_clear(&state);
	if(owner>=0)ipcbus_destroy(owner);
}
static void test_tablet_split_layout(void){
	gui_tablet_split_layout layout;
	gui_rect workspace={.x=20,.y=30,.width=1200,.height=700};
	uint32_t ratio;
	check(gui_tablet_split_layout_make(
		&workspace,12,5000,320,320,&layout
	)==0&&layout.left.x==20&&layout.left.width==594&&
		layout.divider.x==614&&layout.divider.width==12&&
		layout.right.x==626&&layout.right.width==594,
		"tablet split geometry divides the available width around one divider");
	check(gui_tablet_split_ratio_at(&workspace,12,20,320,320,&ratio)==0&&
		ratio==2694,"a drag at the left inset clamps to the left minimum");
	check(gui_tablet_split_ratio_at(&workspace,12,1220,320,320,&ratio)==0&&
		ratio==7306,"a drag at the right inset clamps to the right minimum");
	errno=0;
	check(gui_tablet_split_layout_make(
		&workspace,12,5000,700,700,&layout
	)<0&&errno==ENOSPC,
		"a split that cannot fit both minimum panes is refused");
}

static void test_tablet_split_manager(void){
	wm_state state;
	static wm_action_mock mock;
	wm_frame left={
		.client_id=11,.frame_id=21,.alive=true,.visible=true,
		.client_x=10,.client_y=80,.client_width=300,.client_height=300,
		.client_border_width=WM_BORDER_WIDTH,
	};
	wm_frame right={
		.client_id=12,.frame_id=22,.alive=true,.visible=true,
		.client_x=700,.client_y=80,.client_width=300,.client_height=300,
		.client_border_width=WM_BORDER_WIDTH,
	};
	wm_frame other_left={
		.client_id=13,.frame_id=23,.alive=true,.visible=true,
		.client_x=40,.client_y=80,.client_width=300,.client_height=300,
		.client_border_width=WM_BORDER_WIDTH,
	};
	wm_frame other_right={
		.client_id=14,.frame_id=24,.alive=true,.visible=true,
		.client_x=640,.client_y=80,.client_width=300,.client_height=300,
		.client_border_width=WM_BORDER_WIDTH,
	};
	wm_frame*frames[]={&left,&right,&other_left,&other_right};
	wm_frame_geometry workspace;
	gui_tablet_split_layout layout;
	gui_layout_metrics metrics;
	struct window_event down={
		.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.input_code=BTN_LEFT,.input_value=1,.slot=UINT32_MAX,.global_x=600,.global_y=300},
	},motion={
		.type=WINDOW_EVENT_POINTER_MOTION,
		.input={.slot=UINT32_MAX,.global_x=690,.global_y=300},
	},up={
		.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.input_code=BTN_LEFT,.input_value=0,.slot=UINT32_MAX,.global_x=690,.global_y=300},
	};
	uint32_t old_count,split_width,split_ratio;
	wm_frame_geometry left_before,right_before;
	wm_mock_state_init(&state,&mock);
	state.manager.manager_claimed=true;
	state.output_width=1200;
	state.output_height=800;
	state.prefs.mode=SHELL_PREFS_MODE_TABLET;
	state.tablet_layout=true;
	state.form_factor=GUI_FORM_FACTOR_TABLET;
	gui_form_factor_policy_init(&state.form_policy,GUI_FORM_FACTOR_TABLET);
	state.frames=frames;
	state.frame_count=4;
	{
		gui_window_manager_window windows[]={
			{.id=11,.desktop_id=1,
				.flags=WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED,
				.capabilities=WINDOW_WINDOW_CAPABILITY_SPLIT,
				.application="fold-demo"},
			{.id=12,.desktop_id=2,.flags=WINDOW_STATE_VISIBLE,
				.capabilities=WINDOW_WINDOW_CAPABILITY_SPLIT,
				.application="fold-demo"},
			{.id=13,.desktop_id=1,.flags=WINDOW_STATE_VISIBLE,
				.capabilities=WINDOW_WINDOW_CAPABILITY_SPLIT,
				.application="other-app"},
		};
		state.hinge_posture=GUI_FOLD_TABLETOP;
		state.hinge_selection=GUI_FOLD_TABLETOP;
		wm_state_apply_layout(&state);
		wm_tabletop_arrange(&state,windows,2,1);
		check(!state.tablet_split.active,"half-fold does not pair clients across desktops");
		windows[1].desktop_id=1;
		wm_tabletop_arrange(&state,windows,3,1);
		check(state.tablet_split.active&&state.tablet_split.by_hinge&&
			state.tablet_split.left_id==11&&state.tablet_split.right_id==12&&
			right.client_y>left.client_y,
			"half-fold pairs the focused app's content and controls, not an unrelated client");
		wm_tablet_split_forget(&state,11);
		wm_frame_restore_placement(&state,&left);
		windows[1].application[0]=0;
		check(!wm_tabletop_arrange(&state,windows,2,1),
			"a single non-opt-in app does not get an automatic split");
		strcpy(windows[1].application,"fold-demo");
		check(wm_tabletop_arrange(&state,windows,2,1)&&state.tablet_split.active,
			"adding the second opted-in client retries the pending tabletop pair");
		state.rotation=90;
		wm_state_apply_layout(&state);
		check(!state.tablet_split.active&&state.tablet_hinge_saved.active&&
			left.snap==WM_FRAME_SNAP_NONE&&right.snap==WM_FRAME_SNAP_NONE&&
			left.client_x==left.normal.x&&left.client_y==left.normal.y&&
			right.client_x==right.normal.x&&right.client_y==right.normal.y,
			"rotating a tabletop pair to book tears it down and restores both placements");
		state.rotation=0;
		wm_state_apply_layout(&state);
		check(state.tablet_split.active&&state.tablet_split.by_hinge&&
			state.tablet_split.left_id==11&&state.tablet_split.right_id==12&&
			right.client_y>left.client_y,
			"returning to horizontal rotation restores the same tabletop pair");
		state.hinge_posture=GUI_FOLD_FLAT;
		state.hinge_selection=GUI_FOLD_FLAT;
		wm_state_apply_layout(&state);
		check(!state.tablet_split.active&&left.client_x==10&&right.client_x==700,
			"unfold restores the placements of a pair made by the hinge");
		mock.count=0;
	}
	check(wm_tablet_split_begin(&state,11,12,5000)==0&&
		state.tablet_split.active&&wm_frame_workspace_geometry(&state,&workspace)==0&&
		left.snap==WM_FRAME_SNAP_LEFT&&right.snap==WM_FRAME_SNAP_RIGHT&&
		left.client_x==workspace.x&&
		gui_tablet_split_layout_make(
			&(gui_rect){.x=workspace.x,.y=workspace.y,
				.width=workspace.width,.height=workspace.height},
			WM_TABLET_SPLIT_DIVIDER,5000,
			wm_frame_outer_width(&left),wm_frame_outer_width(&right),&layout
		)==0&&right.client_x==layout.right.x&&
		left.client_width+right.client_width+WM_TABLET_SPLIT_DIVIDER+
			left.client_border_width*2U+right.client_border_width*2U==workspace.width&&
		left.client_height==workspace.height-left.client_border_width*2U&&
		right.client_height==workspace.height-right.client_border_width*2U&&mock.count>0,
		"the manager places both split clients and sends them their new sizes");
	state.hinge_posture=GUI_FOLD_TABLETOP;
	state.hinge_selection=GUI_FOLD_TABLETOP;
	state.hinge_gap=10;
	wm_state_apply_layout(&state);
	check(state.tablet_split.active&&left.client_x==right.client_x&&
		left.client_y+left.client_height+left.client_border_width*2U==395&&
		right.client_y-WM_TITLEBAR_CLIENT_OFFSET==405&&
		left.client_width==right.client_width,
		"half-fold reflows the same clients above and below the physical hinge");
	check(wm_tablet_split_set_ratio(&state,8000)<0&&errno==ENOTSUP&&
		state.tablet_split.ratio==5000&&!wm_tablet_split_input(&state,&down),
		"a pointer or ratio request cannot move the physical hinge");
	state.hinge_posture=GUI_FOLD_FLAT;
	state.hinge_selection=GUI_FOLD_FLAT;
	wm_state_apply_layout(&state);
	check(state.tablet_split.active&&left.client_y==right.client_y&&left.client_x<right.client_x,
		"unfolding restores horizontal placement without replacing either client");
	mock.count=0;
	check(wm_frame_restore_placement(&state,&left)==0&&
		!state.tablet_split.active&&left.snap==WM_FRAME_SNAP_NONE&&
		right.snap==WM_FRAME_SNAP_NONE&&left.client_x==left.normal.x&&
		right.client_x==right.normal.x,
		"restoring one split pane returns both panes to normal placement");
	check(wm_tablet_split_begin(&state,11,12,5000)==0,
		"a split can start again after restoring a pane");
	check(wm_frame_toggle_snap(&state,&left,WM_FRAME_SNAP_LEFT)==0&&
		!state.tablet_split.active&&left.snap==WM_FRAME_SNAP_NONE&&
		right.snap==WM_FRAME_SNAP_NONE&&left.client_x==left.normal.x&&
		right.client_x==right.normal.x,
		"snapping a split pane back restores both panes");
	check(wm_tablet_split_begin(&state,11,12,5000)==0,
		"a split can start again after snapping a pane back");
	split_width=left.client_width;
	old_count=mock.count;
	check(wm_tablet_split_set_ratio(&state,7000)==0&&
		left.client_width>split_width&&right.client_width<split_width&&
		mock.count>old_count&&
		wm_mock_saw_resize(&mock,11,left.client_width,left.client_height)&&
		wm_mock_saw_resize(&mock,12,right.client_width,right.client_height),
		"changing the split ratio resizes both applications");
	split_ratio=state.tablet_split.ratio;
	errno=0;
	check(wm_tablet_split_begin(&state,13,14,6000)<0&&errno==EBUSY&&
		state.tablet_split.active&&state.tablet_split.left_id==11&&
		state.tablet_split.right_id==12&&state.tablet_split.ratio==split_ratio,
		"a second split cannot replace a live pair");
	down.input.global_x=(int64_t)left.client_x+left.client_width+
		WM_TABLET_SPLIT_DIVIDER/2;
	motion.input.global_x=down.input.global_x+80;
	up.input.global_x=motion.input.global_x;
	old_count=mock.count;
	check(wm_tablet_split_input(&state,&down)&&state.tablet_split.dragging&&
		wm_tablet_split_input(&state,&motion)&&
		wm_tablet_split_input(&state,&up)&&!state.tablet_split.dragging&&
		state.tablet_split.ratio>7000&&mock.count>old_count,
		"dragging the divider updates both application sizes and commits on release");
	split_ratio=state.tablet_split.ratio;
	check(wm_state_set_workarea(&state,52,128)==0&&
		state.tablet_split.active&&state.tablet_split.ratio==split_ratio&&
		wm_frame_workspace_geometry(&state,&workspace)==0&&
		left.client_x==workspace.x&&
		right.client_x==workspace.x+
			(int32_t)(((uint64_t)(workspace.width-WM_TABLET_SPLIT_DIVIDER)*
				split_ratio)/GUI_TABLET_SPLIT_RATIO_SCALE)+
			(int32_t)WM_TABLET_SPLIT_DIVIDER,
		"a workarea change preserves the split ratio and pane positions");
	check(gui_layout_measure(right.client_width,right.client_height,200,&metrics)==0&&
		metrics.width_class==GUI_SIZE_CLASS_COMPACT,
		"a narrow split pane on a large panel keeps the compact size class");
	left_before=(wm_frame_geometry){
		.x=left.client_x,.y=left.client_y,
		.width=left.client_width,.height=left.client_height,
	};
	right_before=(wm_frame_geometry){
		.x=right.client_x,.y=right.client_y,
		.width=right.client_width,.height=right.client_height,
	};
	state.output_width=200;
	errno=0;
	check(wm_tablet_split_set_ratio(&state,6000)<0&&errno==ENOSPC&&
		state.tablet_split.active&&state.tablet_split.ratio==split_ratio&&
		left.client_x==left_before.x&&left.client_width==left_before.width&&
		right.client_x==right_before.x&&right.client_width==right_before.width,
		"a failed split resize preserves the active pair and geometry");
	state.output_width=1200;
	state.output_height=800;
	wm_state_apply_layout(&state);
	check(state.tablet_split.active&&state.tablet_split.ratio==split_ratio,
		"restoring the original output keeps the live split");
	state.output_width=1600;
	state.output_height=900;
	wm_state_apply_layout(&state);
	check(state.tablet_split.active&&state.tablet_split.ratio==split_ratio&&
		wm_frame_workspace_geometry(&state,&workspace)==0&&
		left.client_x==workspace.x&&right.client_x>left.client_x,
		"rotation reapplies the split with the saved ratio");
	state.prefs.mode=SHELL_PREFS_MODE_DESKTOP;
	wm_state_apply_layout(&state);
	check(!state.tablet_split.active&&!state.tablet_split.dragging&&
		left.snap==WM_FRAME_SNAP_NONE&&right.snap==WM_FRAME_SNAP_NONE&&
		left.client_x==left.normal.x&&right.client_x==right.normal.x,
		"leaving Tablet reconciles the split and restores both peers");
	state.prefs.mode=SHELL_PREFS_MODE_TABLET;
	state.output_width=1600;
	state.output_height=900;
	wm_state_apply_layout(&state);
	check(wm_tablet_split_begin(&state,11,12,6000)==0,
		"a split can start again after leaving Tablet");
	state.output_width=0;
	wm_state_apply_layout(&state);
	check(!state.tablet_split.active&&left.snap==WM_FRAME_SNAP_NONE&&
		right.snap==WM_FRAME_SNAP_NONE,
		"a removed display tears down the split without dangling panes");
}

static void hinge_value(ipcbus_writer*w,int angle,const char*posture){
	ipcbus_writer_init(w,NULL,0);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"available");
	ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"angle");
	ipcbus_write_int(w,angle);
	ipcbus_write_key(w,"posture");
	ipcbus_write_string(w,posture);
	ipcbus_write_map_end(w);
}

static bool fold_layout_is(int bus,const char*path,const char*factor,const char*kind,size_t panes){
	ipcbus_result layout={0};
	if(ipcbus_read_property(bus,path,"FoldLayout",&layout)<0)return false;
	const char*f=ipcbus_view_string(ipcbus_view_get(layout.value,"desktopType"),NULL);
	const char*k=ipcbus_view_string(ipcbus_view_get(layout.value,"posture"),NULL);
	ipcbus_view r=ipcbus_view_get(layout.value,"regions");
	bool match=f&&!strcmp(f,factor)&&k&&!strcmp(k,kind)&&
		ipcbus_view_type(r)==IPCBUS_TYPE_ARRAY&&ipcbus_view_count(r)==panes;
	ipcbus_result_release(bus,&layout);
	return match;
}

static bool fold_layout_regions_is(
	int bus,const char*path,const gui_rect expected[2]
){
	ipcbus_result layout={0};
	ipcbus_view regions;
	bool match=true;
	if(ipcbus_read_property(bus,path,"FoldLayout",&layout)<0)return false;
	regions=ipcbus_view_get(layout.value,"regions");
	if(ipcbus_view_type(regions)!=IPCBUS_TYPE_ARRAY||
		ipcbus_view_count(regions)!=2)match=false;
	for(size_t index=0;match&&index<2;index++){
		ipcbus_view region=ipcbus_view_at(regions,index);
		int64_t x,y,width,height;
		match=ipcbus_view_int(ipcbus_view_get(region,"x"),&x)&&
			ipcbus_view_int(ipcbus_view_get(region,"y"),&y)&&
			ipcbus_view_int(ipcbus_view_get(region,"width"),&width)&&
			ipcbus_view_int(ipcbus_view_get(region,"height"),&height)&&
			x==expected[index].x&&y==expected[index].y&&
			width==expected[index].width&&height==expected[index].height;
	}
	ipcbus_result_release(bus,&layout);
	return match;
}

static bool fold_layout_regions_as_app(
	int bus,const char*path,const gui_rect expected[2]
){
	int app_bus=-1;
	bool match=false;
	(void)bus;
	if(seteuid(WINDOW_SESSION_APP_UID)<0)return false;
	app_bus=ipcbus_create();
	if(app_bus>=0)match=fold_layout_regions_is(app_bus,path,expected);
	if(app_bus>=0)ipcbus_destroy(app_bus);
	if(seteuid(0)<0)match=false;
	return match;
}

static void test_fold_notifications(void){
	static wm_action_mock mock;
	wm_state state;
	ipcbus_writer w;
	char sensor[64];
	int owner=ipcbus_create(),property,channel,reader=ipcbus_create();
	wm_mock_state_init(&state,&mock);
	state.bus=ipcbus_create();
	if(owner<0||reader<0||state.bus<0){check(false,"open hinge test connections");goto out;}
	state.output_width=800;
	state.output_height=600;
	state.display_info.touch=true;
	snprintf(sensor,sizeof(sensor),"/test/wm-hinge-%d",getpid());
	snprintf(state.bus_path,sizeof(state.bus_path),"/test/wm-fold-%d",getpid());
	hinge_value(&w,180,"flat");
	property=ipcbus_create_property_writer(owner,sensor,"HingeState",IPCBUS_PROP_READONLY,&w,NULL,NULL);
	ipcbus_writer_fini(&w);
	channel=ipcbus_create_channel(owner,sensor,"Changed");
	if(property<0||channel<0||wm_state_bind_hinge(&state,sensor,10)<0){
		check(false,"bind a per-output manager to the hinge channel and snapshot");
		goto out;
	}
	check(fold_layout_is(reader,state.bus_path,"tablet","flat",0),
		"the initial provider snapshot reaches the display property before any new sample");
	hinge_value(&w,90,"tabletop");
	check(ipcbus_property_set_writer(property,&w)==0,"change hinge sensor state");
	ipcbus_writer_fini(&w);
	check(ipcbus_send_channel(channel,NULL)==0&&ipcbus_poll(state.bus,1000)>=0,
		"the manager receives a hinge change");
	wm_state_dispatch_hinge(&state);
	check(fold_layout_is(reader,state.bus_path,"tablet","flat",0),
		"one adjacent tabletop sample does not flap the selected posture");
	check(wm_state_poll_timeout(&state,1000)<=WM_HINGE_STABILITY_MS,
		"one tabletop event arms an event-driven stability timer");
	wm_sleep_ms(WM_HINGE_STABILITY_MS+20U);
	wm_state_dispatch_hinge(&state);
	{
		wm_frame_geometry workspace;
		gui_rect expected[2];
		check(wm_frame_workspace_geometry(&state,&workspace)==0&&
			workspace.y>0&&gui_tabletop_regions(
				&(gui_rect){
					.x=(int32_t)workspace.x,.y=(int32_t)workspace.y,
					.width=workspace.width,.height=workspace.height,
				},state.output_height,state.hinge_gap,expected)&&
			fold_layout_regions_as_app(reader,state.bus_path,expected),
			"an app uid reads FoldLayout regions in the inset workspace coordinates");
	}
	hinge_value(&w,157,"book");
	check(ipcbus_property_set_writer(property,&w)==0&&
		ipcbus_send_channel(channel,NULL)==0&&ipcbus_poll(state.bus,1000)>=0,
		"the manager receives an adjacent book sample");
	ipcbus_writer_fini(&w);
	wm_state_dispatch_hinge(&state);
	check(fold_layout_is(reader,state.bus_path,"tablet","tabletop",2),
		"a tabletop to book jitter keeps the selected split posture");
	hinge_value(&w,90,"tabletop");
	check(ipcbus_property_set_writer(property,&w)==0&&
		ipcbus_send_channel(channel,NULL)==0&&ipcbus_poll(state.bus,1000)>=0,
		"the manager receives the return tabletop sample");
	ipcbus_writer_fini(&w);
	wm_state_dispatch_hinge(&state);
	hinge_value(&w,180,"flat");
	check(ipcbus_property_set_writer(property,&w)==0&&
		ipcbus_send_channel(channel,NULL)==0&&ipcbus_poll(state.bus,1000)>=0,
		"the manager receives one flat boundary sample");
	ipcbus_writer_fini(&w);
	wm_state_dispatch_hinge(&state);
	check(fold_layout_is(reader,state.bus_path,"tablet","tabletop",2),
		"one flat boundary sample does not tear down tabletop");
	hinge_value(&w,90,"tabletop");
	check(ipcbus_property_set_writer(property,&w)==0&&
		ipcbus_send_channel(channel,NULL)==0&&ipcbus_poll(state.bus,1000)>=0,
		"the manager receives a flat boundary reversal");
	ipcbus_writer_fini(&w);
	wm_state_dispatch_hinge(&state);
	check(fold_layout_is(reader,state.bus_path,"tablet","tabletop",2),
		"a flat/tabletop boundary jitter keeps the split");
	state.rotation=90;
	wm_state_apply_layout(&state);
	state.hinge_dirty=true;
	wm_state_dispatch_hinge(&state);
	check(fold_layout_is(reader,state.bus_path,"tablet","book",0),
		"a vertical output rotation publishes book and suppresses the split");
	state.rotation=0;
	wm_state_apply_layout(&state);
	state.hinge_dirty=true;
	wm_state_dispatch_hinge(&state);
	check(fold_layout_is(reader,state.bus_path,"tablet","tabletop",2),
		"returning to a horizontal rotation restores tabletop regions");
	(void)ipcbus_destroy(owner);
	owner=-1;
	check(ipcbus_poll(state.bus,1000)>=0,"the manager receives provider hangup");
	wm_state_dispatch_hinge(&state);
	check(fold_layout_is(reader,state.bus_path,"phone","unknown",0),
		"provider removal clears both regions and restores capability policy");
out:
	if(owner>=0)(void)ipcbus_destroy(owner);
	if(reader>=0)(void)ipcbus_destroy(reader);
	if(state.bus>=0)(void)ipcbus_destroy(state.bus);
	gui_window_client_close(&state.manager);
}

static bool fold_dock_step(wm_state*state){
	state->output_check_pending=true;
	state->output_check_ms=0;
	return wm_state_step(state,0)==0;
}

/* Without a hinge, a measured touch panel still tells the shell when a dock comes and goes. */
static void test_fold_dock(void){
	static wm_action_mock mock;
	wm_state state;
	int reader=ipcbus_create();
	wm_mock_state_init(&state,&mock);
	state.bus=ipcbus_create();
	if(reader<0||state.bus<0){check(false,"open dock test connections");goto out;}
	state.changed_channel=state.workarea_property=state.activity_property=state.ime_property=-1;
	state.safe_area_property=state.navigation_property=state.output_event_subscription=-1;
	state.running=true;
	shell_prefs_init(&state.prefs);
	snprintf(state.bus_path,sizeof(state.bus_path),"/test/wm-dock-%d",getpid());
	mock.output->caps.features|=WINDOW_FEATURE_TOUCH_INPUT|WINDOW_FEATURE_PHYSICAL_SIZE;
	mock.output->caps.width=2000;
	mock.output->caps.height=1200;
	mock.output->caps.width_mm=214;
	mock.output->caps.height_mm=128;
	mock.output->caps.dpi_x=mock.output->caps.dpi_y=240;
	check(fold_dock_step(&state)&&fold_layout_is(reader,state.bus_path,"tablet","unknown",0),
		"a hinge-less touch tablet publishes its layout");
	mock.output->caps.features|=WINDOW_FEATURE_KEYBOARD_DOCK;
	check(fold_dock_step(&state)&&fold_layout_is(reader,state.bus_path,"desktop","unknown",0),
		"docking the tablet publishes the desktop layout");
	mock.output->caps.features&=~WINDOW_FEATURE_KEYBOARD_DOCK;
	check(fold_dock_step(&state)&&fold_layout_is(reader,state.bus_path,"tablet","unknown",0),
		"undocking restores the tablet layout");
	mock.output->caps.features|=WINDOW_FEATURE_KEYBOARD_INPUT;
	check(fold_dock_step(&state)&&fold_layout_is(reader,state.bus_path,"tablet","unknown",0),
		"a keyboard without a mouse keeps the tablet layout");
	mock.output->caps.features|=WINDOW_FEATURE_POINTER_INPUT;
	check(fold_dock_step(&state)&&fold_layout_is(reader,state.bus_path,"desktop","unknown",0),
		"a keyboard and a mouse publish the desktop layout");
	mock.output->caps.features&=~(WINDOW_FEATURE_KEYBOARD_INPUT|WINDOW_FEATURE_POINTER_INPUT);
	check(fold_dock_step(&state)&&fold_layout_is(reader,state.bus_path,"tablet","unknown",0),
		"unplugging them restores the tablet layout");
	mock.output->caps.features&=~WINDOW_FEATURE_TOUCH_INPUT;
	check(fold_dock_step(&state)&&fold_layout_is(reader,state.bus_path,"desktop","unknown",0),
		"a published layout stays current after touch goes away");
out:
	if(reader>=0)(void)ipcbus_destroy(reader);
	if(state.bus>=0)(void)ipcbus_destroy(state.bus);
	gui_window_client_close(&state.manager);
}

static bool tablet_refresh(wm_state*state){
	state->output_check_ms=0;
	return wm_refresh_output(state)==0;
}

static wm_frame*tablet_test_frame(uint32_t client_id,uint32_t frame_id){
	wm_frame*frame=calloc(1,sizeof(*frame));
	if(!frame)abort();
	*frame=(wm_frame){
		.client_id=client_id,.frame_id=frame_id,.client_birth=1,.frame_birth=2,
		.client_x=100,.client_y=200,.client_width=900,.client_height=600,
		.client_border_width=WM_BORDER_WIDTH,.alive=true,.visible=true,
	};
	return frame;
}

/* An open window loses its frame with the keyboard and mouse, and gets one with them. */
static void test_tablet_frameless(void){
	static wm_action_mock mock;
	static wm_state state;
	const uint32_t both=WINDOW_FEATURE_KEYBOARD_INPUT|WINDOW_FEATURE_POINTER_INPUT;
	wm_frame*frames[2]={0};
	size_t first;
	wm_mock_state_init(&state,&mock);
	if((state.bus=ipcbus_create())<0)abort();
	state.fold_property=-1;
	state.running=true;
	shell_prefs_init(&state.prefs);
	state.frames=frames;
	state.frame_capacity=2;
	mock.output->caps.features|=WINDOW_FEATURE_TOUCH_INPUT|WINDOW_FEATURE_PHYSICAL_SIZE|both;
	mock.output->caps.width=2000;
	mock.output->caps.height=1200;
	mock.output->caps.width_mm=214;
	mock.output->caps.height_mm=128;
	mock.output->caps.dpi_x=mock.output->caps.dpi_y=240;
	mock.sync_window=true;
	mock.sync_info=(gui_window_manager_window){
		.id=11,.birth=1,.owner_pid=1,.owner_tgid=1,.owner_uid=1,.owner_gid=1,.owner_bus=1,
		.desktop_id=1,.x=100,.y=200,.width=900,.height=600,.opacity=255,.generation=1,
		.border_width=WM_BORDER_WIDTH,.format=WINDOW_FORMAT_ARGB8888,
		.flags=WINDOW_STATE_VISIBLE|WINDOW_STATE_OPAQUE,.title="app",
	};
	check(tablet_refresh(&state)&&state.form_factor==GUI_FORM_FACTOR_DESKTOP&&!state.mobile_layout,
		"a tablet with a keyboard and a mouse is a desktop");
	frames[0]=tablet_test_frame(11,21);
	state.frame_count=1;
	first=mock.count;
	mock.output->caps.features&=~both;
	check(tablet_refresh(&state)&&state.form_factor==GUI_FORM_FACTOR_TABLET&&
		state.mobile_layout&&state.tablet_layout,
		"without them it is a tablet, laid out like a phone");
	check(!state.frame_count&&!mock.sync_info.x&&mock.sync_info.y==(int64_t)state.status_h&&
		mock.sync_info.width==2000&&
		mock.sync_info.height==1200-state.status_h-state.nav_h&&
		wm_mock_action_since(&mock,first,WM_TEST_SET_BORDER,11,0),
		"the open window loses its frame and border and fills the screen");
	mock.sync_info.border_width=0;
	mock.output->caps.features|=WINDOW_FEATURE_POINTER_INPUT;
	check(tablet_refresh(&state)&&state.tablet_layout&&state.mobile_layout,
		"a mouse alone keeps the tablet");
	first=mock.count;
	mock.output->caps.features|=WINDOW_FEATURE_KEYBOARD_INPUT;
	check(tablet_refresh(&state)&&state.form_factor==GUI_FORM_FACTOR_DESKTOP&&!state.mobile_layout&&
		mock.count>first&&mock.actions[first].action==WM_TEST_SET_BORDER&&
		mock.actions[first].id==11&&mock.actions[first].width==WM_BORDER_WIDTH,
		"with both again the open window gets the border its frame needs");
	check(state.unframed_birth==1,"it is no new window, which would take the focus with its frame");
	/* Turned as the keyboard and mouse go: a maximized window has no use for the desktop's new size. */
	mock.sync_info.border_width=WM_BORDER_WIDTH;
	frames[0]=tablet_test_frame(11,21);
	frames[0]->maximized=frames[0]->normal_valid=true;
	frames[0]->normal=(wm_frame_geometry){.x=100,.y=200,.width=900,.height=600};
	state.frame_count=1;
	first=mock.count=0;
	mock.output->caps.features&=~both;
	mock.output->caps.width=1200,mock.output->caps.height=2000;
	mock.output->caps.width_mm=128,mock.output->caps.height_mm=214;
	check(tablet_refresh(&state)&&state.tablet_layout&&state.mobile_layout&&!state.frame_count&&
		mock.sync_info.width==1200&&mock.sync_info.height==2000-state.status_h-state.nav_h,
		"a tablet turned as it is undocked has the window fill the screen");
	for(size_t index=0;index<mock.count;index++)
		if(mock.actions[index].action==WM_TEST_RESIZE&&mock.actions[index].id==11)first++;
	check(first==1,"and gives it that size once, without the size of a desktop first");
	mock.sync_info.border_width=0;
	mock.output->caps.features|=both;
	mock.output->caps.width=2000,mock.output->caps.height=1200;
	mock.output->caps.width_mm=214,mock.output->caps.height_mm=128;
	check(tablet_refresh(&state)&&!state.mobile_layout,"turned back and docked it is a desktop again");
	state.prefs.mode=SHELL_PREFS_MODE_TABLET;
	wm_state_apply_layout(&state);
	check(state.form_factor==GUI_FORM_FACTOR_TABLET&&state.mobile_layout,
		"the tablet mode a user chose holds with a keyboard and a mouse attached");
	state.prefs.mode=SHELL_PREFS_MODE_DESKTOP;
	mock.output->caps.features&=~both;
	check(tablet_refresh(&state)&&state.form_factor==GUI_FORM_FACTOR_DESKTOP&&!state.mobile_layout,
		"the desktop mode a user chose holds without them");
	/* The shell is not told of such a panel, and shows its desktop. */
	state.prefs.mode=SHELL_PREFS_MODE_AUTO;
	mock.output->caps.features&=~WINDOW_FEATURE_PHYSICAL_SIZE;
	mock.output->caps.width_mm=mock.output->caps.height_mm=0;
	check(tablet_refresh(&state)&&state.form_factor==GUI_FORM_FACTOR_TABLET&&!state.mobile_layout,
		"a wide touch panel of unknown size keeps the frames");
	state.prefs.mode=SHELL_PREFS_MODE_TABLET;
	wm_state_apply_layout(&state);
	check(state.mobile_layout,"unless the user chose the tablet mode, which the shell knows");
	wm_configuration_test_clear(&state);
	ipcbus_destroy(state.bus);
	gui_window_client_close(&state.manager);
}

/* Frames made for windows that were there go right over them, and leave the order as it was. */
static void test_tablet_frame_order(void){
	static const uint32_t order[]={11,21,13,12,22,14};
	static wm_action_mock mock;
	static wm_state state;
	wm_frame*frames[2];
	size_t raised=0;
	bool same=true;
	wm_mock_state_init(&state,&mock);
	if((state.bus=ipcbus_create())<0)abort();
	state.running=true;
	state.output_width=1200;
	state.output_height=800;
	shell_prefs_init(&state.prefs);
	frames[0]=tablet_test_frame(12,22);
	frames[1]=tablet_test_frame(11,21);
	state.frames=frames;
	state.frame_count=state.frame_capacity=2;
	wm_test_window_fixture=true;
	wm_test_window_count=4;
	for(uint32_t index=0;index<4U;index++)
		wm_test_windows[index]=(gui_window_manager_window){
			.id=11U+index,.birth=1,.index=index,.flags=WINDOW_STATE_VISIBLE,.desktop_id=1,
			.x=100,.y=200,.width=900,.height=600,.border_width=WM_BORDER_WIDTH,.title="app",
		};
	wm_test_windows[0].z=1,wm_test_windows[1].z=3,wm_test_windows[2].z=2,wm_test_windows[3].z=9;
	wm_test_windows[3].role=WINDOW_ROLE_SHELL;
	wm_test_focused_id=state.raised_focus_id=state.reported_focus_id=12;
	state.locked=state.frames_unstacked=true;
	check(wm_state_step(&state,0)==0&&state.frames_unstacked&&
		!wm_mock_action_since(&mock,0,WM_TEST_RAISE,11,0),"nothing is put over a lock");
	state.locked=false;
	mock.count=0;
	check(wm_state_step(&state,0)==0&&!state.frames_unstacked&&wm_test_focused_id==12,
		"new frames are put to their windows, and the focus stays");
	for(size_t index=0;index<mock.count;index++){
		if(mock.actions[index].action!=WM_TEST_RAISE)continue;
		same=same&&raised<ARRAY_SIZE(order)&&mock.actions[index].id==order[raised];
		raised++;
	}
	check(same&&raised==ARRAY_SIZE(order),"each is right over its own, in the order the windows had");
	wm_test_window_fixture=false;
	wm_test_window_count=0;
	wm_test_focused_id=0;
	free(frames[0]);
	free(frames[1]);
	wm_configuration_test_clear(&state);
	ipcbus_destroy(state.bus);
	gui_window_client_close(&state.manager);
}

/* Whether the window's way to or from the screen is an animation; waits for its end. */
static bool tablet_moves(wm_state*state,uint32_t id,bool open){
	uint64_t until=wm_now_ms()+2000U;
	bool moves;
	check((open?wm_test_show_window(state,id):
		wm_dispatch_frame_request(state,WM_FRAME_REQUEST_MINIMIZE,id))==0,
		open?"show the window":"put the window away");
	moves=state->transition.active;
	while(state->transition.active&&wm_now_ms()<until)if(wm_state_step(state,0)<0)break;
	check(!state->transition.active&&
		open==((wm_test_windows[id-11U].flags&WINDOW_STATE_VISIBLE)!=0),"the window gets there");
	return moves;
}

/* An E-ink tablet has no frames either, but no animation: each picture of one takes a refresh. */
static void test_tablet_eink(void){
	static wm_action_mock mock;
	static wm_state state;
	static const shell_prefs_mode modes[]={SHELL_PREFS_MODE_TABLET,SHELL_PREFS_MODE_EINK};
	wm_mock_state_init(&state,&mock);
	if((state.bus=ipcbus_create())<0)abort();
	state.fold_property=-1;
	state.running=true;
	shell_prefs_init(&state.prefs);
	mock.output->caps.features|=WINDOW_FEATURE_TOUCH_INPUT|WINDOW_FEATURE_PHYSICAL_SIZE;
	mock.output->caps.width=2000,mock.output->caps.height=1200;
	mock.output->caps.width_mm=214,mock.output->caps.height_mm=128;
	mock.output->caps.dpi_x=mock.output->caps.dpi_y=240;
	wm_test_window_fixture=true;
	for(size_t index=0;index<ARRAY_SIZE(modes);index++){
		const bool moving=modes[index]!=SHELL_PREFS_MODE_EINK;
		wm_test_window_count=2;
		for(uint32_t id=0;id<2U;id++)
			wm_test_windows[id]=(gui_window_manager_window){
				.id=11U+id,.birth=1U+id,.index=id,.flags=WINDOW_STATE_OPAQUE,.desktop_id=1,
				.width=2000,.height=1000,.opacity=255,.title="app",
			};
		state.prefs.mode=modes[index];
		check(tablet_refresh(&state),"read the tablet's panel");
		wm_state_apply_layout(&state);
		check(state.form_factor==GUI_FORM_FACTOR_TABLET&&state.mobile_layout&&!state.frame_count,
			moving?"a tablet has no frames":"an E-ink tablet has no frames");
		check(tablet_moves(&state,11,true)==moving,
			moving?"a window opens with an animation":"on E-ink a window opens at once");
		check(tablet_moves(&state,12,true)==moving,
			moving?"and another over it":"and another over it, too");
		check(tablet_moves(&state,12,false)==moving,
			moving?"a window goes away with an animation":"on E-ink a window goes away at once");
		check(tablet_moves(&state,12,true)==moving,
			moving?"it comes back with one":"it comes back at once");
	}
	wm_test_window_fixture=false;
	wm_test_window_count=0;
	wm_test_focused_id=0;
	wm_configuration_test_clear(&state);
	ipcbus_destroy(state.bus);
	gui_window_client_close(&state.manager);
}

/* A side that is gone by the time it has its place is no split, whatever its frame still says. */
static void test_tablet_split_hidden(void){
	static wm_action_mock mock;
	static wm_state state;
	wm_frame*frames[2];
	wm_mock_state_init(&state,&mock);
	if((state.bus=ipcbus_create())<0)abort();
	state.running=true;
	state.output_width=1200;
	state.output_height=800;
	state.manager.manager_claimed=true;
	shell_prefs_init(&state.prefs);
	state.prefs.mode=SHELL_PREFS_MODE_TABLET;
	wm_state_apply_layout(&state);
	wm_test_window_fixture=true;
	wm_test_window_count=2;
	for(uint32_t index=0;index<2U;index++)
		wm_test_windows[index]=(gui_window_manager_window){
			.id=11U+index,.birth=1,.index=index,.flags=WINDOW_STATE_VISIBLE,.desktop_id=1,
			.x=100,.y=200,.width=900,.height=600,.border_width=WM_BORDER_WIDTH,.title="app",
		};
	for(uint32_t hidden=0;hidden<2U;hidden++){
		frames[0]=tablet_test_frame(11,21);
		frames[1]=tablet_test_frame(12,22);
		state.frames=frames;
		state.frame_count=state.frame_capacity=2;
		wm_test_windows[hidden].flags=0;
		errno=0;
		check(wm_tablet_split_begin(&state,11,12,5000)<0&&errno==EBUSY&&
			!state.tablet_split.active,"no split is made with a side that is not seen");
		check(!state.frame_count&&!wm_tablet_window_framed(&state,11)&&
			!wm_tablet_window_framed(&state,12),"and neither window keeps a frame of it");
		wm_test_windows[hidden].flags=WINDOW_STATE_VISIBLE;
	}
	frames[0]=tablet_test_frame(11,21);
	frames[1]=tablet_test_frame(12,22);
	state.frames=frames;
	state.frame_count=state.frame_capacity=2;
	check(wm_tablet_split_begin(&state,11,12,5000)==0&&state.tablet_split.active,
		"it is made once both are seen");
	wm_test_window_fixture=false;
	wm_test_window_count=0;
	free(frames[0]);
	free(frames[1]);
	wm_configuration_test_clear(&state);
	ipcbus_destroy(state.bus);
	gui_window_client_close(&state.manager);
}

/* Applications that were put away are shown for a split or to float, and put away again if it fails. */
static void test_tablet_open_hidden(void){
	static wm_action_mock mock;
	static wm_state state;
	wm_frame*frames[2];
	wm_mock_state_init(&state,&mock);
	if((state.bus=ipcbus_create())<0)abort();
	state.running=true;
	state.output_width=1200;
	state.output_height=800;
	state.manager.manager_claimed=true;
	state.manager.caps.features|=WINDOW_FEATURE_BORDER;
	shell_prefs_init(&state.prefs);
	state.prefs.mode=SHELL_PREFS_MODE_TABLET;
	wm_state_apply_layout(&state);
	wm_test_window_fixture=true;
	wm_test_window_count=3;
	for(uint32_t index=0;index<3U;index++)
		wm_test_windows[index]=(gui_window_manager_window){
			.id=11U+index,.birth=1,.index=index,.desktop_id=1,
			.x=100,.y=200,.width=900,.height=600,.border_width=WM_BORDER_WIDTH,.title="app",
		};
	wm_test_windows[2].role=WINDOW_ROLE_SHELL;
	wm_test_windows[2].flags=WINDOW_STATE_VISIBLE;
	state.shell_window_id=wm_test_focused_id=13;
	frames[0]=tablet_test_frame(11,21);
	frames[1]=tablet_test_frame(12,22);
	frames[0]->visible=frames[1]->visible=false;
	frames[1]->minimized=true;
	state.frames=frames;
	state.frame_count=state.frame_capacity=2;
	state.output_width=200;
	check(wm_tablet_split_open(&state,11,12,11,0)<0&&errno==ENOSPC&&
		!wm_mock_action_since(&mock,0,WM_TEST_SET_VISIBLE,11,1),
		"nothing is shown for a pair that has no room");
	check(wm_tablet_layouts(&state)==WM_SCENE_LAYOUT_FLOAT,"and the Scene offers no split there");
	state.output_width=1200;
	check(wm_tablet_layouts(&state)==(WM_SCENE_LAYOUT_SPLIT|WM_SCENE_LAYOUT_FLOAT),
		"with room it offers both");
	check(wm_tablet_split_open(&state,11,13,11,0)<0&&errno==ENOENT&&!wm_test_windows[0].flags,
		"the shell is no side of a split");
	wm_test_capabilities[1]=WINDOW_WINDOW_CAPABILITY_RESIZE;
	check(wm_tablet_split_open(&state,11,12,11,0)<0&&errno==ENOTSUP&&
		!wm_test_windows[0].flags&&!wm_test_windows[1].flags,
		"nor is an application that cannot be split");
	wm_test_capabilities[1]=0;
	mock.transient_action=WM_TEST_ACTIVATE;
	mock.transient_id=12;
	mock.transient_error=ENOENT;
	mock.transient_failures=1;
	check(wm_tablet_split_open(&state,11,12,12,0)<0&&errno==ENOENT&&!state.tablet_split.active&&
		!wm_test_windows[0].flags&&!wm_test_windows[1].flags&&frames[1]->minimized&&
		wm_test_focused_id==13,"a split that fails leaves both as they were, and the focus too");
	mock.transient_failures=0;
	check(wm_tablet_split_open(&state,11,12,12,0)==0&&state.tablet_split.active&&
		state.tablet_split.left_id==11&&state.tablet_split.right_id==12&&
		wm_test_windows[0].flags&&wm_test_windows[1].flags&&!frames[1]->minimized&&
		wm_test_focused_id==12,"a split shows both, and the one it was asked from has the focus");
	/* From the gesture: the application in front, and one that is put away. */
	wm_tablet_split_forget(&state,11);
	wm_test_windows[1].flags=0;
	frames[1]->visible=false;
	wm_test_focused_id=11;
	check(wm_gesture_split_windows(&state)==0&&state.gesture_extra->layout_pending==WM_LAYOUT_MODE_SPLIT&&
		state.gesture_extra->layout_target_count==1&&state.gesture_extra->layout_targets[0]==12,
		"the chooser offers what is put away, and not the shell");
	check(wm_gesture_choose_layout(&state,WM_LAYOUT_MODE_SPLIT,11,12)==1&&
		state.tablet_split.active&&state.tablet_split.left_id==11&&!state.gesture_extra->layout_pending&&
		!state.gesture_extra->split_ids[0]&&wm_test_windows[1].flags&&wm_test_focused_id==11&&
		state.navigation_action==WM_NAV_ACTION_LAYOUT,
		"what is chosen there makes a tablet's split, with its divider");
	wm_tablet_split_forget(&state,11);
	check(wm_gesture_float_window(&state)==0&&frames[0]->floating&&!state.gesture_extra->layout_pending,
		"the application in front floats without a choice");
	frames[1]->visible=false;
	frames[1]->minimized=true;
	wm_test_windows[1].flags=0;
	check(wm_tablet_float_open(&state,12)==0&&frames[1]->floating&&!frames[1]->minimized&&
		wm_test_windows[1].flags&&wm_test_focused_id==12,"so does one that is put away");
	/* The same by key, for 11 with 12 floating beside it. */
	wm_gesture_extra*extra=state.gesture_extra;
	uint64_t revision=state.navigation_revision;
	wm_test_key(&state,13,KEY_LEFTMETA,1);
	wm_test_key(&state,13,KEY_LEFT,1);
	check(state.navigation_revision==revision,"the shell has no place by key");
	wm_test_key(&state,12,KEY_RIGHT,1);
	check(extra->layout_pending==WM_LAYOUT_MODE_SPLIT&&extra->layout_source_id==12&&
		extra->layout_target_count==1&&extra->layout_targets[0]==11&&
		state.navigation_action==WM_NAV_ACTION_LAYOUT_SPLIT&&state.navigation_window==12&&
		state.navigation_edge==WINDOW_GESTURE_EDGE_RIGHT,
		"Meta+Right asks what goes beside a floating window, which gets the right side");
	check(wm_gesture_choose_layout(&state,WM_LAYOUT_MODE_SPLIT,11,0)<0&&errno==ESTALE&&
		wm_gesture_choose_layout(&state,WM_LAYOUT_MODE_SPLIT,12,0)==0&&!extra->layout_pending&&
		frames[1]->floating&&!state.tablet_split.active,"choosing none leaves it as it was");
	wm_test_key(&state,12,KEY_RIGHT,1);
	check(wm_gesture_choose_layout(&state,WM_LAYOUT_MODE_SPLIT,12,11)==1&&state.tablet_split.active&&
		state.tablet_split.left_id==11&&state.tablet_split.right_id==12&&wm_test_focused_id==12,
		"and choosing one puts it on the left");
	uint32_t left=frames[0]->client_width,right=frames[1]->client_width;
	wm_test_key(&state,12,KEY_RIGHT,1);
	check(state.tablet_split.right_id==12,"a side stays where it is");
	wm_test_key(&state,12,KEY_LEFT,1);
	check(state.tablet_split.active&&state.tablet_split.left_id==12&&state.tablet_split.right_id==11&&
		frames[1]->client_x<frames[0]->client_x&&frames[1]->client_width==left&&
		frames[0]->client_width==right&&frames[1]->snap==WM_FRAME_SNAP_LEFT&&
		frames[0]->snap==WM_FRAME_SNAP_RIGHT,"or trades places with the other");
	wm_test_key(&state,12,KEY_UP,1);
	check(!state.tablet_split.active&&!wm_tablet_window_framed(&state,11)&&
		!wm_tablet_window_framed(&state,12),"Meta+Up ends the split, also for one that floated before");
	wm_test_key(&state,12,KEY_DOWN,1);
	check(frames[1]->floating&&!frames[1]->minimized,"Meta+Down floats what fills the screen");
	wm_test_key(&state,12,KEY_DOWN,1);
	check(frames[1]->minimized&&!frames[1]->visible,"and puts away what floats");
	wm_test_key(&state,12,KEY_LEFTMETA,0);
	revision=state.navigation_revision;
	wm_test_key(&state,11,KEY_RIGHT,1);
	check(state.navigation_revision==revision&&!extra->layout_pending,"an arrow alone does nothing");
	wm_test_window_fixture=false;
	wm_test_window_count=0;
	free(state.gesture_extra);
	state.gesture_extra=NULL;
	free(frames[0]);
	free(frames[1]);
	wm_configuration_test_clear(&state);
	ipcbus_destroy(state.bus);
	gui_window_client_close(&state.manager);
}

/* Only a side of the split and a floating window have a frame, and lose it when that ends. */
static void test_tablet_split_frames(void){
	static wm_action_mock mock;
	static wm_state state;
	wm_frame*frames[2]={0};
	wm_mock_state_init(&state,&mock);
	if((state.bus=ipcbus_create())<0)abort();
	state.running=true;
	state.output_width=1200;
	state.output_height=800;
	state.manager.manager_claimed=true;
	shell_prefs_init(&state.prefs);
	state.prefs.mode=SHELL_PREFS_MODE_TABLET;
	wm_state_apply_layout(&state);
	frames[0]=tablet_test_frame(11,21);
	frames[1]=tablet_test_frame(12,22);
	state.frames=frames;
	state.frame_count=state.frame_capacity=2;
	check(!wm_tablet_window_framed(&state,11)&&!wm_tablet_window_framed(&state,12),
		"a tablet's window has no frame of its own");
	check(wm_tablet_split_begin(&state,11,12,5000)==0&&
		wm_tablet_window_framed(&state,11)&&wm_tablet_window_framed(&state,12)&&
		!wm_tablet_window_framed(&state,13)&&!state.frames_stale,
		"both sides of a split are framed, and no other window");
	check(wm_frame_toggle_maximize(&state,frames[0])==0&&!state.tablet_split.active&&
		!wm_tablet_window_framed(&state,11)&&!wm_tablet_window_framed(&state,12)&&
		state.frames_stale&&wm_state_poll_timeout(&state,-1)==16,
		"maximizing a side ends the split, and both frames are to go at the next step");
	state.frames_stale=false;
	check(wm_tablet_float_begin(&state,11)==0&&wm_tablet_window_framed(&state,11)&&
		!wm_tablet_window_framed(&state,12),
		"a floating window is framed");
	check(wm_frame_toggle_maximize(&state,frames[0])==0&&
		!wm_tablet_window_framed(&state,11)&&state.frames_stale,
		"maximizing it takes the frame away");
	check(wm_tablet_float_begin(&state,11)==0,"it can float again");
	state.prefs.mode=SHELL_PREFS_MODE_DESKTOP;
	wm_state_apply_layout(&state);
	state.prefs.mode=SHELL_PREFS_MODE_TABLET;
	wm_state_apply_layout(&state);
	check(!wm_tablet_window_framed(&state,11),"a stay on the desktop ends the floating");
	free(frames[0]);
	free(frames[1]);
	ipcbus_destroy(state.bus);
	gui_window_client_close(&state.manager);
}

int window_manager_tablet_split_selftest_main(int argc,char**argv){
	(void)argc;(void)argv;
	failures=0;
	test_tablet_split_layout();
	test_tablet_split_manager();
	test_tablet_frameless();
	test_tablet_frame_order();
	test_tablet_eink();
	test_tablet_split_hidden();
	test_tablet_open_hidden();
	test_tablet_split_frames();
	test_fold_notifications();
	test_fold_dock();
	if(failures){
		printf("ff-tablet-split: %u failure(s)\n",failures);
		return 1;
	}
	puts("ff-tablet-split: all checks passed");
	return 0;
}

static void test_tablet_float_layout(void){
	gui_tablet_float_layout layout;
	gui_rect workspace={.x=0,.y=0,.width=1200,.height=700};
	check(gui_tablet_float_layout_make(
		&workspace,0,200,200,&layout
	)==0&&layout.bounds.width==800&&layout.bounds.height==525&&
		layout.bounds.x==200&&layout.bounds.y==87,
		"tablet floating geometry centres a two-thirds workspace window");
	check(gui_tablet_float_layout_make(
		&workspace,1,200,200,&layout
	)==0&&layout.inset==32&&layout.bounds.x==232&&layout.bounds.y==119,
		"successive floating windows cascade without leaving the workspace");
	errno=0;
	check(gui_tablet_float_layout_make(
		&workspace,0,1201,200,&layout
	)<0&&errno==ENOSPC,
		"a floating window larger than the workspace is refused");
}

static void test_tablet_float_manager(void){
	wm_state state;
	static wm_action_mock mock;
	wm_frame frame={
		.client_id=31,.frame_id=41,.alive=true,.visible=true,
		.client_x=10,.client_y=80,.client_width=200,.client_height=150,
		.client_border_width=WM_BORDER_WIDTH,
	};
	wm_frame peer={
		.client_id=32,.frame_id=42,.alive=true,.visible=true,
		.client_x=800,.client_y=80,.client_width=300,.client_height=300,
		.client_border_width=WM_BORDER_WIDTH,
	};
	wm_frame*frames[]={&frame,&peer};
	wm_frame_geometry origin;
	wm_frame_geometry peer_origin;
	uint32_t width,height;
	wm_mock_state_init(&state,&mock);
	state.output_width=1200;
	state.output_height=800;
	state.tablet_layout=true;
	gui_form_factor_policy_init(&state.form_policy,GUI_FORM_FACTOR_TABLET);
	state.frames=frames;
	state.frame_count=1;
	check(wm_tablet_float_begin(&state,31)==0&&frame.visible&&!frame.minimized&&
		frame.snap==WM_FRAME_SNAP_NONE&&!frame.maximized&&mock.count>0&&
		frame.client_width>=WM_MIN_CLIENT_WIDTH&&frame.normal_valid,
		"tablet floating placement restores a normal decorated window");
	width=frame.client_width;
	height=frame.client_height;
	check(wm_move_frame(&state,&frame,100,120)==0&&
		frame.client_x==100&&frame.client_y==120,
		"a tablet floating window can be moved");
	origin=(wm_frame_geometry){
		.x=frame.client_x,.y=frame.client_y,
		.width=frame.client_width,.height=frame.client_height,
	};
	check(wm_frame_resize_border(
		&state,&frame,&origin,
		WINDOW_INPUT_REGION_BORDER_RIGHT|WINDOW_INPUT_REGION_BORDER_BOTTOM,
		60,40
	)==0&&frame.client_width==width+60&&frame.client_height==height+40,
		"a tablet floating window can be resized from its border");
	check(wm_frame_minimize(&state,&frame)==0&&frame.minimized&&!frame.visible,
		"a tablet floating window can be minimized");
	check(wm_frame_restore(&state,&frame)==0&&!frame.minimized&&frame.visible,
		"a minimized tablet floating window can be restored");
	state.frame_count=2;
	check(wm_tablet_split_begin(&state,31,32,6000)==0&&
		state.tablet_split.active,
		"a floating window can start from a live split");
	peer_origin=(wm_frame_geometry){
		.x=peer.client_x,.y=peer.client_y,
		.width=peer.client_width,.height=peer.client_height,
	};
	mock.transient_action=WM_TEST_RESIZE;
	mock.transient_id=31;
	mock.transient_failures=1;
	mock.transient_error=EIO;
	errno=0;
	check(wm_tablet_float_begin(&state,31)<0&&errno==EIO&&
		state.tablet_split.active&&
		peer.client_x==peer_origin.x&&peer.client_y==peer_origin.y&&
		peer.client_width==peer_origin.width&&peer.client_height==peer_origin.height,
		"a failed float leaves the split and its peer unchanged");
	mock.transient_failures=0;
	check(wm_tablet_float_begin(&state,31)==0&&!state.tablet_split.active&&
		frame.snap==WM_FRAME_SNAP_NONE&&peer.snap==WM_FRAME_SNAP_NONE,
		"a successful float tears down the split only after placement");
}

int window_manager_tablet_float_selftest_main(int argc,char**argv){
	(void)argc;(void)argv;
	failures=0;
	test_tablet_float_layout();
	test_tablet_float_manager();
	if(failures){
		printf("ff-tablet-float: %u failure(s)\n",failures);
		return 1;
	}
	puts("ff-tablet-float: all checks passed");
	return 0;
}

/* Applications scale to the layout a television's manager publishes, not to the sink alone. */
static void test_tv_layout_published(void){
	static wm_action_mock mock;
	wm_state state;
	ipcbus_result layout={0};
	int reader=ipcbus_create();
	wm_mock_state_init(&state,&mock);
	state.bus=ipcbus_create();
	if(reader<0||state.bus<0){check(false,"open television test connections");goto out;}
	state.changed_channel=state.workarea_property=state.activity_property=state.ime_property=-1;
	state.safe_area_property=state.navigation_property=state.output_event_subscription=-1;
	state.running=true;
	shell_prefs_init(&state.prefs);
	snprintf(state.bus_path,sizeof(state.bus_path),"/test/wm-tv-%d",getpid());
	mock.output->caps.features|=WINDOW_FEATURE_EXTERNAL_OUTPUT;
	mock.output->caps.width=1920;
	mock.output->caps.height=1080;
	check(fold_dock_step(&state)&&
		ipcbus_read_property(reader,state.bus_path,"FoldLayout",&layout)<0,
		"an ordinary external monitor publishes no layout");
	mock.output->caps.features|=WINDOW_FEATURE_TV_SINK;
	check(fold_dock_step(&state)&&fold_layout_is(reader,state.bus_path,"tv","unknown",0),
		"a television publishes the TV layout");
	state.mode_set=true;
	state.output_mode=SHELL_PREFS_MODE_DESKTOP;
	wm_state_apply_layout(&state);
	check(fold_dock_step(&state)&&fold_layout_is(reader,state.bus_path,"desktop","unknown",0),
		"a television run as a desktop publishes the desktop layout");
out:
	if(reader>=0)(void)ipcbus_destroy(reader);
	if(state.bus>=0)(void)ipcbus_destroy(state.bus);
	gui_window_client_close(&state.manager);
}

int window_manager_tv_selftest_main(int argc,char**argv){
	static wm_action_mock mock;
	static wm_state state;
	wm_frame_geometry geometry={.width=1920,.height=1080};
	(void)argc;(void)argv;
	failures=0;
	wm_mock_state_init(&state,&mock);
	state.output_width=1920;
	state.output_height=1080;
	state.prefs.mode=SHELL_PREFS_MODE_TV;
	state.configured_dpi=SHELL_PREFS_DPI_DEFAULT;
	wm_state_apply_layout(&state);
	check(state.form_factor==GUI_FORM_FACTOR_TV&&state.mobile_layout&&
		!state.tablet_layout&&!state.form_policy.decorations&&
		!state.status_h&&!state.nav_h,
		"a television runs one unframed task without bars");
	wm_tv_clip_geometry(&state,&geometry);
	check(geometry.x==32&&geometry.y==32&&geometry.width==1856&&geometry.height==1016,
		"a windowed task stays inside the television's visible area");
	gui_window_client_close(&state.manager);
	test_tv_layout_published();
	if(failures){
		printf("ff-tv: %u failure(s)\n",failures);
		return 1;
	}
	puts("ff-tv: all checks passed");
	return 0;
}

static void test_kiosk_policy(void){
	wm_kiosk_policy policy={0};
	static wm_state state={0};
	struct window_event event={
		.type=WINDOW_EVENT_TOUCH_DOWN,
		.flags=WINDOW_EVENT_GLOBAL,
		.window_id=18,
	};
	errno=0;
	check(wm_kiosk_policy_enter(&policy,17,3)==0&&policy.active&&
		policy.window_id==17&&policy.window_birth==3,"Kiosk entry binds one fullscreen window");
	check(wm_kiosk_policy_allows(&policy,17,3)&&
		!wm_kiosk_policy_allows(&policy,18,3),
		"Kiosk policy rejects a different task");
	check(!wm_kiosk_policy_allows(&policy,17,4),
		"Kiosk policy rejects a later window with the same id");
	errno=0;
	check(wm_kiosk_policy_enter(&policy,18,5)<0&&errno==EBUSY&&
		policy.window_id==17,"a second Kiosk entry cannot replace the task");
	check(wm_kiosk_policy_exit(&policy)==0&&!policy.active&&
		wm_kiosk_policy_allows(&policy,18,5),"Kiosk exit restores task admission");
	errno=0;
	check(wm_kiosk_policy_exit(&policy)<0&&errno==ENOENT,
		"repeated Kiosk exit is rejected");
	errno=0;
	check(wm_kiosk_policy_enter(&policy,0,1)<0&&errno==EINVAL&&!policy.active,
		"zero task identifiers cannot enter Kiosk");
	state.kiosk=(wm_kiosk_policy){.active=true,.window_id=17,.window_birth=3};
	check(wm_handle_global_input(&state,&event)==0&&!state.gesture,
		"Kiosk drops a touch that could begin a system gesture");
	event=(struct window_event){
		.type=WINDOW_EVENT_KEYBOARD_KEY,
		.flags=WINDOW_EVENT_GLOBAL,
		.window_id=18,
		.input={.input_code=KEY_MENU,.input_value=1},
	};
	check(wm_handle_global_input(&state,&event)==0&&!state.changes,
		"Kiosk drops a global launcher shortcut");
}

static struct window_event gesture_event(
	uint32_t type,uint64_t timestamp,int64_t x,int64_t y,uint32_t slot,
	uint32_t source
){
	return (struct window_event){
		.type=type,
		.input={
			.timestamp_ms=timestamp,.global_x=x,.global_y=y,.slot=slot,
			.source_kind=source,
		},
	};
}

static struct window_event gesture_event_source(
	uint32_t type,uint64_t timestamp,int64_t x,int64_t y,uint32_t slot,
	uint16_t bustype,uint16_t vendor
){
	struct window_event event=gesture_event(type,timestamp,x,y,slot,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	event.input.source_bustype=bustype;
	event.input.source_vendor=vendor;
	return event;
}

static struct window_event gesture_event_source_identity(
	uint32_t type,uint64_t timestamp,int64_t x,int64_t y,uint32_t slot,
	uint16_t bustype,uint16_t vendor,uint64_t instance,uint64_t generation
){
	struct window_event event=gesture_event_source(
		type,timestamp,x,y,slot,bustype,vendor
	);
#ifdef WINDOW_EVENT_HAS_SOURCE_IDENTITY
	event.input.source_instance=instance;
	event.input.source_generation=generation;
#else
	(void)instance;
	(void)generation;
#endif
	return event;
}

static void test_fullscreen_gestures(void){
	wm_gesture_config config;
	wm_gesture_state state;
	wm_gesture_result result;
	struct window_event event;
	wm_gesture_config_default(&config,1080,2400,160);
	config.nav=SHELL_PREFS_NAV_GESTURES;
	check(wm_gesture_init(&state,&config)==0,"gesture state initializes");
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,1,540,2390,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==0,
		"bottom gesture starts as candidate");
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,20,540,2380,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==0&&
		result.action==WM_GESTURE_NONE,"short bottom touch remains app input");
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,100,540,2390,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,200,540,2250,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==1&&
		result.action==WM_GESTURE_HOME,"bottom swipe commits Home");

	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,300,540,2390,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_MOTION,400,540,2290,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,749,540,2290,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==1&&
		result.action==WM_GESTURE_HOME,
		"slow travel without a stationary hold remains Home");
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,800,540,2390,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_MOTION,900,540,2290,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,1250,540,2290,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==1&&
		result.action==WM_GESTURE_RECENTS,
		"a 350ms stationary hold opens Recents");

	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,1400,540,2390,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,1500,660,2390,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==1&&
		result.action==WM_GESTURE_QUICK_PREVIOUS,
		"bottom right swipe selects the previous task");
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,1600,540,2390,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,1700,420,2390,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==1&&
		result.action==WM_GESTURE_QUICK_NEXT,
		"bottom left swipe selects the next task");

	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,1800,3,1200,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_MOTION,1820,80,1200,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==1&&
		result.action==WM_GESTURE_BACK_PROGRESS&&result.progress_milli>0,
		"edge swipe reports predictive progress");
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,1860,120,1200,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==1&&
		result.action==WM_GESTURE_BACK_COMMIT,"edge swipe commits Back");
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,1870,3,1200,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,1880,12,1200,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==1&&
		result.action==WM_GESTURE_BACK_CANCEL,
		"a short edge touch always terminates predictive Back");

	check(wm_gesture_set_config(&state,&config)==0&&
		wm_gesture_set_exclusions(&state,&(wm_gesture_rect){.x=0,.y=0,.width=100,.height=2400},1,1,1)==0,
		"gesture exclusion accepts bounded rectangle");
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,1900,3,1200,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==0&&!state.active,
		"excluded edge touch stays with the app");
	check(wm_gesture_set_exclusions(&state,&(wm_gesture_rect){
		.x=20,.y=1000,.width=100,.height=300},1,1,2)==0,
		"central exclusion accepts a new revision");
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,1910,3,1200,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_MOTION,1920,100,1200,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==1&&
		result.action==WM_GESTURE_BACK_CANCEL&&!state.active,
		"diagonal edge travel into an exclusion cancels Back");
	check(wm_gesture_set_exclusions(&state,&(wm_gesture_rect){
		.x=500,.y=1000,.width=200,.height=300},1,1,6)==0,
		"side reset test installs a second-contact exclusion");
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,1940,3,1200,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,1941,550,1100,2,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==1&&
		result.action==WM_GESTURE_BACK_CANCEL&&!state.active,
		"a side-edge reset always terminates Back with CANCEL");
	check(wm_gesture_set_exclusions(&state,&(wm_gesture_rect){
		.x=0,.y=2370,.width=1080,.height=30},1,1,3)==0,
		"bottom exclusion accepts a new revision");
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,1930,540,2390,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==0&&!state.active,
		"bottom exclusion blocks a navigation start");
	check(wm_gesture_set_exclusions(&state,&(wm_gesture_rect){.x=0,.y=0,.width=0,.height=1},1,1,1)<0,
		"zero-area exclusion is rejected");
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,2000,3,1200,1,
		WINDOW_INPUT_SOURCE_MOUSE);
	check(wm_gesture_feed(&state,&event,&result)==0&&!state.active,
		"indirect pointer input never starts a system gesture");
	check(wm_gesture_set_exclusions(&state,NULL,0,1,5)==0,
		"cross-device contact test installs a fresh exclusion revision");
	event=gesture_event_source_identity(WINDOW_EVENT_TOUCH_DOWN,2100,540,2390,
		0,1,10,1,1);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event_source_identity(WINDOW_EVENT_TOUCH_DOWN,2101,550,2390,
		0,1,10,2,1);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event_source_identity(WINDOW_EVENT_TOUCH_MOTION,2110,540,2200,
		0,1,10,1,1);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event_source_identity(WINDOW_EVENT_TOUCH_MOTION,2110,550,2200,
		0,1,10,2,1);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event_source_identity(WINDOW_EVENT_TOUCH_UP,2120,550,2200,
		0,1,10,2,1);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event_source_identity(WINDOW_EVENT_TOUCH_UP,2121,540,2200,
		0,1,10,1,1);
	check(wm_gesture_feed(&state,&event,&result)==1&&
		result.action==WM_GESTURE_SPLIT,
		"touchscreens with the same local slot keep distinct contacts");
}

static void test_gesture_policy_and_multitouch(void){
	wm_gesture_config config;
	wm_gesture_state state;
	wm_gesture_state corner_state;
	wm_gesture_result result;
	wm_gesture_result corner_result;
	struct window_event event;
	wm_gesture_config_default(&config,1080,2400,160);
	config.nav=SHELL_PREFS_NAV_GESTURES;
	check(wm_gesture_set_config(NULL,&config)<0,"null gesture state is rejected");
	config.edge_width_dp=11;
	check(wm_gesture_init(&state,&config)<0,"edge width below policy is rejected");
	config.edge_width_dp=24;
	config.sensitivity=WM_GESTURE_SENSITIVITY_LOW;
	check(wm_gesture_init(&state,&config)==0,"low sensitivity initializes");
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,1,540,2390,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,2,540,2310,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==0&&
		result.action==WM_GESTURE_NONE,"low sensitivity keeps a short swipe in the app");

	config.sensitivity=WM_GESTURE_SENSITIVITY_HIGH;
	check(wm_gesture_set_config(&state,&config)==0,"high sensitivity reloads");
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,10,540,2390,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,11,540,2310,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==1&&
		result.action==WM_GESTURE_HOME,"high sensitivity accepts the same swipe");

	config.sensitivity=WM_GESTURE_SENSITIVITY_MEDIUM;
	config.immersive=true;
	check(wm_gesture_set_config(&state,&config)==0,"immersive policy reloads");
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,100,540,2390,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,110,540,2380,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==0&&
		result.action==WM_GESTURE_NONE,"immersive short touch stays with the app");
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,200,540,2390,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,300,540,2250,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==1&&
		result.action==WM_GESTURE_REVEAL&&
		result.edge==WINDOW_GESTURE_EDGE_BOTTOM,
		"immersive bottom-edge swipe reveals the navigation bar");
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,400,540,2390,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,500,540,2250,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==1&&
		result.action==WM_GESTURE_HOME,"immersive second swipe performs navigation");
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,2600,540,5,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,2700,540,155,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==1&&
		result.action==WM_GESTURE_REVEAL&&
		result.edge==WINDOW_GESTURE_EDGE_TOP,
		"immersive top-edge swipe reveals the status bar");

	config.immersive=false;
	check(wm_gesture_set_config(&state,&config)==0,"multitouch policy reloads");
	check(wm_gesture_init(&corner_state,&config)==0,
		"non-immersive corner gesture policy initializes");
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,450,5,5,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&corner_state,&event,&corner_result)==1&&
		corner_result.action==WM_GESTURE_BACK_BEGIN,
		"non-immersive top corner remains available to edge Back");
	event=gesture_event(WINDOW_EVENT_TOUCH_CANCEL,451,5,5,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&corner_state,&event,&corner_result);
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,500,400,2390,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,550,600,2390,2,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_MOTION,600,340,2290,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_MOTION,600,540,2290,2,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,650,340,2290,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,650,540,2290,2,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==1&&
		result.action==WM_GESTURE_SPLIT,"two bottom fingers request split");

	config.immersive=true;
	check(wm_gesture_set_config(&state,&config)==0,"top multitouch policy resets");
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,700,300,5,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,750,500,5,2,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_MOTION,800,380,5,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_MOTION,800,580,5,2,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,850,380,5,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,850,580,5,2,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==1&&
		result.action==WM_GESTURE_FLOAT,"two top fingers request float");

	config.immersive=false;
	check(wm_gesture_set_config(&state,&config)==0,
		"late multitouch policy reloads");
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,1000,500,2390,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,1100,550,2370,2,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_MOTION,1120,500,2200,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_MOTION,1120,550,2200,2,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,1130,500,2200,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,1140,550,2200,2,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==1&&
		result.action==WM_GESTURE_SPLIT,
		"a late second finger keeps a bottom split candidate alive");

	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,1200,500,2390,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,1201,550,2390,2,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,1202,600,2390,3,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_MOTION,1210,500,2200,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_MOTION,1210,550,2200,2,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,1215,600,2390,3,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,1220,500,2200,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,1221,550,2200,2,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==1&&
		result.action==WM_GESTURE_SPLIT,
		"a third finger does not reset the first two contacts");

	check(wm_gesture_set_exclusions(&state,&(wm_gesture_rect){
		.x=500,.y=2370,.width=100,.height=30},1,1,4)==0,
		"second-finger exclusion accepts a new revision");
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,1300,400,2390,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,1301,550,2380,2,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_MOTION,1310,550,2200,2,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,1320,400,2200,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,1321,550,2200,2,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==0&&
		result.action==WM_GESTURE_NONE,
		"a second finger entering exclusion cannot form split");
}


static void test_gesture_window_layout(void){
	static wm_state state;
	static wm_action_mock mock;
	gui_window_manager_window *first,*second;
	wm_mock_state_init(&state,&mock);
	state.mobile_layout=true;
	state.output_width=1000;
	state.output_height=2000;
	state.status_h=50;
	state.nav_h=100;
	state.ime_h=0;
	state.prefs.nav=SHELL_PREFS_NAV_GESTURES;
	state.prefs.gesture_edge_width_dp=24;
	state.prefs.dpi=160;
	first=&wm_test_windows[0];
	second=&wm_test_windows[1];
	*first=(gui_window_manager_window){.flags=WINDOW_STATE_VISIBLE,.index=0,.id=11,
		.desktop_id=2,.x=40,.y=80,.width=900,.height=1700,.format=WINDOW_FORMAT_ARGB8888};
	*second=(gui_window_manager_window){.flags=WINDOW_STATE_VISIBLE,.index=1,.id=12,
		.desktop_id=2,.x=60,.y=100,.width=800,.height=1600,.format=WINDOW_FORMAT_ARGB8888};
	strcpy(first->title,"first");
	strcpy(second->title,"second");
	wm_test_window_count=2;
	wm_test_focused_id=11;
	wm_test_region_count=0;
	check(wm_gesture_apply_regions(&state)==0&&wm_test_region_count==4&&
		wm_test_regions[3].y==0&&wm_test_regions[3].height>0&&
		wm_test_regions[3].width==state.output_width,
		"gesture region publication retains the top edge for float gestures");
	wm_test_capabilities[0]=WINDOW_WINDOW_CAPABILITY_RESIZE|
		WINDOW_WINDOW_CAPABILITY_SPLIT|WINDOW_WINDOW_CAPABILITY_FLOAT;
	wm_test_capabilities[1]=wm_test_capabilities[0];
	wm_test_window_fixture=true;
	state.prefs.nav=SHELL_PREFS_NAV_GESTURES;
	state.prefs.dpi=160;
	state.prefs.gesture_edge_width_dp=24;
	state.mobile_layout=true;
	state.output_width=1000;
	state.output_height=2000;
	wm_test_region_count=0;
	check(wm_gesture_apply_regions(&state)==0&&wm_test_region_count==4&&
		wm_test_regions[3].x==0&&wm_test_regions[3].y==0&&
		wm_test_regions[3].width==1000&&
		wm_test_regions[3].height==shell_prefs_scale(24,state.prefs.dpi),
		"mobile gesture regions include the top-edge float band");
	state.output_width=240;
	state.output_height=80;
	state.prefs.dpi=480;
	state.prefs.gesture_edge_width_dp=40;
	wm_test_region_count=0;
	check(wm_gesture_apply_regions(&state)==0&&wm_test_region_count==4&&
		wm_test_regions[3].height<state.output_height&&
		wm_test_regions[1].height&&wm_test_regions[2].height,
		"short high-density outputs keep nonzero side bands below the top band");
	first->x=0,first->y=0,first->width=240,first->height=80;
	wm_test_exclusions[0]=(window_gesture_exclusion){.x=0,.y=0,.width=240,.height=80};
	wm_test_exclusion_count=1;
	check(wm_gesture_update_exclusions(&state,11)==0&&
		state.gesture->exclusion_count==0,
		"an oversized exclusion reserve is discarded without aborting the WM");
	state.output_width=1000,state.output_height=2000;
	state.prefs.dpi=160,state.prefs.gesture_edge_width_dp=24;
	check(wm_gesture_apply_config(&state)==0,
		"exclusion test initializes the recognizer");
	first->x=0,first->y=0,first->width=1000,first->height=2000;
	wm_test_exclusions[0]=(window_gesture_exclusion){.x=0,.y=0,.width=1000,.height=2000};
	wm_test_exclusion_count=1;
	check(wm_gesture_update_exclusions(&state,11)==0&&
		state.gesture->exclusion_count==1&&state.gesture->exclusions[0].x>=24,
		"full-height app exclusions retain the reserved side Back band");
	{
		struct window_event event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,1,3,1000,1,
			WINDOW_INPUT_SOURCE_TOUCHSCREEN);
		wm_gesture_result result;
		check(wm_gesture_feed(state.gesture,&event,&result)==1&&state.gesture->active,
			"a reserved side band still admits a system Back candidate");
		wm_gesture_reset(state.gesture);
	}
	first->x=40,first->y=80,first->width=900,first->height=1700;
	wm_test_exclusions[0]=(window_gesture_exclusion){.x=1,.y=2,.width=3,.height=4};
	wm_test_exclusions[1]=(window_gesture_exclusion){.x=5,.y=6,.width=7,.height=8};
	wm_test_exclusion_count=2;
	check(wm_gesture_split_windows(&state)==0&&mock.count==0&&
		state.gesture_extra->layout_pending==1&&
		(state.changes&WM_CHANGE_LAUNCHER),
		"split gesture opens a visible chooser without changing geometry");
	check(wm_gesture_split_windows(&state)==0&&mock.count==0,
		"split chooser requires target selection before placement");
	first->flags=second->flags=0;
	wm_test_focused_id=0;
	memset(&mock.actions,0,sizeof(mock.actions));
	mock.count=0;
	check(wm_gesture_choose_layout(
		&state,WM_LAYOUT_MODE_SPLIT,first->id,second->id
	)==1&&
		(first->flags&WINDOW_STATE_VISIBLE)&&(second->flags&WINDOW_STATE_VISIBLE)&&
		wm_test_focused_id==first->id&&mock.count==9&&
		wm_mock_action(&mock,0,WM_TEST_SET_VISIBLE,first->id,1)&&
		wm_mock_action(&mock,1,WM_TEST_SET_VISIBLE,second->id,1)&&
		wm_mock_action(&mock,2,WM_TEST_ACTIVATE,first->id,0),
		"task chooser selection restores hidden apps before split placement");
	check(wm_gesture_clear_layout(&state)==1&&!state.gesture_extra->layout_pending,
		"selected split layout can be cancelled after task selection");
	first->flags=second->flags=WINDOW_STATE_VISIBLE;
	wm_test_focused_id=first->id;
	memset(&mock.actions,0,sizeof(mock.actions));
	mock.count=0;
	check(wm_gesture_quick_switch(&state,true)==1&&
		wm_mock_action(&mock,0,WM_TEST_ACTIVATE,second->id,0)&&
		wm_test_focused_id==second->id&&
		state.navigation_action==WM_NAV_ACTION_QUICK&&
		!state.gesture_extra->layout_pending,
		"bottom quick switch activates the next task without a chooser");
	wm_test_windows[2]=(gui_window_manager_window){
		.flags=WINDOW_STATE_VISIBLE,.index=2,.id=13,.desktop_id=2,
		.x=80,.y=120,.width=760,.height=1500,.format=WINDOW_FORMAT_ARGB8888
	};
	strcpy(wm_test_windows[2].title,"third");
	wm_test_window_count=3;
	wm_test_focused_id=second->id;
	memset(&mock.actions,0,sizeof(mock.actions));
	mock.count=0;
	check(wm_gesture_quick_switch(&state,false)==1&&
		wm_mock_action(&mock,0,WM_TEST_ACTIVATE,first->id,0)&&
		wm_test_focused_id==first->id,
		"bottom quick switch starts from the focused middle task");
	wm_test_window_count=2;
	first->flags=second->flags=WINDOW_STATE_VISIBLE;
	wm_test_focused_id=first->id;
	memset(&mock.actions,0,sizeof(mock.actions));
	mock.count=0;
	wm_test_window_count=1;
	check(wm_gesture_float_window(&state)==0&&
		!state.gesture_extra->layout_pending&&mock.count==0,
		"float chooser excludes the focused source when it is the only app");
	wm_test_window_count=2;
	check(wm_gesture_float_window(&state)==0&&
		state.gesture_extra->layout_pending==WM_LAYOUT_MODE_FLOAT,
		"float gesture opens a task chooser for the selected app");
	first->flags=second->flags=0;
	wm_test_focused_id=0;
	memset(&mock.actions,0,sizeof(mock.actions));
	mock.count=0;
	check(wm_gesture_choose_layout(
		&state,WM_LAYOUT_MODE_FLOAT,first->id,second->id
	)==1&&(first->flags&WINDOW_STATE_VISIBLE)&&
		(second->flags&WINDOW_STATE_VISIBLE)&&wm_test_focused_id==first->id,
		"task chooser selection restores hidden apps before float placement");
	check(wm_gesture_clear_layout(&state)==1&&!state.gesture_extra->layout_pending,
		"selected float layout can be cancelled after task selection");
	first->flags=second->flags=WINDOW_STATE_VISIBLE;
	wm_test_focused_id=first->id;
	memset(&mock.actions,0,sizeof(mock.actions));
	mock.count=0;
	first->border_width=3;
	{
		wm_gesture_config config;
		wm_gesture_config_default(&config,1000,2000,160);
		config.nav=SHELL_PREFS_NAV_GESTURES;
		state.gesture=wm_gesture_state_get(&state,true);
		(void)wm_gesture_init(state.gesture,&config);
		int exclusion_result=wm_gesture_update_exclusions(&state,11);
		check(exclusion_result==0,
			"effective exclusion update succeeds for a bordered window");
		check(state.gesture!=NULL,"effective exclusion state is available");
		check(state.gesture&&state.gesture->exclusion_count==2,
			"effective exclusion count follows the published rectangles");
		check(state.gesture&&state.gesture->exclusions[0].x==44,
			"effective exclusion x includes the client border origin");
		check(state.gesture&&state.gesture->exclusions[0].y==85,
			"effective exclusion y includes the client border origin");
	}
	first->border_width=0;
	check(wm_gesture_float_window(&state)==0&&mock.count==0&&
		state.gesture_extra->layout_pending==2&&
		(state.changes&WM_CHANGE_LAUNCHER),
		"float gesture opens a visible chooser without changing geometry");
	check(wm_gesture_float_window(&state)==0&&mock.count==0,
		"float chooser requires target selection before placement");
	check(wm_gesture_clear_layout(&state)==1&&!state.gesture_extra->layout_pending,
		"float chooser reset clears pending placement");
	wm_test_window_count=1;
	check(wm_gesture_quick_switch(&state,true)==0&&mock.count==0,
		"quick switch stays idle when no second task is available");
}

/* A sideways swipe along the bottom edge, from the touches to the switch. */
static int wm_test_quick_swipe(wm_state*state,uint64_t now){
	struct window_event event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,now,500,1995,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	if(wm_handle_gesture(state,&event)<0)return -1;
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,now+100U,800,1995,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	return wm_handle_gesture(state,&event);
}

static void test_gesture_quick_switch_dispatch(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_gesture_config config;
	wm_mock_state_init(&state,&mock);
	state.mobile_layout=true;
	state.output_width=1000;
	state.output_height=2000;
	wm_test_window_fixture=true;
	wm_test_window_count=2;
	wm_test_windows[0]=(gui_window_manager_window){
		.id=11,.index=0,.flags=WINDOW_STATE_VISIBLE,.desktop_id=2};
	wm_test_windows[1]=(gui_window_manager_window){
		.id=12,.index=1,.flags=WINDOW_STATE_VISIBLE,.desktop_id=2};
	wm_test_focused_id=12;
	wm_gesture_config_default(&config,1000,2000,160);
	config.nav=SHELL_PREFS_NAV_GESTURES;
	state.gesture=wm_gesture_state_get(&state,true);
	check(state.gesture&&wm_gesture_init(state.gesture,&config)==0,"quick swipe recognizer starts");
	state.locked=true;
	check(wm_test_quick_swipe(&state,100)==0&&!mock.count&&
		state.navigation_action!=WM_NAV_ACTION_QUICK&&wm_test_focused_id==12,
		"a locked screen keeps a bottom swipe from switching applications");
	state.locked=false;
	state.modal_id=30;
	check(wm_test_quick_swipe(&state,1000)==0&&!mock.count&&wm_test_focused_id==12,
		"a system modal keeps a bottom swipe from switching applications");
	state.modal_id=0;
	state.output_locked=true;
	check(wm_test_quick_swipe(&state,1200)==0&&!mock.count&&
		state.navigation_action!=WM_NAV_ACTION_QUICK,
		"a lock just taken keeps a bottom swipe from switching applications");
	state.output_locked=false;
	state.kiosk.active=true;
	check(wm_test_quick_swipe(&state,1400)==0&&!mock.count&&
		state.navigation_action!=WM_NAV_ACTION_QUICK,
		"a kiosk keeps a bottom swipe from switching applications");
	state.kiosk.active=false;
	wm_test_windows[2]=(gui_window_manager_window){
		.id=14,.index=2,.flags=WINDOW_STATE_VISIBLE,.desktop_id=3};
	wm_test_window_count=3;
	wm_test_unreadable_id=14;
	check(wm_test_quick_swipe(&state,1500)==0&&!mock.count&&
		state.navigation_action!=WM_NAV_ACTION_QUICK,
		"a window that cannot be read cancels the switch");
	wm_test_unreadable_id=0;
	wm_test_window_count=2;
	wm_test_reborn_id=11;
	check(wm_test_quick_swipe(&state,1600)==0&&!mock.count&&
		state.navigation_action!=WM_NAV_ACTION_QUICK,
		"a target replaced under the same id is not activated");
	wm_test_windows[0].birth=0;
	wm_test_focus_stays=true;
	check(wm_test_quick_swipe(&state,1800)==0&&state.navigation_action!=WM_NAV_ACTION_QUICK,
		"nothing is published when the focus did not move");
	wm_test_focus_stays=false;
	mock.count=0;
	{
		static const struct{int64_t x,y;enum wm_gesture_action action;const char*what;}slants[]={
			{800,1795,WM_GESTURE_HOME,"a swipe rising two thirds of its travel stays Home"},
			{800,1845,WM_GESTURE_QUICK_PREVIOUS,"a flatter swipe stays a quick switch"},
		};
		for(size_t index=0;index<2;index++){
			wm_gesture_result result;
			struct window_event event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,1850+index*40U,
				500,1995,1,WINDOW_INPUT_SOURCE_TOUCHSCREEN);
			(void)wm_gesture_feed(state.gesture,&event,&result);
			event=gesture_event(WINDOW_EVENT_TOUCH_UP,1870+index*40U,slants[index].x,
				slants[index].y,1,WINDOW_INPUT_SOURCE_TOUCHSCREEN);
			check(wm_gesture_feed(state.gesture,&event,&result)==1&&
				result.action==slants[index].action,slants[index].what);
		}
	}
	mock.transient_action=WM_TEST_ACTIVATE;
	mock.transient_id=11;
	mock.transient_failures=1;
	mock.transient_error=ENOENT;
	check(wm_test_quick_swipe(&state,2000)==0&&!state.gesture->active&&
		state.navigation_action!=WM_NAV_ACTION_QUICK,
		"a target that went away cancels the swipe, not the manager");
	mock.transient_failures=1000;
	mock.transient_error=EBUSY;
	mock.count=0;
	check(wm_test_quick_swipe(&state,3000)==0&&state.navigation_action!=WM_NAV_ACTION_QUICK,
		"a busy target cancels the swipe, not the manager");
	mock.transient_failures=0;
	mock.count=0;
	check(wm_test_quick_swipe(&state,4000)==0&&wm_test_focused_id==11&&
		state.navigation_action==WM_NAV_ACTION_QUICK&&state.navigation_window==11,
		"an unlocked bottom swipe switches to the previous application");
	wm_test_windows[2]=wm_test_windows[1];
	wm_test_windows[2].index=2;
	wm_test_windows[1]=(gui_window_manager_window){
		.id=13,.index=1,.flags=WINDOW_STATE_VISIBLE,.desktop_id=3};
	wm_test_window_count=3;
	check(wm_gesture_quick_switch(&state,true)==1&&wm_test_focused_id==12,
		"quick switch passes over a window of another desktop");
	wm_test_windows[1]=(gui_window_manager_window){
		.id=12,.index=1,.flags=WINDOW_STATE_VISIBLE,.desktop_id=2};
	wm_test_windows[2]=(gui_window_manager_window){
		.id=14,.index=2,.flags=WINDOW_STATE_VISIBLE,.desktop_id=2,.title="Lock Screen"};
	wm_test_window_count=2;
	wm_test_focused_id=12;
	wm_test_move_in=3;
	check(wm_gesture_quick_switch(&state,false)==1&&wm_test_focused_id==11,
		"a scene that moved once during the switch is read again");
	wm_test_focused_id=12;
	wm_test_move_in=4;
	wm_test_move_adds=1;
	mock.count=0;
	check(wm_gesture_quick_switch(&state,false)==0&&!mock.count&&wm_test_focused_id==12,
		"a lock screen that came with the move cancels the switch");
	wm_test_move_adds=0;
	wm_test_window_count=2;
	wm_test_restless=true;
	check(wm_gesture_quick_switch(&state,false)==0&&!mock.count&&wm_test_focused_id==12,
		"a scene that keeps moving cancels the switch");
	wm_test_restless=false;
	wm_test_generation=7;
	wm_test_window_fixture=false;
}

/* Up from the bottom edge, which is Home. */
static int wm_test_home_swipe(wm_state*state,uint64_t now){
	struct window_event event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,now,500,1995,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	if(wm_handle_gesture(state,&event)<0)return -1;
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,now+100U,500,1500,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	return wm_handle_gesture(state,&event);
}

/* What the keyboard and the pointer do on a lock screen is not for the desktop behind it. */
static void test_locked_input(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_frame frame={.alive=true,.visible=true,.maximized=true,.client_id=11,.client_birth=1};
	wm_frame*frames[]={&frame};
	for(unsigned how=0;how<3U;how++){
		struct window_event key={
			.type=WINDOW_EVENT_KEYBOARD_KEY,.flags=WINDOW_EVENT_GLOBAL|WINDOW_EVENT_HAS_TARGET,
			.window_id=11,.input={.input_code=KEY_LEFTMETA,.input_value=1},
		};
		struct window_event motion={
			.type=WINDOW_EVENT_POINTER_MOTION,.flags=WINDOW_EVENT_GLOBAL,.input={.global_y=100},
		};
		wm_mock_state_init(&state,&mock);
		state.manager.caps.features|=WINDOW_FEATURE_DESKTOPS;
		state.output_width=800,state.output_height=600;
		state.frames=frames,state.frame_count=1;
		state.locked=how==0,state.output_locked=how==1;
		state.tablet_split.dragging=how<2U;
		uint64_t revision=state.navigation_revision;
		bool good=wm_handle_global_input(&state,&key)==0&&state.meta_pressed;
		check_named(good,"a modifier held on the lock screen is known once it is gone");
		if(how<2U){
			key.input.input_code=KEY_2;
			check_named(wm_handle_global_input(&state,&key)==0&&!mock.count,"a locked manager switches no desktop");
			key.input.input_code=KEY_Q;
			check_named(wm_handle_global_input(&state,&key)==0&&!mock.count,"nor closes a window");
		}
		key.input.input_code=KEY_SPACE;
		(void)wm_handle_global_input(&state,&key);
		check_named((state.navigation_revision!=revision)==(how==2U),"the launcher opens by key only when nothing is locked");
		revision=state.navigation_revision;
		(void)wm_handle_global_input(&state,&motion);
		motion.input.global_y=599;
		(void)wm_handle_global_input(&state,&motion);
		check_named((state.navigation_revision!=revision)==(how==2U),"nor at the bottom edge unless unlocked");
		check_named(!state.tablet_split.dragging,"a lock ends the drag of a divider");
		key.input.input_code=KEY_LEFTMETA,key.input.input_value=0;
		check_named(wm_handle_global_input(&state,&key)==0&&!state.meta_pressed,"a modifier let go is noticed too");
	}
}

/* A kiosk is not left by a gesture, nor taken over by a window that got the id of its own. */
static void test_kiosk_confinement(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_gesture_config config;
	wm_mock_state_init(&state,&mock);
	state.bus=-1;
	state.trust.supervisor_fd=state.trust.shell_fd=-1;
	state.mobile_layout=true;
	state.output_width=1000;
	state.output_height=2000;
	state.prefs.nav=SHELL_PREFS_NAV_GESTURES;
	state.prefs.dpi=160;
	state.prefs.gesture_edge_width_dp=24;
	wm_test_window_fixture=true;
	wm_test_window_count=2;
	for(uint32_t index=0;index<2U;index++){
		wm_test_windows[index]=(gui_window_manager_window){
			.id=11+index,.birth=1,.index=index,.flags=WINDOW_STATE_VISIBLE,.desktop_id=2,
			.width=1000,.height=2000,
		};
		wm_test_capabilities[index]=WINDOW_WINDOW_CAPABILITY_RESIZE|
			WINDOW_WINDOW_CAPABILITY_SPLIT|WINDOW_WINDOW_CAPABILITY_FLOAT;
	}
	wm_test_focused_id=11;
	wm_gesture_config_default(&config,1000,2000,160);
	config.nav=SHELL_PREFS_NAV_GESTURES;
	state.gesture=wm_gesture_state_get(&state,true);
	check(state.gesture&&wm_gesture_init(state.gesture,&config)==0,"kiosk recognizer starts");
	state.fullscreen_refs[0]=(wm_window_ref){11,1};
	state.fullscreen_count=1;
	uint64_t revision=state.navigation_revision;
	check(wm_test_home_swipe(&state,100)==0&&state.navigation_revision!=revision,
		"a bottom swipe goes Home outside a kiosk");
	check(wm_kiosk_policy_enter(&state.kiosk,11,1)==0,"protect the fullscreen window");
	revision=state.navigation_revision;
	state.changes=0;
	check(wm_test_home_swipe(&state,1000)==0&&state.navigation_revision==revision&&!state.changes,
		"a bottom swipe does not leave the kiosk");
	check(wm_exit_fullscreen_window(&state,11)==0&&state.fullscreen_count==1,
		"a reveal does not take the kiosk window off the full screen");
	check(wm_gesture_split_windows(&state)==0&&wm_gesture_float_window(&state)==0&&
		(!state.gesture_extra||!state.gesture_extra->layout_pending)&&!mock.count,
		"a kiosk window is neither split nor floated");
	wm_gesture_extra*extra=wm_gesture_extra_get(&state,true);
	if(!extra)abort();
	extra->layout_pending=WM_LAYOUT_MODE_SPLIT;
	extra->layout_source_id=11,extra->layout_targets[0]=12,extra->layout_target_count=1;
	wm_test_windows[1].flags=0;
	check(wm_gesture_choose_layout(&state,WM_LAYOUT_MODE_SPLIT,11,12)<0&&errno==EPERM&&
		!extra->layout_pending&&!wm_test_windows[1].flags&&wm_test_focused_id==11,
		"a layout offered before the kiosk began shows nothing it hides");
	wm_test_windows[1].flags=WINDOW_STATE_VISIBLE;
	mock.count=0;
	check(wm_kiosk_takes_input(&state,11)&&!wm_kiosk_takes_input(&state,12),
		"Back is for the kiosk window only");
	check(wm_gesture_apply_regions(&state)==0&&wm_test_region_count==2&&
		wm_test_regions[0].x==0&&wm_test_regions[0].width<1000&&
		wm_test_regions[1].x+(int64_t)wm_test_regions[1].width==1000,
		"a kiosk leaves the top and bottom edges to its application");
	state.prefs.nav=SHELL_PREFS_NAV_BUTTONS;
	check(wm_gesture_apply_regions(&state)==0&&!wm_test_region_count,
		"a kiosk navigated by buttons has no edge");
	state.prefs.nav=SHELL_PREFS_NAV_GESTURES;

	wm_test_windows[0].birth=2;
	wm_test_focused_id=0;
	mock.count=0;
	check(!wm_kiosk_takes_input(&state,11),"nor for another window with its id");
	check(wm_kiosk_enforce(&state)==0&&!mock.count,
		"another window with the id of the kiosk's is not brought up");
	(void)wm_sync_all(&state);
	check(!(wm_test_windows[0].flags&WINDOW_STATE_VISIBLE)&&wm_test_focused_id!=11&&state.kiosk.active,
		"but hidden like any other");
	wm_test_window_fixture=false;
	wm_configuration_test_clear(&state);
}

/* A system request that went without a word leaves the desktop usable, and nobody in its place. */
static void test_modal_gone(void){
	static wm_state state;
	static wm_action_mock mock;
	const uint32_t client=11,modal=30;
	for(unsigned how=0;how<3U;how++){
		wm_mock_state_init(&state,&mock);
		/* A pass over the windows publishes the configuration of each. */
		if((state.bus=ipcbus_create())<0)abort();
		state.changed_channel=state.workarea_property=state.activity_property=state.ime_property=-1;
		state.safe_area_property=state.navigation_property=state.output_event_subscription=-1;
		state.trust.supervisor_fd=state.trust.shell_fd=-1;
		state.output_width=800,state.output_height=600;
		wm_test_window_fixture=true;
		wm_test_windows[0]=(gui_window_manager_window){
			.id=client,.birth=1,.flags=WINDOW_STATE_VISIBLE,.owner_uid=1000,.width=800,.height=600,
		};
		wm_test_windows[1]=(gui_window_manager_window){
			.id=modal,.birth=how==2U?3:4,.flags=WINDOW_STATE_VISIBLE,.owner_uid=how==2U?0:1000,
			.width=800,.height=600,
		};
		if(how==2U)strcpy(wm_test_windows[1].title,"System request");
		wm_test_window_count=how?2:1;
		wm_test_focused_id=how==2U?modal:0;
		state.modal_id=modal,state.modal_birth=3;
		state.modal_return=(wm_window_ref){client,1};
		if(how==1U){
			check_named(wm_manager_activate_ref(&state,(wm_window_ref){client,1},false)<0&&!wm_test_focused_id,
				"a window with the id of the system request gets no focus for it");
		}
		check_named(wm_sync_all(&state)==0,"the windows are gone over");
		if(how==2U)check_named(state.modal_id==modal&&wm_test_focused_id==modal,"a system request that is there stays");
		else check_named(!state.modal_id&&wm_test_focused_id==client,
			how?"nor does it keep the desktop waiting":"a system request that is gone gives the focus back");
		wm_configuration_test_clear(&state);
		(void)ipcbus_destroy(state.bus);
	}
	wm_test_window_fixture=false;
}

static int wm_test_transient_clear(wm_state*state,int bus,uint32_t id){
	wm_test_bus_pump pump={.bus=state->bus};
	ipcbus_writer args;
	pthread_t thread;
	if(pthread_create(&thread,NULL,wm_test_bus_pump_run,&pump))return -1;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	wm_test_put_int(&args,"id",id);
	wm_test_put_int(&args,"parent",0);
	wm_test_put_bool(&args,"modal",false);
	ipcbus_write_map_end(&args);
	int status=wm_test_input_call(bus,state->bus_path,"SetTransient",&args);
	pump.stop=true;
	(void)pthread_join(thread,NULL);
	return status;
}

/* A dialog that ends gives its parent the focus it had, which in the background is none. */
static void test_transient_focus(void){
	static wm_state state;
	static wm_action_mock mock;
	const uint32_t parent=11,child=12,other=20;
	const struct wm_transient dialog={.child={child,2},.parent={parent,1},.modal=true};
	int owner=-1;
	wm_mock_state_init(&state,&mock);
	state.bus=-1;
	state.trust.supervisor_fd=state.trust.shell_fd=-1;
	state.output_width=800;
	state.output_height=600;
	snprintf(state.bus_path,sizeof(state.bus_path),"/test/wm-transient");
	wm_test_window_fixture=true;
	if(wm_bus_open(&state)<0||(owner=ipcbus_create())<0){
		check(false,"open the bindings of a dialog's owner");
		goto out;
	}
	wm_test_window_count=3;
	for(uint32_t index=0;index<3U;index++)wm_test_windows[index]=(gui_window_manager_window){
		.id=index==0?parent:index==1U?other:child,.birth=index==2U?2:1,.flags=WINDOW_STATE_VISIBLE,
		.owner_pid=getpid(),.owner_tgid=getpid(),.owner_bus=ipcbus_bus_id(owner),.width=800,.height=600,
	};
	state.manager.manager_claimed=true;
	state.transients[0]=dialog,state.transient_count=1;
	wm_test_focused_id=other;
	check(wm_test_transient_clear(&state,owner,child)==0&&!state.transient_count&&wm_test_focused_id==other,
		"a dialog given up in the background takes no focus");
	state.transients[0]=dialog,state.transient_count=1;
	wm_test_focused_id=child;
	check(wm_test_transient_clear(&state,owner,child)==0&&wm_test_focused_id==parent,
		"a dialog given up in the foreground returns to its parent");
	wm_state_close(&state);
	wm_mock_state_init(&state,&mock);
	if((state.bus=ipcbus_create())<0)abort();
	state.changed_channel=state.workarea_property=state.activity_property=state.ime_property=-1;
	state.safe_area_property=state.navigation_property=state.output_event_subscription=-1;
	state.trust.supervisor_fd=state.trust.shell_fd=-1;
	state.output_width=800;
	state.output_height=600;
	state.running=true;
	wm_test_window_count=2;
	/* The last one is gone before it was noted to have the focus. */
	for(unsigned front=0;front<3U;front++){
		state.transients[0]=dialog,state.transient_count=1;
		state.raised_focus_id=!front?other:front==1U?child:parent;
		wm_test_focused_id=front?0:other;
		state.manager_generation=6;
		window_fake_events(mock.output,&(struct window_event){
			.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_MANAGER_REMOVED,.window_id=child,.manager.generation=7,
		},1);
		check(wm_state_step(&state,0)==0&&wm_test_focused_id==(front?parent:other),
			front?"a dialog closed in the foreground returns to its parent":"a dialog closed in the background takes no focus");
	}
	wm_configuration_test_clear(&state);
	(void)ipcbus_destroy(state.bus);
	state.bus=-1;
out:
	if(owner>=0)(void)ipcbus_destroy(owner);
	if(state.bus>=0)wm_state_close(&state);
	wm_test_window_fixture=false;
}

static void test_navigation_state_revision(void){
	static wm_state state={.navigation_revision=4,.navigation_action=WM_NAV_ACTION_HOME,
		.navigation_window=11,.navigation_immersive=false,
		.navigation_handle_visible=true,.navigation_back_handler=false};
	gui_window_manager_window window={.id=12,.navigation_immersive=true,
		.navigation_handle_visible=true,.navigation_back_handler=false};
	wm_navigation_sync_window(&state,&window);
	check(state.navigation_revision==5&&state.navigation_action==WM_NAV_ACTION_NONE&&
		!state.navigation_window,
		"a focused-window navigation revision cannot replay a one-shot action");
	window.navigation_immersive=false;
	window.navigation_handle_visible=false;
	window.navigation_back_handler=true;
	wm_navigation_sync_window(&state,&window);
	check(state.navigation_revision==6&&!state.navigation_immersive&&
		!state.navigation_handle_visible&&state.navigation_back_handler&&
		state.navigation_action==WM_NAV_ACTION_NONE&&!state.navigation_window,
		"navigation state follows the replacement window independently");
#ifdef WM_NAVIGATION_EDGE_API
	check(!state.navigation_edge,
		"replacement navigation state clears a prior reveal edge");
	wm_navigation_publish_edge(&state,WM_NAV_ACTION_REVEAL,12,WINDOW_GESTURE_EDGE_TOP);
	check(state.navigation_action==WM_NAV_ACTION_REVEAL&&
		state.navigation_window==12&&state.navigation_edge==WINDOW_GESTURE_EDGE_TOP,
		"NavigationState carries the reveal edge through the production publisher");
	wm_navigation_publish(&state,WM_NAV_ACTION_NONE,0);
	check(!state.navigation_action&&!state.navigation_window&&!state.navigation_edge,
		"a later navigation action clears the one-shot reveal edge");
#endif
	{
		wm_state quick={.navigation_action=WM_NAV_ACTION_QUICK,
			.navigation_window=12,.navigation_back_handler=false};
		gui_window_manager_window target={.id=12,.navigation_back_handler=true};
		wm_navigation_sync_window(&quick,&target);
		check(quick.navigation_action==WM_NAV_ACTION_QUICK&&
			quick.navigation_window==target.id&&quick.navigation_back_handler,
			"quick switch remains observable while the target navigation state syncs");
	}
	{
		static wm_state quick_state;
		static wm_action_mock quick_mock;
		gui_window_manager_window settings={
			.id=11,.flags=WINDOW_STATE_VISIBLE,.desktop_id=2,
			.navigation_back_handler=true,
		};
		gui_window_manager_window calculator={
			.id=12,.flags=WINDOW_STATE_VISIBLE,.desktop_id=2,
			.navigation_back_handler=false,
		};
		wm_mock_state_init(&quick_state,&quick_mock);
		wm_test_window_fixture=true;
		wm_test_window_count=2;
		wm_test_windows[0]=settings;
		wm_test_windows[1]=calculator;
		strcpy(wm_test_windows[0].title,"Settings");
		strcpy(wm_test_windows[1].title,"Calculator");
		wm_test_focused_id=settings.id;
		quick_state.navigation_back_handler=settings.navigation_back_handler;
		check(wm_gesture_quick_switch(&quick_state,true)==1&&
			wm_test_focused_id==calculator.id&&
			quick_state.navigation_action==WM_NAV_ACTION_QUICK&&
			quick_state.navigation_window==calculator.id,
			"quick switch publishes Calculator after activating it from Settings");
		wm_navigation_sync_window(&quick_state,&wm_test_windows[1]);
		check(quick_state.navigation_action==WM_NAV_ACTION_QUICK&&
			quick_state.navigation_window==calculator.id&&
			!quick_state.navigation_back_handler,
			"shell sees Calculator as the active Back target after navigation sync");
		wm_test_window_fixture=false;
	}
}

static void test_exclusion_revision_fence(void){
	wm_gesture_config config;
	wm_gesture_state state;
	wm_gesture_result result;
	struct window_event event;
	wm_gesture_config_default(&config,1080,2400,160);
	config.nav=SHELL_PREFS_NAV_GESTURES;
	check(wm_gesture_init(&state,&config)==0&&
		wm_gesture_set_exclusions(&state,NULL,0,7,1)==0,
		"gesture exclusions carry an owner epoch and revision");
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,1,3,1200,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(&state,&event,&result);
	check(state.active&&result.exclusion_epoch==7&&result.exclusion_revision==1,
		"a gesture records the exclusion revision that admitted its DOWN");
	check(wm_gesture_set_exclusions(&state,NULL,0,7,2)==0&&!state.active,
		"a rotation or resize revision cancels the retained gesture");
	event=gesture_event(WINDOW_EVENT_TOUCH_MOTION,2,120,1200,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	check(wm_gesture_feed(&state,&event,&result)==0&&
		result.action==WM_GESTURE_NONE,
		"motion from the stale exclusion revision cannot commit Back");
}

static void test_output_physical_revision(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_gesture_config config;
	wm_gesture_state*gesture;
	struct window_event event;
	window_fake*output;
	const char*path="/test/window-manager/outputs";
	int source=ipcbus_create(),channel;
	wm_mock_state_init(&state,&mock);
	if(source<0||(state.bus=ipcbus_create())<0)abort();
	if((channel=ipcbus_create_channel(source,path,"OutputsChanged"))<0||
		wm_state_watch_outputs(&state,path)<0)abort();
	/* Drain the initial UP so only the mode notification can trigger this refresh. */
	if(ipcbus_poll(state.bus,0)<0)abort();
	state.output_check_pending=false;
	shell_prefs_init(&state.prefs);
	state.configured_dpi=160;
	state.output_width=800;
	state.output_height=600;
	state.output_generation=1;
	state.output_check_ms=0;
	state.prefs.nav=SHELL_PREFS_NAV_GESTURES;
	state.prefs.dpi=160;
	gesture=wm_gesture_state_get(&state,true);
	wm_gesture_config_default(&config,800,600,160);
	config.nav=SHELL_PREFS_NAV_GESTURES;
	(void)wm_gesture_init(gesture,&config);
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,1,3,300,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	(void)wm_gesture_feed(gesture,&event,&(wm_gesture_result){0});
	output=(window_fake*)state.manager.opaque;
	output->caps.width_mm=120;
	output->caps.height_mm=70;
	if(wm_state_refresh_pending_output(&state)<0)abort();
	check(gesture->active,"without an output notice the retained gesture is unchanged");
	if(ipcbus_send_channel(channel,NULL)<0)abort();
	check(ipcbus_poll(state.bus,0)>0,"the output notice arrives at the manager");
	check(wm_state_refresh_pending_output(&state)==0,"the manager applies the new output caps");
	check(!gesture->active,
		"an output notice refreshes caps and cancels a retained gesture");
	check(state.output_width_mm==120&&state.output_height_mm==70,
		"an output notice updates both physical dimensions");
	ipcbus_destroy(state.bus);
	ipcbus_destroy(source);
}

static void test_output_refresh_gesture_retry(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_gesture_config config;
	window_fake*output;
	wm_mock_state_init(&state,&mock);
	if((state.bus=ipcbus_create())<0)abort();
	output=mock.output;
	output->caps.features|=WINDOW_FEATURE_TOUCH_INPUT;
	output->caps.width=720;
	output->caps.height=1280;
	output->caps.output_generation=2;
	shell_prefs_init(&state.prefs);
	state.configured_dpi=160;
	state.prefs.dpi=160;
	state.prefs.nav=SHELL_PREFS_NAV_GESTURES;
	state.output_width=800;
	state.output_height=600;
	state.output_features=output->caps.features;
	state.output_generation=1;
	state.output_check_pending=true;
	state.output_check_ms=0;
	state.mobile_layout=true;
	state.display_info.touch=true;
	state.manager.manager_claimed=true;
	wm_gesture_config_default(&config,800,600,160);
	config.nav=SHELL_PREFS_NAV_GESTURES;
	state.gesture=wm_gesture_state_get(&state,true);
	(void)wm_gesture_init(state.gesture,&config);
	wm_test_regions_error=EAGAIN;
	check(wm_state_refresh_pending_output(&state)==0&&state.output_check_pending&&
		state.output_width==800&&state.output_height==600&&state.output_generation==1,
		"a gesture policy failure restores output facts and schedules a retry");
	state.output_check_ms=0;
	check(wm_state_refresh_pending_output(&state)==0&&!state.output_check_pending&&
		state.output_width==720&&state.output_height==1280&&state.output_generation==2,
		"the pending output retry reapplies caps after the gesture service recovers");
	wm_test_regions_error=0;
	wm_configuration_test_clear(&state);
	gui_window_client_close(&state.manager);
	free(state.gesture);
	free(state.gesture_extra);
	ipcbus_destroy(state.bus);
}

static void test_handheld_input_authorization(void){
	gui_window_manager_window shell={
		.id=7,.owner_pid=(int32_t)getpid(),.birth=1,
		.flags=WINDOW_STATE_VISIBLE,.role=WINDOW_ROLE_SHELL
	};
	strcpy(shell.title,"Desktop Shell");
	shell.birth=1;
	shell.role=WINDOW_ROLE_SHELL;
	shell.flags=WINDOW_STATE_VISIBLE;
	check(wm_send_input_authorized(&shell,getpid(),AUX_ROLE_SERVICE),
		"the desktop shell process is accepted as the raw input broker");
	check(!wm_send_input_authorized(&shell,getpid()+1,AUX_ROLE_SERVICE),
		"a spoofed client with a different tgid is rejected");
	strcpy(shell.title,"Handheld Overlay");
	check(wm_is_shell_chrome(&shell)&&wm_is_global_chrome(&shell),
		"the handheld pause overlay is protected shell/global chrome");
	check(!wm_send_input_authorized(&shell,getpid(),AUX_ROLE_NONE),
		"an overlay title alone cannot grant the input broker capability");
	shell.role=WINDOW_ROLE_NONE;
	check(!wm_is_shell_chrome(&shell)&&!wm_send_input_authorized(&shell,getpid(),AUX_ROLE_SERVICE),
		"a same-title client without a stamped role is rejected");
	shell.role=WINDOW_ROLE_SHELL;
	strcpy(shell.title,"Handheld Overlay");
	check(!wm_send_input_authorized(&shell,getpid(),AUX_ROLE_SERVICE),
		"the pause overlay role cannot impersonate the desktop shell broker");
	shell.role=WINDOW_ROLE_NONE;
	strcpy(shell.title,"Desktop Shell");
	check(!wm_is_global_chrome(&shell)&&!wm_send_input_authorized(&shell,getpid(),AUX_ROLE_SERVICE),
		"a plain client cannot enter the global chrome allowlist by title");
	check(!prctl(PR_SET_NAME,"desktop-session")&&
		!wm_send_input_authorized(&shell,getpid(),AUX_ROLE_NONE)&&
		!prctl(PR_SET_NAME,"window-manager"),
		"a non-service process renamed to the service cannot send raw input");
	{
		static wm_state state={0};
		ipcbus_message phone={
			.uid=0,.bus=42,.tgid=getpid(),.role=AUX_ROLE_SERVICE,
		};
		shell.owner_pid=getpid()+1;
		state.trust.supervisor_tgid=getpid();
		state.trust.supervisor_fd=pidfd_open(getpid(),0);
		state.trust.touchpad_tgid=getpid();
		state.trust.touchpad_bus=phone.bus;
		state.trust.touchpad_fd=pidfd_open(getpid(),0);
		check_named(state.trust.supervisor_fd>=0&&state.trust.touchpad_fd>=0&&
			wm_trust_touchpad(&state,&phone),
			"the supervisor-granted phone shell may inject into the destination WM");
		phone.tgid=getpid()+1;
		check_named(!wm_trust_touchpad(&state,&phone),
			"an ungranted root service cannot inject into the destination WM");
		if(state.trust.touchpad_fd>=0)close(state.trust.touchpad_fd);
		if(state.trust.supervisor_fd>=0)close(state.trust.supervisor_fd);
	}
}

static void test_supervisor_identity(void){
	wm_trust trust={.supervisor_tgid=100,.delegated=true};
	ipcbus_message session={.uid=950,.tgid=100,.role=AUX_ROLE_SERVICE};
	ipcbus_message root={.uid=0,.tgid=101,.role=AUX_ROLE_SERVICE};
	ipcbus_message peer=session;
	check_named(wm_trust_supervisor_identity(&trust,&session,true),"a delegated WM accepts the session it was given");
	check_named(!wm_trust_supervisor_identity(&trust,&session,false),"a delegated WM refuses another unit's service");
	peer.tgid=101;
	check_named(!wm_trust_supervisor_identity(&trust,&peer,true),"a delegated WM refuses another process of the session unit");
	check_named(!wm_trust_supervisor_identity(&trust,&root,false),"a delegated WM refuses a root process that is not its supervisor");
	root.tgid=100;
	check_named(!wm_trust_supervisor_identity(&trust,&root,false),"a delegated WM has no root supervisor path");
	trust.delegated=false;
	check_named(wm_trust_supervisor_identity(&trust,&root,false),"a parent supervisor is still accepted as root");
	root.tgid=101;
	check_named(!wm_trust_supervisor_identity(&trust,&root,false),"another root process is not the parent supervisor");
}

/* Delegated components have their own users: the shell role marks the system's windows. */
static void test_system_windows(void){
	static wm_state state;
	static wm_action_mock mock;
	const uint32_t client=11,lock=40,modal=30;
	wm_frame frame={.alive=true,.visible=true,.client_id=client,.client_birth=1};
	wm_frame*frames[]={&frame};
	static const char*const titles[]={"Lock Screen","Boot Menu"};
	wm_mock_state_init(&state,&mock);
	state.manager.caps.features|=WINDOW_FEATURE_DESKTOPS;
	state.bus=-1;
	state.trust.supervisor_fd=state.trust.shell_fd=-1;
	state.frames=frames;state.frame_count=1;
	wm_test_window_fixture=true;
	wm_test_window_count=2;
	for(size_t index=0;index<sizeof(titles)/sizeof(*titles);index++){
		wm_test_windows[0]=(gui_window_manager_window){
			.id=client,.birth=1,.flags=WINDOW_STATE_VISIBLE,.desktop_id=1,.owner_uid=1000,
		};
		wm_test_windows[1]=(gui_window_manager_window){
			.id=lock,.birth=2,.flags=WINDOW_STATE_VISIBLE,.desktop_id=1,.owner_uid=952,
			.role=WINDOW_ROLE_SHELL,
		};
		snprintf(wm_test_windows[1].title,sizeof(wm_test_windows[1].title),"%s",titles[index]);
		check_named(!wm_focus_successor(&state),"a delegated lock screen or boot menu keeps the focus");
		check_named(wm_gesture_navigation_blocked(&state),"a delegated lock screen blocks gestures");
		/* Only the flag is read: without frames, the rest of the pass leaves them alone. */
		state.frame_count=0;
		state.locked=false;
		(void)wm_sync_all(&state);
		check_named(state.locked==(index==1U),"a delegated boot menu locks the manager, a lock screen shown alone does not");
		state.frame_count=1;
		state.locked=false;
		state.modal_id=modal;state.modal_return=(wm_window_ref){client,1};
		size_t first=mock.count;
		wm_modal_restore(&state);
		check_named(wm_mock_action_since(&mock,first,WM_TEST_ACTIVATE,lock,0),
			"a closed modal returns to a delegated lock screen or boot menu");
		wm_test_windows[1].role=WINDOW_ROLE_NONE;
		check_named(wm_focus_successor(&state)==&frame,"an app's window of that title holds nothing");
		check_named(!wm_gesture_navigation_blocked(&state),"an app's window of that title blocks no gesture");
		state.frame_count=0;
		state.locked=true;
		(void)wm_sync_all(&state);
		check_named(!state.locked,"an app's window of that title does not lock");
		state.frame_count=1;
		state.locked=false;
		state.modal_id=modal;state.modal_return=(wm_window_ref){client,1};
		first=mock.count;
		wm_modal_restore(&state);
		check_named(!wm_mock_action_since(&mock,first,WM_TEST_ACTIVATE,lock,0),
			"a closed modal does not go to an app's window of that title");
		wm_test_windows[1].owner_uid=0;
		check_named(!wm_focus_successor(&state),"root's lock screen or boot menu keeps the focus");
	}
	wm_test_windows[0].owner_tgid=100;
	wm_test_windows[1].owner_uid=1000;
	state.launch_focus.lookup=wm_test_app_lookup;
	state.launch_focus.held_count=0;
	check_named(!wm_focus_successor(&state),"an application that never had the focus does not take over");
	wm_focus_remember(&state,(wm_window_ref){client,1});
	check_named(wm_focus_successor(&state)==&frame,"an application that had the focus may get it back");
	/* More windows of another owner than the list holds push out their own, not this one. */
	for(uint64_t birth=1;birth<=WM_FOCUS_HELD_CAPACITY+1U;birth++)
		wm_focus_remember(&state,(wm_window_ref){9999,birth});
	check_named(wm_focus_successor(&state)==&frame&&state.launch_focus.held_count==WM_FOCUS_HELD_CAPACITY,
		"a full focus history keeps the window of another application");
	/* The same window in a frame made anew, then another window that reused its id. */
	wm_frame remade={.alive=true,.visible=true,.client_id=client,.client_birth=1};
	frames[0]=&remade;
	check_named(wm_focus_successor(&state)==&remade,"the focus is remembered by window, not by frame");
	remade.client_birth=2;
	check_named(!wm_focus_successor(&state),"a new window under an old id has not had the focus");
	frames[0]=&frame;
	/* After a restart of the manager, what has the focus then had it rightfully. */
	state.launch_focus.held_count=0;
	wm_test_focused_id=client;
	wm_focus_restore(&state);
	wm_test_focused_id=WINDOW_UAPI_ID_AUTO;
	check_named(wm_focus_successor(&state)==&frame,"the focus reported at start is remembered");

	/* No group events: the manager runs, and focuses a launch only from the desktop. */
	state.bus=ipcbus_create();
	/* The kernel takes no such path, as it would refuse a manager that may not subscribe. */
	wm_launch_watch(&state,"not-a-path");
	check_named(state.launch_focus.degraded,"a failed subscription leaves the manager degraded");
	ipcbus_destroy(state.bus);
	state.bus=-1;
	state.launch_focus.list=wm_test_app_list;
	state.launch_focus.floor=4U;
	wm_test_windows[1].owner_tgid=0;
	state.shell_window_id=0;
	wm_test_focused_id=lock;
	check_named(!wm_test_focus_admits(&state,client),"a degraded launch does not take the focus from a dialog");
	state.shell_window_id=lock;
	check_named(wm_test_focus_admits(&state,client),"a degraded launch takes the focus on the desktop");
	state.launch_focus.window=(wm_window_ref){0};
	check_named(!wm_test_focus_admits(&state,client),"and takes it only once");
	state.launch_focus.floor=4U;
	wm_test_focused_id=WINDOW_UAPI_ID_AUTO;
	check_named(wm_test_focus_admits(&state,client),"a degraded launch takes the focus no window has");
	state.shell_window_id=0;
	state.launch_focus.list=NULL;
	state.launch_focus.degraded=false;
	state.launch_focus.lookup=NULL;
	wm_test_window_fixture=false;
	ipcbus_message root={.uid=0},shell={.uid=952,.tgid=101,.bus=5};
	check_named(wm_system_caller(&state,&root),"root may ask for system UI");
	check_named(!wm_system_caller(&state,&shell),"a shell that has not attached may not");
}

typedef int32_t(*wm_test_handler)(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
/* The birth the shell names with an application's window. */
static uint64_t wm_test_call_birth;

static int32_t wm_test_shell_call(wm_state*state,const ipcbus_message*shell,wm_test_handler handler,uint32_t id){
	ipcbus_message message=*shell;
	ipcbus_writer args;
	const void*data;
	size_t length;
	int32_t status=-EIO;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	wm_test_put_int(&args,"id",id);
	if(wm_test_call_birth)wm_test_put_int(&args,"birth",(int64_t)wm_test_call_birth);
	wm_test_put_int(&args,"top",0);
	wm_test_put_int(&args,"bottom",0);
	wm_test_put_int(&args,"generation",1);
	wm_test_put_int(&args,"sourceBustype",1);
	wm_test_put_int(&args,"sourceVendor",1);
	wm_test_put_int(&args,"sourceProduct",1);
	wm_test_put_int(&args,"sourceVersion",1);
	ipcbus_write_key(&args,"grabbed");ipcbus_write_bool(&args,!wm_test_ungrab);
	ipcbus_write_key(&args,"visible");ipcbus_write_bool(&args,true);
	ipcbus_write_map_end(&args);
	if(ipcbus_writer_finish(&args,&data,&length)==0){
		message.value=ipcbus_view_root(data,length,NULL);
		status=handler(-1,NULL,&message,state);
	}
	ipcbus_writer_fini(&args);
	return status;
}

/* The two calls that move the focus for the input service are held to what an activation is. */
static void wm_test_route_focus(
	wm_state*state,wm_action_mock*mock,uint32_t id,int32_t refused,const char*what
){
	static const struct{
		wm_test_handler handler;
		const char*name;
	}calls[]={{wm_on_focus_window,"FocusWindow"},{wm_on_route_input,"RouteInput"}};
	const ipcbus_message admin={.uid=0,.role=AUX_ROLE_ADMIN,.caps=~UINT64_C(0)};
	char name[128];
	for(size_t index=0;index<sizeof(calls)/sizeof(*calls);index++){
		uint32_t focused=wm_test_focused_id;
		mock->count=0;
		int32_t status=wm_test_shell_call(state,&admin,calls[index].handler,id);
		bool asked=mock->count&&mock->actions[0].id==id;
		snprintf(name,sizeof(name),"%s: %s",calls[index].name,what);
		check_named(refused?status==refused&&!mock->count&&wm_test_focused_id==focused:
			asked&&status!=-EBUSY&&status!=-EPERM,name);
		wm_test_focused_id=focused;
	}
	mock->count=0;
}

/* The calls which move windows or take their input: refused whole, or ending on their own for want of more. */
static void wm_test_desktop_calls(wm_state*state,wm_action_mock*mock,int32_t refused,const char*what){
	static const struct{
		wm_test_handler handler;
		const char*name;
	}calls[]={
		{wm_on_migrate_window,"MigrateWindow"},{wm_on_move_window,"MoveWindow"},
		{wm_on_touchpad_route,"TouchpadRoute"},{wm_on_choose_layout,"ChooseLayout"},
		{wm_on_split,"Split"},{wm_on_set_split_ratio,"SetSplitRatio"},{wm_on_float,"Float"},
	};
	const ipcbus_message admin={.uid=0,.role=AUX_ROLE_ADMIN,.caps=~UINT64_C(0)};
	char name[128];
	for(size_t index=0;index<sizeof(calls)/sizeof(*calls);index++){
		mock->count=0;
		int32_t status=wm_test_shell_call(state,&admin,calls[index].handler,1);
		snprintf(name,sizeof(name),"%s: %s",calls[index].name,what);
		check_named(refused?status==refused&&!mock->count:status!=-EBUSY&&status!=-EPERM,name);
	}
	mock->count=0;
}

/* Placeholder and FreezeInput are judged by their window: what a restriction rests on is refused. */
static void wm_test_target(wm_state*state,wm_action_mock*mock,uint32_t id,int32_t refused,const char*what){
	static const struct{
		wm_test_handler handler;
		const char*name;
	}calls[]={{wm_on_placeholder,"Placeholder"},{wm_on_freeze_input,"FreezeInput"}};
	const ipcbus_message admin={.uid=0,.role=AUX_ROLE_ADMIN,.caps=~UINT64_C(0)};
	char name[128];
	for(size_t index=0;index<sizeof(calls)/sizeof(*calls);index++){
		mock->count=0;
		int32_t status=wm_test_shell_call(state,&admin,calls[index].handler,id);
		bool shown=wm_mock_action(mock,0,WM_TEST_SET_VISIBLE,id,1);
		snprintf(name,sizeof(name),"%s: %s",calls[index].name,what);
		check_named(refused?status==refused&&!mock->count:
			status!=-EBUSY&&status!=-EPERM&&(calls[index].handler!=wm_on_placeholder||shown),name);
	}
	mock->count=0;
}

/* A grab of the touchpad is let go by the manager as the desktop is restricted. */
static bool wm_test_grab(wm_state*state,wm_action_mock*mock,const ipcbus_message*shell){
	mock->count=0;
	bool held=wm_test_shell_call(state,shell,wm_on_touchpad_route,0)==0&&
		wm_mock_action(mock,0,WM_TEST_TOUCHPAD,0,1);
	mock->count=0;
	return held;
}

/* A system modal begins or ends, as far as the grabs are concerned. */
static void wm_test_modal(wm_state*state,wm_action_mock*mock,uint32_t id){
	mock->count=0;
	state->modal_id=id,state->modal_birth=id?1:0;
	wm_touchpad_sync(state);
}

/* A grab comes back after a restriction, unless its grantor let it go or left. */
static void wm_test_grab_resume(
	wm_state*state,wm_action_mock*mock,const ipcbus_message*shell,uint32_t modal
){
	check_named(wm_test_grab(state,mock,shell),"grab before a modal");
	wm_test_modal(state,mock,modal);
	check_named(wm_mock_action(mock,0,WM_TEST_TOUCHPAD,0,0),"a modal suspends the grab");
	wm_test_modal(state,mock,0);
	check_named(wm_mock_action(mock,0,WM_TEST_TOUCHPAD,0,1),"and it comes back after");
	wm_test_touchpad_fails=1;
	wm_test_modal(state,mock,modal);
	wm_touchpad_sync(state);
	check_named(wm_mock_action(mock,0,WM_TEST_TOUCHPAD,0,0),"a release which failed is tried again");
	wm_test_ungrab=true,mock->count=0;
	check_named(wm_test_shell_call(state,shell,wm_on_touchpad_route,0)==0,"the grantor lets go meanwhile");
	wm_test_ungrab=false;
	wm_test_modal(state,mock,0);
	check_named(!mock->count,"what was let go is not taken again");
	check_named(wm_test_grab(state,mock,shell),"grab once more");
	wm_test_modal(state,mock,modal);
	wm_test_touchpad_fails=1;
	wm_test_modal(state,mock,0);
	check_named(!mock->count,"a grab which cannot be taken back yet stays suspended");
	wm_touchpad_sync(state);
	check_named(wm_mock_action(mock,0,WM_TEST_TOUCHPAD,0,1),"and the next event takes it");
	wm_test_modal(state,mock,modal);
	wm_test_touchpad_fails=1;
	wm_test_modal(state,mock,0);
	check_named(wm_test_grab(state,mock,shell),"its grantor may ask for it meanwhile");
	wm_touchpad_sync(state);
	check_named(!mock->count,"which leaves nothing to take back");
	wm_test_modal(state,mock,modal);
	int ready[2];
	if(pipe(ready))abort();
	pid_t gone=fork();
	if(!gone){char byte;close(ready[1]);(void)read(ready[0],&byte,1);_exit(0);}
	int pidfd=pidfd_open(gone,0);
	close(ready[0]),close(ready[1]);
	(void)waitpid(gone,NULL,0);
	for(size_t index=0;index<WM_TOUCHPAD_GRAB_MAX;index++)
		if(state->touchpad_grabs[index].held)state->touchpad_grabs[index].pidfd=pidfd;
	wm_test_modal(state,mock,0);
	check_named(gone>0&&!mock->count,"a grantor which left gets nothing back");
}

/* The supervisor names the shell's process, and the shell the window it shows. */
static bool wm_test_attach_shell(wm_state*state,const ipcbus_message*shell,uint32_t id,uint64_t birth){
	ipcbus_message message=*shell;
	ipcbus_writer args;
	const void*data;
	size_t length;
	int32_t status=-EIO;
	if(state->trust.shell_fd>=0)close(state->trust.shell_fd);
	state->trust.shell_id=0,state->trust.shell_bus=0;
	state->trust.shell_tgid=shell->tgid;
	state->trust.shell_fd=pidfd_open(getpid(),0);
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	ipcbus_write_key(&args,"surface");
	ipcbus_write_map_begin(&args);
	wm_test_put_int(&args,"id",id);
	wm_test_put_int(&args,"birth",(int64_t)birth);
	ipcbus_write_map_end(&args);
	ipcbus_write_map_end(&args);
	if(ipcbus_writer_finish(&args,&data,&length)==0){
		message.value=ipcbus_view_root(data,length,NULL);
		status=wm_on_attach_shell(-1,NULL,&message,state);
	}
	ipcbus_writer_fini(&args);
	return status==0&&wm_trust_shell(state,shell);
}

/* Each look at the shell is judged by its own outcome, not by an errno left from before. */
static void test_shell_trust(void){
	static wm_state state;
	static wm_action_mock mock;
	const uint32_t id=7;
	const ipcbus_message shell={
		.uid=952,.gid=WINDOW_GUI_CLIENT_GID,.tgid=getpid(),.bus=5,.role=AUX_ROLE_SERVICE,
	};
	bool held=true;
	wm_mock_state_init(&state,&mock);
	state.bus=-1;
	state.trust=(wm_trust){.supervisor_fd=pidfd_open(getpid(),0),.shell_fd=-1,.touchpad_fd=-1};
	wm_test_window_fixture=true;
	wm_test_window_count=1;
	wm_test_windows[0]=(gui_window_manager_window){
		.id=id,.birth=3,.flags=WINDOW_STATE_VISIBLE,.role=WINDOW_ROLE_SHELL,.title="Desktop Shell",
		.owner_uid=shell.uid,.owner_pid=getpid(),.owner_tgid=shell.tgid,.owner_bus=shell.bus,
	};
	check_named(wm_test_attach_shell(&state,&shell,id,3),"the shell attaches as its own account");
	errno=EIO;
	wm_trust_check_shell(&state);
	check_named(state.trust.shell_id==id,"a shell that is still there keeps its trust");
	/* The lookup itself asks again after EAGAIN: another error is one failed look each. */
	mock.output->fail_method="ManagerWindow",mock.output->fail_errno=EBUSY,mock.output->fail_count=2;
	errno=ENOENT;
	wm_trust_check_shell(&state);
	check_named(state.trust.shell_id==id&&!wm_trust_shell(&state,&shell),
		"a shell that cannot be looked up now is refused, but not forgotten");
	check_named(wm_trust_shell(&state,&shell),"and is trusted again once it can be");
	for(unsigned round=0;round<2U;round++){
		wm_trust_check_shell(&state);
		mock.output->fail_method="ManagerWindow",mock.output->fail_count=WM_TRUST_SHELL_DOUBTS-1U;
		for(unsigned look=1;look<WM_TRUST_SHELL_DOUBTS;look++)wm_trust_check_shell(&state);
		held=held&&state.trust.shell_id==id;
	}
	wm_trust_check_shell(&state);
	check_named(held&&state.trust.shell_id==id,"looks that fail are counted in a row only");
	mock.output->fail_method="ManagerWindow",mock.output->fail_count=WM_TRUST_SHELL_DOUBTS;
	for(unsigned look=0;look<WM_TRUST_SHELL_DOUBTS;look++)wm_trust_check_shell(&state);
	check_named(!state.trust.shell_id,"a shell that is never found loses its trust");
	check_named(wm_test_attach_shell(&state,&shell,id,3),"attach again");
	wm_test_windows[0].owner_uid=1000;
	errno=EAGAIN;
	wm_trust_check_shell(&state);
	check_named(!state.trust.shell_id,"another account's window takes the trust away at once");
	wm_test_windows[0].owner_uid=shell.uid;
	check_named(wm_test_attach_shell(&state,&shell,id,3),"attach once more");
	wm_test_window_count=0;
	errno=EBUSY;
	wm_trust_check_shell(&state);
	check_named(!state.trust.shell_id,"a shell window that is gone does too");
	wm_test_window_fixture=false;
	if(state.trust.shell_fd>=0)close(state.trust.shell_fd);
	if(state.trust.supervisor_fd>=0)close(state.trust.supervisor_fd);
}

/* The output is locked with no lock screen up: it stays so until the shell shows one. */
static void wm_test_output_lock_pending(
	wm_state*state,wm_action_mock*mock,const ipcbus_message*shell,uint32_t shell_id,uint32_t client,const char*what
){
	char name[128];
	mock->count=0;
	snprintf(name,sizeof(name),"%s: the output stays locked with no lock screen",what);
	check_named(wm_sync_all(state)==0&&state->locked&&state->output_locked&&!state->lock_id&&wm_test_lock_birth,name);
	snprintf(name,sizeof(name),"%s: a work area does not unlock it",what);
	check_named(wm_test_shell_call(state,shell,wm_on_set_workarea,shell_id)==-EBUSY&&wm_test_lock_birth&&
		!wm_mock_action_since(mock,0,WM_TEST_SET_LOCKED,shell_id,0),name);
	(void)wm_manager_activate(state,client,false);
	snprintf(name,sizeof(name),"%s: nothing behind the lock takes the focus",what);
	check_named(!wm_mock_action_since(mock,0,WM_TEST_ACTIVATE,client,0),name);
}

/* The shell's own lock screen ends it. */
static void wm_test_output_lock_unlock(
	wm_state*state,const ipcbus_message*shell,uint32_t shell_id,uint32_t lock,const char*what
){
	char name[128];
	snprintf(name,sizeof(name),"%s: the shell's lock screen comes up and unlocks",what);
	check_named(wm_test_shell_call(state,shell,wm_on_show_modal,lock)==0&&state->locked&&state->lock_id==lock&&
		wm_test_shell_call(state,shell,wm_on_hide_modal,lock)==0&&!state->locked&&!wm_test_lock_birth,name);
	snprintf(name,sizeof(name),"%s: and the work area is taken again",what);
	check_named(wm_sync_all(state)==0&&!state->locked&&!state->output_locked&&
		wm_test_shell_call(state,shell,wm_on_set_workarea,shell_id)==0,name);
}

/* Unlocking gives the focus back to an application, or to none when there is none to have it. */
static void wm_test_output_lock_focus(
	wm_state*state,const ipcbus_message*shell,uint32_t shell_id,uint32_t client,uint32_t lock
){
	const uint32_t other=12;
	wm_frame first={.alive=true,.visible=true,.client_id=client,.client_birth=1};
	wm_frame second={.alive=true,.visible=true,.client_id=other,.client_birth=1};
	wm_frame*frames[]={&first,&second};
	state->manager.caps.features|=WINDOW_FEATURE_DESKTOPS;
	state->frames=frames,state->frame_count=2;
	wm_test_windows[3]=wm_test_windows[0];
	wm_test_windows[3].id=other;
	wm_test_window_count=4;
	for(uint32_t index=0;index<wm_test_window_count;index++)
		wm_test_windows[index].desktop_id=1,wm_test_windows[index].z=(int32_t)index+1;
	wm_test_focused_id=client;
	check_named(wm_test_shell_call(state,shell,wm_on_show_modal,lock)==0&&
		wm_test_shell_call(state,shell,wm_on_hide_modal,lock)==0&&wm_test_focused_id==client,
		"unlocking returns to the window that had the focus, not to the one on top");
	check_named(wm_test_shell_call(state,shell,wm_on_show_modal,lock)==0,"lock with an application focused");
	wm_test_windows[2].birth++;
	wm_test_focused_id=shell_id;
	check_named(wm_test_shell_call(state,shell,wm_on_show_modal,lock)==0&&
		wm_test_shell_call(state,shell,wm_on_hide_modal,lock)==0&&wm_test_focused_id==client,
		"another lock screen still returns to it");
	wm_test_focused_id=client;
	check_named(wm_test_shell_call(state,shell,wm_on_show_modal,lock)==0,"lock with it focused again");
	wm_test_windows[0].birth++,first.client_birth++;
	check_named(wm_test_shell_call(state,shell,wm_on_hide_modal,lock)==0&&wm_test_focused_id==other,
		"a window with the id of one that had the focus does not get it back");
	state->modal_id=30,state->modal_return=(wm_window_ref){client,1};
	wm_test_focused_id=shell_id;
	wm_modal_restore(state);
	check_named(wm_test_focused_id==other,"nor after a modal");
	for(unsigned round=0;round<4U;round++){
		static const char*const names[]={
			"a new manager gives the focus to the application on top",
			"not to one that is hidden",
			"nor to one on another desktop",
			"nor to the shell when no application is left",
		};
		if(round==1U)wm_test_windows[3].flags=0;
		if(round==2U)wm_test_windows[3].flags=WINDOW_STATE_VISIBLE,wm_test_windows[3].desktop_id=2;
		if(round==3U)wm_test_windows[0].flags=0;
		state->lock_return=(wm_window_ref){0};
		state->locked=state->output_locked=true;
		wm_test_lock_birth=wm_test_windows[2].birth;
		wm_test_focused_id=shell_id;
		check_named(wm_test_shell_call(state,shell,wm_on_show_modal,lock)==0&&
			wm_test_shell_call(state,shell,wm_on_hide_modal,lock)==0&&!state->locked&&
			wm_test_focused_id==(round==0?other:round==3U?lock:client),names[round]);
	}
	state->frames=NULL,state->frame_count=0;
}

/* On a phone the lock screen is seen to go, but only over an output already unlocked. */
static void wm_test_output_lock_leaves(
	wm_state*state,wm_action_mock*mock,const ipcbus_message*shell,uint32_t client,uint32_t lock
){
	const size_t capacity=WM_TEST_ACTION_CAPACITY;
	const bool mobile=state->mobile_layout,running=state->running;
	size_t unlocked=capacity,moved=capacity,hidden=capacity;
	uint64_t until;
	state->mobile_layout=state->running=true;
	wm_test_window_count=3;
	wm_test_windows[0].flags=WINDOW_STATE_VISIBLE|WINDOW_STATE_OPAQUE;
	wm_test_windows[2].flags=WINDOW_STATE_OPAQUE;
	wm_test_focused_id=client;
	check_named(wm_test_shell_call(state,shell,wm_on_show_modal,lock)==0,"lock a phone");
	mock->count=0;
	mock->transient_action=WM_TEST_SET_LOCKED,mock->transient_id=lock;
	mock->transient_failures=1,mock->transient_error=EIO;
	check_named(wm_test_shell_call(state,shell,wm_on_hide_modal,lock)<0&&state->locked&&state->lock_id==lock&&
		!state->transition.active&&!state->lock_leaving.id&&(wm_test_windows[2].flags&WINDOW_STATE_VISIBLE),
		"a phone that does not unlock keeps its lock screen where it is");
	mock->count=0;
	check_named(wm_test_shell_call(state,shell,wm_on_hide_modal,lock)==0&&!state->locked&&!wm_test_lock_birth&&
		state->transition.active&&(wm_test_windows[2].flags&WINDOW_STATE_VISIBLE)&&wm_test_focused_id==client,
		"a phone's lock screen is still seen once the output is unlocked and the focus is back");
	for(size_t index=mock->count;index-->0;){
		if(wm_mock_action(mock,index,WM_TEST_SET_LOCKED,lock,0))unlocked=index;
		if(mock->actions[index].action==WM_TEST_MOVE&&mock->actions[index].id==lock)moved=index;
	}
	check_named(unlocked<moved&&moved<capacity,"it moves only after the unlock");
	check_named(!wm_gesture_navigation_blocked(state),"on its way out it holds nothing from the user");
	check_named(wm_test_shell_call(state,shell,wm_on_show_modal,lock)==0&&state->locked&&!state->transition.active&&
		(wm_test_windows[2].flags&WINDOW_STATE_VISIBLE)&&wm_gesture_navigation_blocked(state),
		"locked again on its way out, it is up and stays up");
	check_named(wm_test_shell_call(state,shell,wm_on_hide_modal,lock)==0&&state->transition.active,"unlock the phone");
	mock->count=0;
	for(until=wm_now_ms()+2000U;state->transition.active&&wm_now_ms()<until;)
		if(wm_state_step(state,0)<0)break;
	for(size_t index=0;index<mock->count;index++)
		if(wm_mock_action(mock,index,WM_TEST_SET_VISIBLE,lock,0))hidden=index;
	check_named(!state->transition.active&&!state->lock_leaving.id&&hidden<mock->count&&
		!(wm_test_windows[2].flags&WINDOW_STATE_VISIBLE),"in the end it is hidden");
	check_named(wm_mock_move(mock,hidden+1U,lock,wm_test_windows[2].x,0),"and back in its place for the next lock");
	state->mobile_layout=mobile,state->running=running;
}

static bool wm_test_in_place(const struct wm_window_transition*tr){
	return tr->last_x==tr->end_x&&tr->last_y==tr->end_y&&
		tr->last_w==tr->end_w&&tr->last_h==tr->end_h&&!tr->last_radius;
}

/* Activates the client, which has to draw anew, with a card on its way for so long. */
static bool wm_test_launch_on_card(
	wm_state*state,const ipcbus_message*shell,uint32_t client,uint64_t elapsed_ms
){
	wm_test_windows[0].flags=WINDOW_STATE_OPAQUE;
	wm_test_windows[0].activity=WINDOW_ACTIVITY_STOPPED;
	wm_test_windows[0].frame=5;
	state->launch_origin=(struct wm_launch_origin){
		.valid=true,.cold=true,.x=100,.y=200,.width=60,.height=60,.stamp_ms=wm_now_ms()-elapsed_ms,
	};
	return wm_test_shell_call(state,shell,wm_on_activate,client)==0&&state->transition.active&&
		state->transition.waiting_first_frame&&(wm_test_windows[0].flags&WINDOW_STATE_VISIBLE);
}

/* Lets the window come in: all the time in its place, and seen no earlier than the card is there. */
static bool wm_test_fades_in_place(wm_state*state){
	const struct wm_window_transition*tr=&state->transition;
	const uint64_t there=tr->card_there_ms,until=wm_now_ms()+2000U;
	uint8_t opacity=tr->last_opacity;
	bool fades=true;
	while(tr->active&&wm_now_ms()<until){
		if(wm_state_step(state,0)<0)return false;
		if(!tr->active)break;
		fades=fades&&wm_test_in_place(tr)&&tr->last_opacity>=opacity&&
			(tr->last_opacity==1U||wm_now_ms()>=there);
		opacity=tr->last_opacity;
	}
	return !tr->active&&fades&&wm_now_ms()>=there+WM_LAUNCH_FADE_MS;
}

/* An application that has to draw anew is awaited behind the shell's card, and takes its place. */
static void wm_test_launch_card(
	wm_state*state,wm_action_mock*mock,const ipcbus_message*shell,uint32_t client
){
	const gui_window_manager_window saved=wm_test_windows[0];
	const bool mobile=state->mobile_layout,running=state->running;
	const uint32_t count=wm_test_window_count;
	const struct wm_window_transition*tr=&state->transition;
	const size_t minimized=state->minimized_count;
	uint64_t until;
	state->mobile_layout=state->running=true;
	wm_test_window_count=2;
	wm_test_call_birth=saved.birth;
	wm_test_windows[0].desktop_id=mock->active_desktop?:1U;
	check_named(wm_test_launch_on_card(state,shell,client,0),
		"an open application that dropped its picture is awaited");
	check_named(wm_test_in_place(tr)&&tr->last_opacity==1U,"it waits in its place, unseen while the card grows");
	wm_test_windows[0].frame=6;
	state->transition.next_frame_ms=0;
	state->changes=0;
	check_named(wm_state_step(state,0)==0&&!tr->waiting_first_frame&&(state->changes&WM_CHANGE_WINDOWS),
		"the shell hears of its next frame");
	check_named(wm_test_fades_in_place(state),"it is seen once the card has its place, and fades in over it");
	/* Slower than the card. */
	check_named(wm_test_launch_on_card(state,shell,client,WM_LAUNCH_CARD_MS+WM_LAUNCH_FADE_MS),"it is awaited again");
	state->transition.next_frame_ms=0;
	check_named(wm_state_step(state,0)==0&&tr->waiting_first_frame&&wm_test_in_place(tr)&&tr->last_opacity==1U,
		"a card that is there has nothing to show yet");
	wm_test_windows[0].frame=6;
	state->transition.next_frame_ms=0;
	check_named(wm_state_step(state,0)==0&&tr->active&&!tr->waiting_first_frame&&tr->last_opacity<UINT8_MAX,
		"its next frame starts it");
	check_named(wm_test_fades_in_place(state),"it fades in over the card, which is never seen beside it");
	/* Sent away before it was to be seen, it goes from all of it. */
	check_named(wm_test_launch_on_card(state,shell,client,0),"it is awaited once more");
	wm_test_windows[0].opacity=tr->last_opacity;
	check_named(wm_test_shell_call(state,shell,wm_on_minimize,client)==0&&tr->active&&tr->closing&&
		tr->start_opacity==UINT8_MAX,"put away while it fades in, it is seen to go");
	for(until=wm_now_ms()+2000U;tr->active&&wm_now_ms()<until;)if(wm_state_step(state,0)<0)break;
	state->minimized_count=minimized;
	wm_test_call_birth=0;
	wm_test_windows[0]=saved;
	wm_test_window_count=count;
	state->mobile_layout=mobile,state->running=running;
}

/* Whatever fails once the output is locked, it stays so until the shell tries again, or the user unlocks. */
static void wm_test_output_lock_halfway(
	wm_state*state,wm_action_mock*mock,const ipcbus_message*shell,uint32_t shell_id,uint32_t client,uint32_t lock
){
	static const struct{
		uint32_t action;
		const char*what;
	}steps[]={
		{WM_TEST_SET_VISIBLE,"a lock screen not shown"},
		{WM_TEST_SET_MODAL,"a lock screen not modal"},
		{WM_TEST_ACTIVATE,"a lock screen without the focus"},
	};
	char name[128];
	for(size_t index=0;index<sizeof(steps)/sizeof(*steps);index++)for(unsigned again=0;again<2U;again++){
		wm_test_focused_id=client;
		mock->count=0;
		mock->transient_action=steps[index].action,mock->transient_id=lock;
		mock->transient_failures=1,mock->transient_error=EIO;
		snprintf(name,sizeof(name),"%s: the output stays locked",steps[index].what);
		check_named(wm_test_shell_call(state,shell,wm_on_show_modal,lock)<0&&state->locked&&state->output_locked&&
			!state->lock_id&&wm_test_lock_birth==wm_test_windows[2].birth&&
			!wm_mock_action_since(mock,0,WM_TEST_SET_LOCKED,lock,0),name);
		wm_test_output_lock_pending(state,mock,shell,shell_id,client,steps[index].what);
		wm_test_focused_id=shell_id;
		if(again)check_named(wm_test_shell_call(state,shell,wm_on_show_modal,lock)==0&&state->lock_id==lock,
			"the shell's next try brings the lock screen up");
		snprintf(name,sizeof(name),"%s: %s unlocks and returns the focus",steps[index].what,again?"tried again, it":"the user");
		check_named(wm_test_shell_call(state,shell,wm_on_hide_modal,lock)==0&&!state->locked&&!state->output_locked&&
			!wm_test_lock_birth&&!(wm_test_windows[2].flags&WINDOW_STATE_VISIBLE)&&wm_test_focused_id==client,name);
	}
	check_named(wm_test_shell_call(state,shell,wm_on_hide_modal,lock)<0,"an unlocked output has nothing to unlock");
}

/* The output is locked before its lock screen shows, and until every step of the unlock is done. */
static bool wm_test_window_shown(uint32_t id){
	for(uint32_t index=0;index<wm_test_window_count;index++)
		if(wm_test_windows[index].id==id)return wm_test_windows[index].flags&WINDOW_STATE_VISIBLE;
	return false;
}

/* Between the start of a kiosk and its program's window nothing of the desktop is seen or takes input. */
static void test_kiosk_armed(void){
	static wm_state state;
	static wm_action_mock mock;
	const uint32_t client=11,shell_id=7;
	const ipcbus_message shell={
		.uid=952,.gid=WINDOW_GUI_CLIENT_GID,.tgid=getpid(),.bus=5,.role=AUX_ROLE_SERVICE,
	};
	wm_mock_state_init(&state,&mock);
	window_fake_fini(&wm_cover_output);
	window_fake_init(&wm_cover_output,800,600);
	if((state.bus=ipcbus_create())<0)abort();
	state.changed_channel=state.workarea_property=state.activity_property=state.ime_property=-1;
	state.safe_area_property=state.navigation_property=state.output_event_subscription=-1;
	state.output_width=800,state.output_height=600;
	state.trust=(wm_trust){
		.shell_id=shell_id,.shell_birth=1,.shell_uid=shell.uid,.shell_gid=shell.gid,
		.shell_tgid=shell.tgid,.shell_bus=shell.bus,
		.shell_fd=pidfd_open(getpid(),0),.supervisor_fd=pidfd_open(getpid(),0),.touchpad_fd=-1,
	};
	state.shell_window_id=shell_id,state.shell_window_birth=1;
	state.shell_window_role=WINDOW_ROLE_SHELL,state.shell_window_shown=true;
	wm_test_window_fixture=true;
	wm_test_window_count=2;
	wm_test_focused_id=client;
	wm_test_windows[0]=(gui_window_manager_window){
		.id=client,.birth=1,.flags=WINDOW_STATE_VISIBLE,.owner_uid=1000,.width=800,.height=600,
	};
	wm_test_windows[1]=(gui_window_manager_window){
		.id=shell_id,.birth=1,.flags=WINDOW_STATE_VISIBLE,.role=WINDOW_ROLE_SHELL,.title="Desktop Shell",
		.owner_uid=shell.uid,.owner_pid=getpid(),.owner_tgid=shell.tgid,.owner_bus=shell.bus,
		.width=800,.height=600,
	};
	wm_cover_fails=true;
	check_named(wm_test_shell_call(&state,&shell,wm_on_arm_kiosk,0)<0&&!state.kiosk.active&&
		wm_test_window_shown(client),"a kiosk which cannot be covered does not begin");
	wm_cover_fails=false;
	wm_cover_output.hook=wm_cover_hook;
	static const char*const methods[]={"Present","Restack"};
	for(size_t index=0;index<2;index++){
		wm_cover_refuses=methods[index];
		check_named(wm_test_shell_call(&state,&shell,wm_on_arm_kiosk,0)<0&&!state.kiosk.active&&
			!state.kiosk_cover&&wm_test_window_shown(client),
			index?"a cover which cannot be raised begins no kiosk":
			"a cover which cannot be shown begins no kiosk");
	}
	wm_cover_refuses=NULL;
	state.modal_id=shell_id,state.modal_birth=1;
	check_named(wm_test_shell_call(&state,&shell,wm_on_arm_kiosk,0)==-EBUSY&&!state.kiosk.active,
		"no kiosk begins behind a system modal");
	check_named(wm_test_shell_call(&state,&shell,wm_on_enter_kiosk,client)==-EBUSY,
		"nor is a window entered then");
	state.modal_id=0,state.modal_birth=0;
	check_named(wm_test_shell_call(&state,&shell,wm_on_arm_kiosk,0)==0&&state.kiosk.active&&
		!state.kiosk.window_id&&state.kiosk_cover,"an armed kiosk covers the output");
	check_named(!wm_test_window_shown(client)&&wm_test_window_shown(shell_id),
		"it hides what was up, and leaves the shell to report over the cover");
	check_named(!wm_kiosk_takes_input(&state,client),"nothing hidden takes input");
	state.output_width=600,state.output_height=800;
	check_named(wm_sync_all(&state)==0&&state.kiosk_cover&&state.kiosk_cover_width==600&&
		state.kiosk_cover_height==800,"the cover follows a turned output");
	state.output_width=800,state.output_height=600;
	wm_cover_refuses="Restack";
	check_named(wm_sync_all(&state)==0&&state.kiosk_cover&&state.kiosk_cover_width==600,
		"a new cover which cannot be raised leaves the old one up");
	wm_cover_refuses=NULL;
	check_named(wm_sync_all(&state)==0&&state.kiosk_cover&&state.kiosk_cover_width==800,
		"and the next event replaces it");
	/* The shell dies: its window goes, the cover does not, and nothing comes back. */
	wm_test_window_count=1;
	check_named(wm_sync_all(&state)==0&&state.kiosk.active&&state.kiosk_cover&&
		!wm_test_window_shown(client)&&!wm_kiosk_takes_input(&state,client),
		"the output stays covered without its shell");
	wm_test_window_count=2;
	check(wm_sync_all(&state)==0,"the shell is back");
	wm_test_route_focus(&state,&mock,client,-EPERM,"nothing is given the focus before the program");
	wm_test_desktop_calls(&state,&mock,-EPERM,"refused while armed");
	check_named(wm_test_shell_call(&state,&shell,wm_on_enter_kiosk,client)==0&&
		state.kiosk.window_id==client&&wm_test_window_shown(client),"the program's window is entered");
	{
		ipcbus_writer reply;
		const void*data;
		size_t length;
		int64_t birth=0;
		ipcbus_writer_init(&reply,NULL,0);
		wm_kiosk_status_write(&state,&reply);
		check_named(!ipcbus_writer_finish(&reply,&data,&length)&&
			ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(data,length,NULL),"birth"),&birth)&&
			birth>0&&(uint64_t)birth==state.kiosk.window_birth,"the status names the window by its birth too");
		ipcbus_writer_fini(&reply);
	}
	check_named(wm_test_shell_call(&state,&shell,wm_on_arm_kiosk,0)==0&&state.kiosk.active&&
		!state.kiosk.window_id&&!wm_test_window_shown(client)&&state.kiosk_cover,
		"it is armed again after the program ends");
	check_named(wm_test_shell_call(&state,&shell,wm_on_exit_kiosk,0)==0&&!state.kiosk.active&&
		!state.kiosk_cover&&wm_test_window_shown(client),"leaving takes the cover away and shows the desktop");
	/* A manager the session starts in a kiosk has no shell to show over its cover. */
	check_named(wm_kiosk_arm(&state,false)==0&&state.kiosk.active&&!wm_test_window_shown(shell_id)&&
		!wm_test_window_shown(client),"an output with no kiosk shell is covered whole");
	check_named(wm_test_shell_call(&state,&shell,wm_on_exit_kiosk,0)==0,"and can be left");
	close(state.trust.shell_fd);close(state.trust.supervisor_fd);
	wm_test_window_fixture=false;
	ipcbus_destroy(state.bus);
}

/* As the shell asks for the keys, having seen the Scene at rev. */
static int32_t wm_test_take_keys(wm_state*state,const ipcbus_message*shell,uint32_t id,int64_t rev){
	ipcbus_message message=*shell;
	ipcbus_writer args;
	const void*data;
	size_t length;
	int32_t status=-EIO;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	wm_test_put_int(&args,"id",id);
	wm_test_put_int(&args,"rev",rev);
	ipcbus_write_map_end(&args);
	if(ipcbus_writer_finish(&args,&data,&length)==0){
		message.value=ipcbus_view_root(data,length,NULL);
		status=wm_on_activate(-1,NULL,&message,state);
	}
	ipcbus_writer_fini(&args);
	return status;
}

/* The shell takes the keys while no application is up, by a Scene that may be behind. */
static void test_keys_of_new_window(void){
	static wm_state state;
	static wm_action_mock mock;
	const uint32_t client=11,shell_id=7;
	const ipcbus_message shell={
		.uid=952,.gid=WINDOW_GUI_CLIENT_GID,.tgid=getpid(),.bus=5,.role=AUX_ROLE_SERVICE,
	};
	int64_t seen;
	wm_mock_state_init(&state,&mock);
	if((state.bus=ipcbus_create())<0)abort();
	snprintf(state.bus_path,sizeof(state.bus_path),"/test/wm-keys");
	state.changed_channel=state.workarea_property=state.activity_property=state.ime_property=-1;
	state.safe_area_property=state.navigation_property=state.output_event_subscription=-1;
	state.output_width=800,state.output_height=600;
	state.manager.caps.features|=WINDOW_FEATURE_DESKTOPS;
	state.trust=(wm_trust){
		.shell_id=shell_id,.shell_birth=1,.shell_uid=shell.uid,.shell_gid=shell.gid,
		.shell_tgid=shell.tgid,.shell_bus=shell.bus,
		.shell_fd=pidfd_open(getpid(),0),.supervisor_fd=pidfd_open(getpid(),0),.touchpad_fd=-1,
	};
	state.shell_window_id=shell_id,state.shell_window_birth=1;
	state.shell_window_role=WINDOW_ROLE_SHELL,state.shell_window_shown=true;
	wm_test_window_fixture=true;
	wm_test_window_count=2;
	wm_test_windows[0]=(gui_window_manager_window){
		.id=client,.birth=1,.owner_uid=1000,.width=800,.height=600,.desktop_id=1,
	};
	wm_test_windows[1]=(gui_window_manager_window){
		.id=shell_id,.birth=1,.flags=WINDOW_STATE_VISIBLE,.role=WINDOW_ROLE_SHELL,.title="Desktop Shell",
		.owner_uid=shell.uid,.owner_pid=getpid(),.owner_tgid=shell.tgid,.owner_bus=shell.bus,
		.width=800,.height=600,.desktop_id=1,
	};
	wm_test_focused_id=0;
	check_named(wm_scene_open(&state)==0&&wm_scene_publish(&state)==0,"a Scene with no application up");
	seen=(int64_t)state.scene_rev;
	check_named(wm_test_take_keys(&state,&shell,shell_id,seen)==0&&wm_test_focused_id==shell_id,
		"the shell takes the keys while no application is up");
	wm_test_windows[0].flags=WINDOW_STATE_VISIBLE;
	wm_test_focused_id=client;
	check_named(wm_test_take_keys(&state,&shell,shell_id,seen)==-ESTALE&&wm_test_focused_id==client,
		"an application that came up keeps them before the Scene tells of it");
	state.scene_dirty=true;
	check_named(wm_scene_publish(&state)==0&&(int64_t)state.scene_rev>seen&&
		wm_test_take_keys(&state,&shell,shell_id,seen)==-ESTALE&&wm_test_focused_id==client,
		"and after, from a shell that has not seen that Scene");
	check_named(wm_test_take_keys(&state,&shell,shell_id,(int64_t)state.scene_rev+1)==-ESTALE,
		"nor does the Scene of another manager count");
	check_named(wm_test_take_keys(&state,&shell,shell_id,0)==-EINVAL,"no Scene is without a number");
	check_named(wm_test_take_keys(&state,&shell,shell_id,(int64_t)state.scene_rev)==0&&
		wm_test_focused_id==shell_id,"a shell that saw the application and was left to takes them");
	wm_test_windows[0].flags=0;
	state.scene_dirty=true;
	seen=(int64_t)state.scene_rev;
	wm_test_focused_id=0;
	check_named(wm_scene_publish(&state)==0&&(int64_t)state.scene_rev>seen&&
		wm_test_take_keys(&state,&shell,shell_id,seen)==0&&wm_test_focused_id==shell_id,
		"one that went since is no reason to wait");
	close(state.trust.shell_fd);close(state.trust.supervisor_fd);
	free(state.scene);
	wm_test_window_fixture=false;
	ipcbus_destroy(state.bus);
}

static void test_output_lock(void){
	static wm_state state;
	static wm_action_mock mock;
	const uint32_t client=11,shell_id=7,lock=40;
	const ipcbus_message shell={
		.uid=952,.gid=WINDOW_GUI_CLIENT_GID,.tgid=getpid(),.bus=5,.role=AUX_ROLE_SERVICE,
	};
	const size_t capacity=WM_TEST_ACTION_CAPACITY;
	size_t locked=capacity,shown=capacity;
	wm_mock_state_init(&state,&mock);
	/* A pass over the windows publishes the configuration of each. */
	if((state.bus=ipcbus_create())<0)abort();
	state.changed_channel=state.workarea_property=state.activity_property=state.ime_property=-1;
	state.safe_area_property=state.navigation_property=state.output_event_subscription=-1;
	state.output_width=800,state.output_height=600;
	state.trust=(wm_trust){
		.shell_id=shell_id,.shell_birth=1,.shell_uid=shell.uid,.shell_gid=shell.gid,
		.shell_tgid=shell.tgid,.shell_bus=shell.bus,
		.shell_fd=pidfd_open(getpid(),0),.supervisor_fd=pidfd_open(getpid(),0),.touchpad_fd=-1,
	};
	state.shell_window_id=shell_id,state.shell_window_birth=1;
	state.shell_window_role=WINDOW_ROLE_SHELL,state.shell_window_shown=true;
	wm_test_window_fixture=true;
	wm_test_window_count=3;
	wm_test_focused_id=client;
	wm_test_windows[0]=(gui_window_manager_window){
		.id=client,.birth=1,.flags=WINDOW_STATE_VISIBLE,.owner_uid=1000,.width=800,.height=600,
	};
	wm_test_windows[1]=(gui_window_manager_window){
		.id=shell_id,.birth=1,.flags=WINDOW_STATE_VISIBLE,.role=WINDOW_ROLE_SHELL,.title="Desktop Shell",
		.owner_uid=shell.uid,.owner_pid=getpid(),.owner_tgid=shell.tgid,.owner_bus=shell.bus,
		.width=800,.height=600,
	};
	wm_test_windows[2]=wm_test_windows[1];
	wm_test_windows[2].id=lock,wm_test_windows[2].birth=2,wm_test_windows[2].flags=0;
	snprintf(wm_test_windows[2].title,sizeof(wm_test_windows[2].title),"Lock Screen");
	wm_test_route_focus(&state,&mock,client,0,"an unlocked window is given the focus");
	wm_test_desktop_calls(&state,&mock,0,"let through while nothing forbids it");
	wm_test_target(&state,&mock,client,0,"an ordinary window is served");
	check_named(wm_test_grab(&state,&mock,&shell),"the shell grabs the touchpad");
	check_named(wm_test_shell_call(&state,&shell,wm_on_enter_kiosk,client)==0&&
		wm_mock_action_since(&mock,0,WM_TEST_TOUCHPAD,0,0),"entering a kiosk lets the grab go");
	check_named(wm_test_shell_call(&state,&shell,wm_on_exit_kiosk,0)==0&&
		wm_mock_action_since(&mock,0,WM_TEST_TOUCHPAD,0,1),"and takes it again on leaving");
	wm_test_windows[0].flags=WINDOW_STATE_VISIBLE;
	wm_test_grab_resume(&state,&mock,&shell,shell_id);
	check(wm_kiosk_policy_enter(&state.kiosk,client,1)==0,"protect the application");
	wm_test_desktop_calls(&state,&mock,-EPERM,"refused under a kiosk");
	wm_test_target(&state,&mock,client,-EPERM,"the kiosk window is left alone");
	wm_test_target(&state,&mock,shell_id,-EPERM,"so is the shell's cover");
	mock.count=0;
	check_named(wm_test_shell_call(&state,&shell,wm_on_placeholder,lock)==0&&
		!wm_mock_action(&mock,0,WM_TEST_SET_VISIBLE,lock,1)&&state.kiosk_hidden_count==1&&
		state.kiosk_hidden[0].target.id==lock&&state.kiosk_hidden[0].visible,
		"another window is not shown over a kiosk, and will be when it ends");
	for(size_t index=0;index<WM_KIOSK_HIDDEN_MAX;index++)
		state.kiosk_hidden[index].target=(wm_window_ref){1000U+(uint32_t)index,1};
	state.kiosk_hidden_count=WM_KIOSK_HIDDEN_MAX;
	check_named(wm_test_shell_call(&state,&shell,wm_on_placeholder,lock)==-ENOSPC,
		"a window which cannot be remembered is refused");
	state.kiosk_hidden_count=0;
	wm_test_route_focus(&state,&mock,client,0,"the kiosk window is given the focus");
	wm_test_route_focus(&state,&mock,shell_id,-EPERM,"nothing beside a kiosk is");
	wm_test_windows[0].birth=9;
	wm_test_route_focus(&state,&mock,client,-EPERM,"nor another window with its id");
	wm_test_windows[0].birth=1;
	check(wm_kiosk_policy_exit(&state.kiosk)==0,"end the kiosk");
	state.modal_id=shell_id,state.modal_birth=1;
	wm_test_route_focus(&state,&mock,shell_id,0,"the system modal is given the focus");
	wm_test_route_focus(&state,&mock,client,-EBUSY,"nothing behind a system modal is");
	wm_test_desktop_calls(&state,&mock,-EBUSY,"refused under a system modal");
	wm_test_target(&state,&mock,shell_id,-EBUSY,"the modal is left alone");
	wm_test_target(&state,&mock,client,0,"a window behind a modal is served");
	state.ime_window_id=client,state.ime_window_birth=1;
	wm_test_route_focus(&state,&mock,client,0,"the input method is, over a modal");
	state.ime_window_id=0,state.ime_window_birth=0;
	wm_test_windows[1].birth=9;
	wm_test_route_focus(&state,&mock,shell_id,-EBUSY,"nor a window which took the modal's id");
	wm_test_windows[1].birth=1;
	state.modal_id=0,state.modal_birth=0;
	state.tablet_split.dragging=true;
	state.border_drag.active=true;
	if(!(state.gesture=wm_gesture_state_get(&state,true)))abort();
	state.gesture->active=true;
	check_named(wm_test_grab(&state,&mock,&shell),"the shell grabs the touchpad again");
	check_named(wm_test_shell_call(&state,&shell,wm_on_show_modal,lock)==0&&state.locked,
		"the shell's lock screen locks the manager");
	check_named(wm_mock_action_since(&mock,0,WM_TEST_TOUCHPAD,0,0),"the lock lets the grab go");
	check_named(!state.tablet_split.dragging&&!state.border_drag.active&&!state.gesture->active,
		"the lock itself ends a drag and a gesture, before any more input");
	for(size_t index=mock.count;index-->0;){
		if(wm_mock_action(&mock,index,WM_TEST_SET_LOCKED,lock,1))locked=index;
		if(wm_mock_action(&mock,index,WM_TEST_SET_VISIBLE,lock,1))shown=index;
	}
	check_named(locked<shown&&shown<capacity,"the output is locked before the lock screen shows");
	wm_test_route_focus(&state,&mock,lock,0,"the lock screen is given the focus");
	wm_test_route_focus(&state,&mock,client,-EBUSY,"nothing behind the lock screen is");
	wm_test_desktop_calls(&state,&mock,-EBUSY,"refused while the output is locked");
	wm_test_target(&state,&mock,lock,-EBUSY,"the lock screen is left alone");
	wm_test_windows[2].birth=9;
	wm_test_route_focus(&state,&mock,lock,-EBUSY,"a window which took the lock screen's id is not it");
	wm_test_windows[2].birth=2;
	state.lock_id=lock,state.lock_birth=2,state.locked=true;
	mock.count=0;
	mock.transient_action=WM_TEST_SET_VISIBLE,mock.transient_id=lock;
	mock.transient_failures=1,mock.transient_error=EIO;
	check_named(wm_test_shell_call(&state,&shell,wm_on_hide_modal,lock)<0&&state.locked&&
		!wm_mock_action_since(&mock,0,WM_TEST_SET_LOCKED,lock,0),
		"a lock screen that does not hide leaves the output locked");
	mock.count=0;
	mock.transient_action=WM_TEST_SET_LOCKED,mock.transient_failures=1;
	check_named(wm_test_shell_call(&state,&shell,wm_on_hide_modal,lock)<0&&state.locked&&
		state.lock_id==lock&&state.output_locked&&(wm_test_windows[2].flags&WINDOW_STATE_VISIBLE),
		"an output that does not unlock gets its lock screen back");
	mock.count=0;
	check_named(wm_test_shell_call(&state,&shell,wm_on_hide_modal,lock)==0&&!state.locked&&
		!state.output_locked&&mock.count&&
		wm_mock_action(&mock,mock.count-1,WM_TEST_SET_LOCKED,lock,0),
		"unlocking the output is the last step");
	/* A new manager learns of the lock from the kernel, and has no lock screen of its own. */
	wm_test_lock_birth=2;
	state.tablet_split.dragging=true;
	wm_test_output_lock_pending(&state,&mock,&shell,shell_id,client,"a new manager");
	check_named(!state.tablet_split.dragging,"a lock the manager only finds ends a drag too");
	mock.count=0;
	mock.transient_action=WM_TEST_SET_VISIBLE,mock.transient_failures=1;
	check_named(wm_test_shell_call(&state,&shell,wm_on_show_modal,lock)<0&&state.locked&&wm_test_lock_birth&&
		!wm_mock_action_since(&mock,0,WM_TEST_SET_LOCKED,lock,0),
		"a lock screen that does not come back leaves the output locked");
	wm_test_output_lock_unlock(&state,&shell,shell_id,lock,"a new manager");
	/* A new shell, or one that lost its lock screen, has a window of another birth. */
	check_named(wm_test_shell_call(&state,&shell,wm_on_show_modal,lock)==0&&wm_test_lock_birth==2,"lock again");
	wm_test_window_count=2;
	wm_test_output_lock_pending(&state,&mock,&shell,shell_id,client,"a lock screen gone");
	wm_test_window_count=3;
	wm_test_windows[2].id=lock+1,wm_test_windows[2].birth=3,wm_test_windows[2].flags=0;
	wm_test_output_lock_unlock(&state,&shell,shell_id,lock+1,"a lock screen gone");
	/* The id of a lock screen that is gone may be another window's by the time it is asked for. */
	check_named(wm_test_shell_call(&state,&shell,wm_on_show_modal,lock+1)==0&&wm_test_lock_birth==3,"lock once more");
	wm_test_windows[2].birth=4;
	mock.count=0;
	check_named(wm_test_shell_call(&state,&shell,wm_on_hide_modal,lock+1)<0&&state.locked&&state.output_locked&&
		wm_test_lock_birth==3&&!wm_mock_action_since(&mock,0,WM_TEST_SET_LOCKED,lock+1,0),
		"a window with the lock screen's old id does not unlock");
	wm_test_output_lock_pending(&state,&mock,&shell,shell_id,client,"an id used again");
	wm_test_output_lock_unlock(&state,&shell,shell_id,lock+1,"an id used again");
	check_named(wm_test_shell_call(&state,&shell,wm_on_show_modal,lock+1)==0,"lock for the last time");
	wm_test_windows[2].birth=5;
	state.manager_generation=6;
	state.running=true;
	window_fake_events(mock.output,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_MANAGER_REMOVED,.window_id=lock+1,.manager.generation=7,
	},1);
	check_named(wm_state_step(&state,0)==0&&!state.lock_id&&state.locked&&wm_test_lock_birth==4,
		"the lock screen's removal is noticed behind another window of its id");
	wm_test_output_lock_unlock(&state,&shell,shell_id,lock+1,"a removal");
	wm_test_output_lock_halfway(&state,&mock,&shell,shell_id,client,lock+1);
	wm_test_output_lock_focus(&state,&shell,shell_id,client,lock+1);
	wm_test_output_lock_leaves(&state,&mock,&shell,client,lock+1);
	wm_test_launch_card(&state,&mock,&shell,client);
	wm_test_window_fixture=false;
	wm_configuration_test_clear(&state);
	(void)ipcbus_destroy(state.bus);
	if(state.trust.shell_fd>=0)close(state.trust.shell_fd);
	if(state.trust.supervisor_fd>=0)close(state.trust.supervisor_fd);
}

/* A reserved title is anyone's to set: it alone buys no system window treatment. */
static void test_system_chrome(void){
	static const char*const system[]={
		"System request","Notifications","Lock Screen","Apps Launcher","Quick Settings","Session","Boot Menu",
	};
	static const char*const own[]={"Window Frame",WM_RESIZE_PREVIEW_TITLE,"Pointer Cursor"};
	gui_window_manager_window window={.id=1,.birth=1,.owner_uid=1000,.owner_pid=getpid()+1};
	for(size_t index=0;index<sizeof(system)/sizeof(*system);index++){
		snprintf(window.title,sizeof(window.title),"%s",system[index]);
		window.owner_uid=1000,window.role=WINDOW_ROLE_NONE;
		check_named(!wm_is_shell_chrome(&window)&&!wm_is_global_chrome(&window),
			"an app's system title makes no chrome");
		window.role=WINDOW_ROLE_SHELL;
		check_named(wm_is_shell_chrome(&window)&&wm_is_global_chrome(&window),"the shell's system window is chrome");
		window.owner_uid=0,window.role=WINDOW_ROLE_NONE;
		check_named(wm_is_shell_chrome(&window)&&wm_is_global_chrome(&window),"root's system window is chrome");
	}
	for(size_t index=0;index<sizeof(own)/sizeof(*own);index++){
		snprintf(window.title,sizeof(window.title),"%s",own[index]);
		window.owner_uid=1000,window.owner_pid=getpid()+1;
		check_named(!wm_is_shell_chrome(&window),"an app's copy of a manager window title is not chrome");
		window.owner_uid=951,window.owner_pid=getpid();
		check_named(wm_is_shell_chrome(&window),"the manager's own window is chrome");
	}
	/* A kiosk target the manager cannot protect is reported, not fatal. */
	static wm_state state;
	static wm_action_mock mock;
	wm_mock_state_init(&state,&mock);
	state.bus=-1;
	state.kiosk.active=true;
	state.kiosk.window_id=11;
	state.kiosk.window_birth=1;
	wm_test_window_fixture=true;
	wm_test_window_count=1;
	wm_test_windows[0]=(gui_window_manager_window){
		.id=11,.birth=1,.flags=WINDOW_STATE_VISIBLE|WINDOW_STATE_MANAGER,
	};
	check_named(!wm_kiosk_enforce(&state),"a protected kiosk target does not end the manager");
	wm_test_window_fixture=false;
}

static void test_authorize_touchpad_duplicate_fd(void){
	pid_t tgid=getpid()>1?getpid():2;
	static wm_state state={0};
	ipcbus_message message={
		.uid=0,.bus=42,.tgid=tgid,.role=AUX_ROLE_SERVICE,
	};
	ipcbus_writer writer;
	int32_t fd_value[1];
	ipcbus_fdset fdset={.fds=fd_value,.count=1};
	ipcbus_view value;
	const void*data;
	size_t length;
	int first=-1,second=-1,result;

	state.trust.supervisor_fd=state.trust.shell_fd=state.trust.touchpad_fd=-1;
	state.trust.supervisor_tgid=tgid;
	state.trust.supervisor_bus=message.bus;
	state.trust.supervisor_fd=pidfd_open(getpid(),0);
	first=pidfd_open(getpid(),0);
	check_named(state.trust.supervisor_fd>=0&&first>=0,
		"open pidfds for duplicate touchpad authorization");
	if(state.trust.supervisor_fd<0||first<0)goto out;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	wm_test_put_int(&writer,"tgid",tgid);
	ipcbus_write_key(&writer,"process");
	ipcbus_write_fd(&writer,first);
	ipcbus_write_map_end(&writer);
	fd_value[0]=first;
	fdset.taken=0;
	check_named(ipcbus_writer_finish(&writer,&data,&length)==0,
		"encode the first touchpad authorization message");
	value=message.value=ipcbus_view_root(data,length,&fdset);
	check_named(value.at&&ipcbus_view_type(value)==IPCBUS_TYPE_MAP&&
		ipcbus_view_count(value)==2&&
		ipcbus_view_fd(ipcbus_view_get(value,"process"))==first,
		"the first touchpad authorization message carries its pidfd");
	result=wm_on_authorize_touchpad(0,NULL,&message,&state);
	check_named(result==0,"the supervisor accepts the first touchpad authorization message");
	ipcbus_writer_fini(&writer);
	if(state.trust.touchpad_fd!=first)goto out;
	second=fcntl(first,F_DUPFD_CLOEXEC,3);
	check_named(second>=0,"duplicate the message-owned pidfd for an idempotent grant");
	if(second<0)goto out;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	wm_test_put_int(&writer,"tgid",tgid);
	ipcbus_write_key(&writer,"process");
	ipcbus_write_fd(&writer,second);
	ipcbus_write_map_end(&writer);
	fd_value[0]=second;
	fdset.taken=0;
	check_named(ipcbus_writer_finish(&writer,&data,&length)==0,
		"encode the duplicate touchpad authorization message");
	value=message.value=ipcbus_view_root(data,length,&fdset);
	result=wm_on_authorize_touchpad(0,NULL,&message,&state);
	check_named(result==0&&fcntl(second,F_GETFD)>=0,
		"a duplicate authorization leaves the message-owned pidfd for ipcbus");
	ipcbus_writer_fini(&writer);
out:
	if(second>=0)close(second);
	if(state.trust.touchpad_fd==first)first=-1;
	wm_trust_fini(&state);
	if(first>=0)close(first);
}

static void test_handheld_kiosk_input_policy(void)
{
	static wm_state state;

	static wm_action_mock mock;
	wm_frame frame = { .client_id = 18, .client_birth = 2, .alive = true, .visible = true };
	wm_frame *frames[] = { &frame };
	ipcbus_message message = { .tgid = getpid(), .role = AUX_ROLE_SERVICE,
		.role_unit = "desktop-session" };
	ipcbus_writer writer;
	ipcbus_writer touch_writer;
	const void *data;
	const void *touch_data;
	size_t length;
	size_t touch_length;
	uint64_t navigation_revision;
	struct window_event touch = gesture_event(WINDOW_EVENT_TOUCH_DOWN,
		100, 400, 590, 1, WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	struct window_event key = {
		.type = WINDOW_EVENT_KEYBOARD_KEY,
		.flags = WINDOW_EVENT_GLOBAL | WINDOW_EVENT_HAS_TARGET,
		.window_id = 18,
		.input = { .input_code = KEY_Q, .input_value = 1 },
	};

	wm_mock_state_init(&state, &mock);
	shell_prefs_init(&state.prefs);
	wm_test_window_fixture = true;
	wm_test_window_count = 2;
	wm_test_focused_id = frame.client_id;
	state.shell_window_id = 7;
	wm_test_windows[0] = (gui_window_manager_window) {
		.id = state.shell_window_id, .owner_pid = getpid(), .birth = 1,
		.flags = WINDOW_STATE_VISIBLE, .role = WINDOW_ROLE_SHELL,
		.title = "Desktop Shell",
		.width = 800, .height = 600, .format = WINDOW_FORMAT_BGRA8888,
	};
	wm_test_windows[1] = (gui_window_manager_window) {
		.id = frame.client_id, .birth = frame.client_birth, .flags = WINDOW_STATE_VISIBLE,
		.width = 800, .height = 600, .format = WINDOW_FORMAT_BGRA8888,
	};
	state.frames = frames;
	state.frame_count = 1;
	state.output_width = 800;
	state.output_height = 600;
	state.mobile_layout = true;
	state.prefs.nav = SHELL_PREFS_NAV_GESTURES;
	state.prefs.dpi = 160;
	state.prefs.gesture_edge_width_dp = 24;
	state.meta_pressed = true;
	state.trust.supervisor_tgid=getpid();
	state.trust.supervisor_fd=pidfd_open(getpid(),0);
	state.trust.touchpad_tgid=getpid();
	state.trust.touchpad_bus=42;
	state.trust.touchpad_fd=pidfd_open(getpid(),0);
	message.uid=0;
	message.bus=42;
	touch.flags = WINDOW_EVENT_GLOBAL | WINDOW_EVENT_HAS_TARGET;
	touch.window_id = frame.client_id;

	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	wm_test_put_int(&writer, "id", frame.client_id);
	wm_test_put_int(&writer, "sourceKind", WINDOW_INPUT_SOURCE_GAMEPAD);
	wm_test_put_int(&writer, "sourceBustype", 3);
	wm_test_put_int(&writer, "sourceVendor", 1);
	wm_test_put_int(&writer, "sourceProduct", 1);
	wm_test_put_int(&writer, "sourceVersion", 1);
	wm_test_put_int(&writer, "inputType", EV_KEY);
	wm_test_put_int(&writer, "inputCode", BTN_SOUTH);
	wm_test_put_int(&writer, "inputValue", 1);
	wm_test_put_int(&writer, "timestampMs", 100);
	wm_test_put_int(&writer, "sequence", 1);
	ipcbus_write_map_end(&writer);
	if (ipcbus_writer_finish(&writer, &data, &length) < 0) {
		check(false, "build the handheld input request");
		goto out;
	}
	message.value = ipcbus_view_root(data, length, NULL);
	setenv(WM_INPUT_CALLERS_ENV,"desktop-session",1);
	message.role = AUX_ROLE_NONE;
	message.uid = WINDOW_SESSION_APP_UID;
	check(wm_on_send_input(0, NULL, &message, &state) == -EACCES && !mock.count,
	      "a session app cannot send raw input even when the PID matches");
	message.uid = 0;
	message.role = AUX_ROLE_SERVICE;
	check(wm_on_send_input(0, NULL, &message, &state) == 0 &&
	      wm_mock_action(&mock, 0, WM_TEST_INJECT_INPUT, frame.client_id, 0),
	      "the authenticated shell submits raw input to the focused app");
	wm_test_windows[0].owner_pid=getpid()+2;
	mock.count=0;
	check(wm_on_send_input(0,NULL,&message,&state)==0&&
		wm_mock_action(&mock,0,WM_TEST_INJECT_INPUT,frame.client_id,0),
		"root SendInput keeps working without owning the Desktop Shell");
	mock.count=0;
	for(unsigned role=AUX_ROLE_NONE;role<=AUX_ROLE_ACCESSIBILITY;role++){
		message.uid=ADB_SHELL_UID;
		message.role=role;
		check(wm_on_send_input(0,NULL,&message,&state)==-EACCES&&!mock.count,
			"the ADB shell uid cannot SendInput under any role");
	}
	message.uid=0;
	message.role=AUX_ROLE_ACCESSIBILITY;
	check(wm_on_send_input(0,NULL,&message,&state)==-EACCES&&!mock.count,
		"an accessibility service cannot SendInput");
	message.role=AUX_ROLE_NONE;
	check(wm_on_send_input(0,NULL,&message,&state)==-EACCES&&!mock.count,
		"a root without a role cannot SendInput");
	message.role=AUX_ROLE_ADMIN;
	message.caps=~UINT64_C(0);
	check(wm_on_send_input(0,NULL,&message,&state)==0&&
		wm_mock_action(&mock,0,WM_TEST_INJECT_INPUT,frame.client_id,0),
		"a full-root administrator can SendInput");
	mock.count=0;
	message.role=AUX_ROLE_SERVICE;
	ipcbus_writer_init(&touch_writer, NULL, 0);
	ipcbus_write_map_begin(&touch_writer);
	wm_test_put_int(&touch_writer, "id", WINDOW_UAPI_ID_AUTO);
	wm_test_put_int(&touch_writer, "sourceKind", WINDOW_INPUT_SOURCE_TOUCHPAD);
	wm_test_put_int(&touch_writer, "sourceBustype", 3);
	wm_test_put_int(&touch_writer, "sourceVendor", 1);
	wm_test_put_int(&touch_writer, "sourceProduct", 1);
	wm_test_put_int(&touch_writer, "sourceVersion", 1);
	wm_test_put_int(&touch_writer, "inputType", EV_REL);
	wm_test_put_int(&touch_writer, "inputCode", REL_X);
	wm_test_put_int(&touch_writer, "inputValue", 3);
	wm_test_put_int(&touch_writer, "timestampMs", 101);
	wm_test_put_int(&touch_writer, "sequence", 2);
	ipcbus_write_map_end(&touch_writer);
	check_named(ipcbus_writer_finish(&touch_writer, &touch_data, &touch_length)==0,
		"build the cross-output touchpad request");
	message.value=ipcbus_view_root(touch_data,touch_length,NULL);
	message.tgid=getpid()+1;
	mock.count=0;
	check_named(wm_on_send_input(0,NULL,&message,&state)==-EACCES&&!mock.count,
		"a root service without shell or supervisor authority cannot inject touchpad input");
	message.tgid=getpid();
	check_named(wm_on_send_input(0,NULL,&message,&state)==0&&
		wm_mock_action(&mock,0,WM_TEST_INJECT_INPUT,frame.client_id,0),
		"the authorized shell routes touchpad input to the focused target");
	mock.count = 0;
	check(wm_gesture_apply_config(&state) == 0 && state.gesture &&
	      wm_handle_global_input(&state, &touch) == 0 && !state.gesture->active,
	      "raw touch outside kiosk does not start a second gesture route");
	wm_gesture_abort(&state);
	check(wm_handle_global_input(&state, &key) == 0 &&
	      wm_mock_action(&mock, 0, WM_TEST_CLOSE, frame.client_id, 0),
	      "the global window shortcut closes the target outside kiosk");
	key.input.input_code = KEY_MENU;
	navigation_revision = state.navigation_revision;
	check(wm_handle_global_input(&state, &key) == 0 &&
	      state.navigation_revision != navigation_revision &&
	      state.navigation_action == WM_NAV_ACTION_HOME,
	      "the global launcher shortcut requests the launcher outside kiosk");
	navigation_revision = state.navigation_revision;
	mock.count = 0;

	check(wm_kiosk_policy_enter(&state.kiosk, 17, 1) == 0, "enter kiosk on another task");
	check(wm_on_send_input(0, NULL, &message, &state) == -EPERM && !mock.count,
	      "kiosk rejects authenticated shell input to a stale non-kiosk focus");
	mock.count = 0;
	check(wm_handle_global_input(&state, &touch) == 0 &&
	      state.gesture && !state.gesture->active,
	      "kiosk drops the global touch that would start a gesture");
	check(wm_handle_global_input(&state, &key) == 0 &&
	      state.navigation_revision == navigation_revision,
	      "kiosk drops the global launcher shortcut");
	key.input.input_code = KEY_Q;
	check(wm_handle_global_input(&state, &key) == 0 && !mock.count,
	      "kiosk drops the global window shortcut without closing the target");
out:
	ipcbus_writer_fini(&writer);
	ipcbus_writer_fini(&touch_writer);
	free(state.gesture);
	free(state.gesture_extra);
	if(state.trust.touchpad_fd>=0)close(state.trust.touchpad_fd);
	if(state.trust.supervisor_fd>=0)close(state.trust.supervisor_fd);
	state.gesture = NULL;
	state.gesture_extra = NULL;
	wm_test_window_fixture = false;
}

static void test_handheld_pause_groups(void){
	pid_t child,shell,foreign;
	pid_t group=0;
	int status;
	child=fork();
	if(child==0){
		if(setpgid(0,0)<0)_exit(111);
		for(;;)pause();
	}
	shell=fork();
	if(shell==0){
		if(setpgid(0,0)<0)_exit(112);
		for(;;)pause();
	}
	foreign=fork();
	if(foreign==0){
		if(setsid()<0)_exit(113);
		for(;;)pause();
	}
	check(child>0&&shell>0&&foreign>0,
		"pause group fixture starts same-session and foreign-session processes");
	if(child<=0||shell<=0||foreign<=0){
		if(child>0){(void)kill(child,SIGTERM);(void)waitpid(child,NULL,0);}
		if(shell>0){(void)kill(shell,SIGTERM);(void)waitpid(shell,NULL,0);}
		if(foreign>0){(void)kill(foreign,SIGTERM);(void)waitpid(foreign,NULL,0);}
		return;
	}
	(void)usleep(10000);
	check(wm_handheld_pause_group_for(child,shell,&group)==0&&group==child,
		"pause leases capture the complete application process group");
	errno=0;
	check(wm_handheld_pause_group_for(shell,shell,&group)<0&&errno==EPERM,
		"a process group shared with the shell is rejected");
	errno=0;
	check(wm_handheld_pause_group_for(foreign,shell,&group)<0&&errno==EPERM,
		"a process group from another session is rejected");
	(void)kill(child,SIGTERM);
	(void)kill(shell,SIGTERM);
	(void)kill(foreign,SIGTERM);
	check(waitpid(child,&status,0)==child&&WIFSIGNALED(status),
		"pause application fixture is reaped after the group identity checks");
	check(waitpid(shell,&status,0)==shell&&WIFSIGNALED(status),
		"pause shell fixture is reaped after the group identity checks");
	check(waitpid(foreign,&status,0)==foreign&&WIFSIGNALED(status),
		"foreign-session fixture is reaped after the group identity checks");
}

static void test_handheld_pause_intents(void){
	uint32_t next=UINT32_MAX;
	check(wm_handheld_pause_intent_next(0,false,&next)==0&&next==1,
		"pause journals intent before sending SIGSTOP");
	check(wm_handheld_pause_intent_next(1,true,&next)==0&&next==2,
		"pause journal commits after SIGSTOP succeeds");
	check(wm_handheld_pause_intent_next(2,false,&next)==0&&next==3,
		"resume journals intent before sending SIGCONT");
	check(wm_handheld_pause_intent_next(3,true,&next)==0&&!next,
		"resume journal clears only after SIGCONT succeeds");
	check(!wm_handheld_pause_recovery_keep(2,false,true)&&
		wm_handheld_pause_recovery_keep(
			2,true,true)&&
		!wm_handheld_pause_recovery_keep(2,true,false)&&
		!wm_handheld_pause_recovery_keep(3,true,true),
		"recovery keeps only an acknowledged live pause and resumes pending ownership");
}

static bool test_process_stopped(pid_t pid){
	char path[64],buffer[256],*paren;
	int fd,length;
	if(pid<=0)return false;
	if(snprintf(path,sizeof(path),"/proc/%d/stat",(int)pid)<0)return false;
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return false;
	length=(int)read(fd,buffer,sizeof(buffer)-1U);
	(void)close(fd);
	if(length<=0)return false;
	buffer[length]=0;
	paren=strrchr(buffer,')');
	return paren&&paren[1]==' '&&(paren[2]=='T'||paren[2]=='t');
}

static bool test_process_starttime(pid_t pid,uint64_t*starttime){
	static char buffer[2048];
	char path[64],*at,*end;
	int fd,length;
	if(pid<=0||!starttime)return false;
	if(snprintf(path,sizeof(path),"/proc/%d/stat",(int)pid)<0)return false;
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return false;
	length=(int)read(fd,buffer,sizeof(buffer)-1U);
	(void)close(fd);
	if(length<=0)return false;
	buffer[length]=0;
	if(!(at=strrchr(buffer,')')))return false;
	at++;
	for(unsigned field=3;field<22;field++){
		while(*at==' ')at++;
		if(!*at||!(at=strchr(at,' ')))return false;
		at++;
	}
	while(*at==' ')at++;
	*starttime=strtoull(at,&end,10);
	return end!=at&&(!*end||*end==' '||*end=='\n');
}

static void test_handheld_pause_production_recovery(void){
	struct wm_handheld_pause_store store={
		.magic=WM_HANDHELD_PAUSE_STORE_MAGIC,
		.version=WM_HANDHELD_PAUSE_STORE_VERSION,
		.output=0,.count=2,
	};
	static wm_state state;
	char path[96];
	pid_t resume_child,stop_child,shell;
	bool resume_blocked=false,stop_blocked=false;
	memset(&state,0,sizeof(state));
	state.output=0;state.shell_window_id=99;state.shell_window_birth=1;
	if(mkdir(WM_HANDHELD_PAUSE_STORE_DIR,0755)<0&&errno!=EEXIST){
		check(false,"production recovery test creates its lease directory");
		return;
	}
	shell=fork();
	if(shell==0)for(;;)pause();
	if(shell<=0||setpgid(shell,shell)<0){
		check(false,"production recovery fixture starts a same-session shell group");
		if(shell>0){(void)kill(shell,SIGKILL);(void)waitpid(shell,NULL,0);}
		return;
	}
	state.shell_owner_pid=(int32_t)shell;
	resume_child=fork();
	if(resume_child==0){
		if(setsid()<0)_exit(111);
		for(;;)pause();
	}
	stop_child=fork();
	if(stop_child==0){
		if(setsid()<0)_exit(112);
		for(;;)pause();
	}
	if(resume_child<=0||stop_child<=0){
		check(false,"production recovery fixture starts foreign-session groups");
		(void)kill(shell,SIGKILL);(void)waitpid(shell,NULL,0);
		if(resume_child>0){(void)kill(resume_child,SIGKILL);(void)waitpid(resume_child,NULL,0);}
		if(stop_child>0){(void)kill(stop_child,SIGKILL);(void)waitpid(stop_child,NULL,0);}
		return;
	}
	(void)usleep(10000);
	store.entries[0]=(struct wm_handheld_pause){
		.window_id=7,.birth=1,.owner_pid=resume_child,.process_group=resume_child,
		.intent=WM_HANDHELD_PAUSE_INTENT_PAUSED,.generation=2,
		.acknowledged=false,.shell_id=99,.shell_birth=1,
		.shell_owner_pid=(int32_t)shell,
	};
	store.entries[1]=(struct wm_handheld_pause){
		.window_id=8,.birth=2,.owner_pid=stop_child,.process_group=stop_child,
		.intent=WM_HANDHELD_PAUSE_INTENT_PAUSED,.generation=3,
		.acknowledged=true,.shell_id=99,.shell_birth=1,
		.shell_owner_pid=(int32_t)shell,
	};
	if(!test_process_starttime(resume_child,&store.entries[0].owner_starttime)||
		!test_process_starttime(stop_child,&store.entries[1].owner_starttime)||
		kill(-resume_child,SIGSTOP)<0){
		check(false,"production recovery fixture journals two foreign process groups");
		(void)kill(shell,SIGKILL);(void)waitpid(shell,NULL,0);
		(void)kill(resume_child,SIGKILL);(void)kill(stop_child,SIGKILL);
		(void)waitpid(resume_child,NULL,0);(void)waitpid(stop_child,NULL,0);
		return;
	}
	(void)snprintf(path,sizeof(path),WM_HANDHELD_PAUSE_STORE_PATH,state.output);
	if(user_atomic_write(path,&store,offsetof(struct wm_handheld_pause_store,entries)+
		store.count*sizeof(store.entries[0]))<0){
		check(false,"production recovery fixture writes its pause lease journal");
		(void)kill(shell,SIGKILL);(void)waitpid(shell,NULL,0);
		(void)kill(resume_child,SIGKILL);(void)kill(stop_child,SIGKILL);
		(void)waitpid(resume_child,NULL,0);(void)waitpid(stop_child,NULL,0);return;
	}
	wm_handheld_pause_recover(&state);
	(void)usleep(10000);
	resume_blocked=test_process_stopped(resume_child);
	stop_blocked=!test_process_stopped(stop_child);
	check(resume_blocked&&stop_blocked&&!state.handheld_pause_count,
		"production recovery never resumes or stops a foreign-session group");
	(void)kill(shell,SIGKILL);
	(void)kill(resume_child,SIGKILL);(void)kill(stop_child,SIGKILL);
	(void)waitpid(shell,NULL,0);
	(void)waitpid(resume_child,NULL,0);(void)waitpid(stop_child,NULL,0);
	(void)unlink(path);
}

/* A delegated resume esysmgr never confirms; the wait bounds a reconcile that spins. */
static void test_handheld_pause_reconcile_unconfirmed(void){
	static wm_state state;
	int status=0;
	pid_t child=fork();
	if(child==0){
		memset(&state,0,sizeof(state));
		state.trust.delegated=true;
		for(size_t i=0;i<2;i++)state.handheld_pauses[state.handheld_pause_count++]=
			(struct wm_handheld_pause){
				.window_id=(uint32_t)(7U+i),.birth=1,.owner_pid=getpid(),
			};
		wm_handheld_pause_reconcile(&state,NULL,0);
		bool kept=state.handheld_pause_count==2&&
			state.handheld_pauses[0].intent==WM_HANDHELD_PAUSE_INTENT_RESUME_PENDING&&
			state.handheld_pauses[1].intent==WM_HANDHELD_PAUSE_INTENT_RESUME_PENDING;
		for(size_t i=0;i<2;i++)state.handheld_pauses[i].intent=WM_HANDHELD_PAUSE_INTENT_PAUSED;
		wm_handheld_pause_release_all(&state);
		/* A failed resume does not leave the leases after it untried. */
		_exit(kept&&state.handheld_pause_count==2&&
			state.handheld_pauses[0].intent==WM_HANDHELD_PAUSE_INTENT_RESUME_PENDING&&
			state.handheld_pauses[1].intent==WM_HANDHELD_PAUSE_INTENT_RESUME_PENDING?0:1);
	}
	struct pollfd done={.fd=child>0?pidfd_open(child,0):-1,.events=POLLIN};
	if(child>0&&(done.fd<0||poll(&done,1,3000)!=1))(void)kill(child,SIGKILL);
	if(done.fd>=0)close(done.fd);
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"an unconfirmed resume keeps its lease and ends the reconcile");
}

static void test_replayed_touch_activity(void){
	static wm_state state={0};
	struct window_event event={
		.type=WINDOW_EVENT_TOUCH_DOWN,
		.flags=WINDOW_EVENT_GLOBAL|WINDOW_EVENT_GESTURE_REPLAY,
		.window_id=WINDOW_UAPI_ID_AUTO,
		.input={.timestamp_ms=77,.global_x=400,.global_y=400,
			.source_kind=WINDOW_INPUT_SOURCE_TOUCHSCREEN},
	};
	wm_state_note_activity(&state,&event);
	check(!state.last_activity_ms,
		"a replayed post-pass touch cannot advance manager activity");
}

static void test_window_reference_lifetime(void){
	static wm_state state={
		.ime_target=7,.ime_target_birth=10,.ime_last_target=7,.ime_last_birth=10,
		.ime_visible=true,
		.fullscreen_refs={{7,10}},.fullscreen_count=1,
		.transients={{.child={8,20},.parent={7,10},.modal=true}},.transient_count=1,
	};
	wm_state_forget_window(&state,(wm_window_ref){7,11});
	check(state.fullscreen_count==1&&state.transient_count==1&&state.ime_target==7,
		"a replacement birth cannot clear the live old reference");
	wm_state_forget_window(&state,(wm_window_ref){7,10});
	check(!state.fullscreen_count&&!state.transient_count&&!state.ime_target&&
		!state.ime_last_target,
		"destroy, bus close and owner death cleanup clears every captured window reference");
}

extern int wm_test_scene_ipc(unsigned output);
extern int wm_test_scene_shell(unsigned output);
extern int wm_test_scene_first_frame(unsigned output);
extern int wm_test_scene_frames(unsigned output);

static void test_scene_owner(void){
	gui_window_manager_window surface={.owner_uid=991,.owner_tgid=25,.owner_bus=7,.birth=13};
	ipcbus_message caller={.uid=991,.tgid=25,.bus=7};
	check(wm_owner_matches(&caller,&surface),"the live surface accepts its kernel owner");
	caller.bus++;
	check(!wm_owner_matches(&caller,&surface),"a replacement bus does not inherit authority");
	caller.bus--;
	caller.tgid++;
	check(!wm_owner_matches(&caller,&surface),"an app with the same uid cannot act for another process");
	caller.tgid--;
	caller.uid++;
	check(!wm_owner_matches(&caller,&surface),"changing effective uid forfeits authority");
	caller.uid--;
	surface.birth=0;
	check(!wm_owner_matches(&caller,&surface),"a client without a live surface cannot authorize an action");
}

static void test_pidfd_liveness(void){
	pid_t child;
	int live,dead=-1,status;
	live=pidfd_open(getpid(),0);
	check(live>=0&&wm_pidfd_alive(live),
		"a live supervisor pidfd passes the liveness check");
	if(live>=0)close(live);
	child=fork();
	if(child==0)_exit(0);
	check(child>0,"the dead supervisor pidfd fixture forks");
	if(child<=0)return;
	dead=pidfd_open(child,0);
	check(dead>=0&&waitpid(child,&status,0)==child&&WIFEXITED(status),
		"the dead supervisor pidfd fixture exits cleanly");
	check(dead>=0&&!wm_pidfd_alive(dead),
		"a dead supervisor pidfd is rejected after POLLHUP/POLLERR");
	if(dead>=0)close(dead);
}

static void test_kernel_owned_gesture_route(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_frame frame={.client_id=11,.visible=true,.alive=true};
	wm_frame*frames[]={&frame};
	struct window_event event;
	wm_test_window_fixture=true;
	wm_test_window_count=1;
	wm_test_focused_id=11;
	wm_test_capabilities[0]=0;
	wm_test_exclusion_count=0;
	wm_test_windows[0]=(gui_window_manager_window){
		.id=11,.desktop_id=0,.width=1080,.height=2400,
		.flags=WINDOW_STATE_VISIBLE,
	};
	wm_mock_state_init(&state,&mock);
	shell_prefs_init(&state.prefs);
	state.mobile_layout=true;
	state.output_width=1080;
	state.output_height=2400;
	state.prefs.nav=SHELL_PREFS_NAV_GESTURES;
	state.frames=frames;
	state.frame_count=1;
	check(wm_gesture_apply_config(&state)==0&&state.gesture&&state.gesture->active==false,
		"manager raw-touch regression initializes the production recognizer");
	event=gesture_event(WINDOW_EVENT_TOUCH_DOWN,1,540,2390,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	event.flags=WINDOW_EVENT_GLOBAL;
	event.window_id=11;
	check(wm_handle_global_input(&state,&event)==0&&!state.navigation_action&&
		!state.gesture->active,
		"manager raw touch does not start a second system gesture route");
	event=gesture_event(WINDOW_EVENT_TOUCH_MOTION,2,540,2250,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	event.flags=WINDOW_EVENT_GLOBAL;
	event.window_id=11;
	check(wm_handle_global_input(&state,&event)==0&&!state.navigation_action&&
		!state.gesture->active,
		"manager raw motion cannot navigate after the kernel gate owns the stream");
	event=gesture_event(WINDOW_EVENT_TOUCH_UP,3,540,2250,1,
		WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	event.flags=WINDOW_EVENT_GLOBAL;
	event.window_id=11;
	check(wm_handle_global_input(&state,&event)==0&&
		state.navigation_action==WM_NAV_ACTION_NONE&&!state.gesture->active,
		"manager raw touch release leaves the recognizer idle");
	wm_test_window_fixture=false;
}

static unsigned int wm_test_back_action_count(
	const wm_action_mock*mock,uint64_t gesture,uint32_t action
){
	unsigned int count=0;

	for(size_t index=0;index<mock->back_count;index++)
		if(mock->backs[index].gesture==gesture&&
			mock->backs[index].action==action)count++;
	return count;
}

static void test_claimed_back_progress_survives_resolve(void){
	static wm_state state;
	static wm_action_mock mock;
	wm_test_window_fixture=true;
	wm_test_window_count=1;
	wm_test_focused_id=11;
	wm_test_exclusion_count=0;
	wm_test_windows[0]=(gui_window_manager_window){
		.id=11,.desktop_id=0,.width=1080,.height=2400,
		.flags=WINDOW_STATE_VISIBLE,.navigation_back_handler=true,
	};
	struct window_event event={
		.type=WINDOW_EVENT_GESTURE,.flags=WINDOW_EVENT_GLOBAL,
		.window_id=11,
		.gesture={.gesture=1,.revision=1,.kind=0,.contact_type=WINDOW_GESTURE_CONTACT_DOWN,
			.global_x=3,.global_y=1200,.slot=1,.timestamp_ms=1},
	};
	wm_mock_state_init(&state,&mock);
	state.manager.manager_claimed=true;
	state.mobile_layout=true;
	state.output_width=1080,state.output_height=2400;
	state.prefs.nav=SHELL_PREFS_NAV_GESTURES;
	state.prefs.dpi=160,state.prefs.gesture_edge_width_dp=24;
	state.prefs.gesture_sensitivity=1;
	check(wm_gesture_apply_config(&state)==0,
		"claimed Back resolve test initializes the recognizer");
	check(wm_handle_gesture_notice(&state,&event)==0,
		"the first edge contact enters the claimed Back stream");
	event.gesture.revision=state.gesture->revision;
	event.gesture.kind=1;
	event.gesture.contact_type=WINDOW_GESTURE_CONTACT_MOTION;
	event.gesture.global_x=80,event.gesture.timestamp_ms=2;
	check(wm_handle_gesture_notice(&state,&event)==0&&mock.resolve_calls==1,
		"the first Back progress claims the stream once");
	event.gesture.global_x=100,event.gesture.timestamp_ms=3;
	check(wm_handle_gesture_notice(&state,&event)==0&&mock.resolve_calls==2,
		"an already claimed gesture stream does not end the window manager");
	event.gesture.kind=2;
	event.gesture.contact_type=WINDOW_GESTURE_CONTACT_UP;
	event.gesture.timestamp_ms=4;
	check(wm_handle_gesture_notice(&state,&event)==0&&mock.resolve_calls==3&&
		wm_test_back_action_count(&mock,1,
			WINDOW_GESTURE_ACTION_BACK_COMMIT)==1,
		"a final UP with a stale kernel claim still commits Back once");
	event.gesture.action=WINDOW_GESTURE_ACTION_COMPLETE;
	event.gesture.consumed=true;
	check(wm_handle_gesture_notice(&state,&event)==0,
		"a completed Back token returns to the idle gesture state");
	check(wm_test_back_action_count(&mock,1,
		WINDOW_GESTURE_ACTION_BACK_CANCEL)==0,
		"a completed Back is not canceled again");
	wm_test_resolve_estale_end=false;
	event.gesture.action=WINDOW_GESTURE_ACTION_NONE;
	event.gesture.gesture=2;
	event.gesture.kind=0;
	event.gesture.contact_type=WINDOW_GESTURE_CONTACT_DOWN;
	event.gesture.global_x=3;
	event.gesture.timestamp_ms=10;
	check(wm_handle_gesture_notice(&state,&event)==0,
		"a second edge contact can start after a completed Back");
	event.gesture.kind=1;
	event.gesture.contact_type=WINDOW_GESTURE_CONTACT_MOTION;
	event.gesture.global_x=60;
	event.gesture.timestamp_ms=11;
	check(wm_handle_gesture_notice(&state,&event)==0,
		"a below-threshold Back motion remains cancellable");
	event.gesture.kind=2;
	event.gesture.contact_type=WINDOW_GESTURE_CONTACT_UP;
	event.gesture.timestamp_ms=12;
	check(wm_handle_gesture_notice(&state,&event)==0&&
		wm_test_back_action_count(&mock,2,
			WINDOW_GESTURE_ACTION_BACK_CANCEL)==1,
		"an uncommitted Back sends exactly one BACK_CANCEL to the app");
	event.gesture.kind=0;
	event.gesture.contact_type=WINDOW_GESTURE_CONTACT_DOWN;
	event.gesture.global_x=3;
	event.gesture.timestamp_ms=20;
	check(wm_handle_gesture_notice(&state,&event)==0,
		"a legal manager race cancels Back without exiting the window manager");
	wm_test_window_fixture=false;
}

static void test_safe_area_geometry(void){
	static wm_state state={0};
	gui_window_manager_window window={
		.id=11,.width=480,.height=800,.title="Application",
	};
	wm_frame_geometry geometry;
	state.output_width=480;
	state.output_height=800;
	state.mobile_layout=true;
	state.status_h=40;
	state.nav_h=56;
	state.status_chrome_h=32;
	state.nav_chrome_h=48;
	state.safe_left=10;
	state.safe_top=30;
	state.safe_right=12;
	state.safe_bottom=8;
	check(wm_safe_area_window_geometry(&state,&window,false,&geometry)==0&&
		geometry.x==10&&geometry.y==40&&geometry.width==458&&geometry.height==704,
		"a normal window keeps its chrome and all four cutout insets");
	check(wm_safe_area_window_geometry(&state,&window,true,&geometry)==0&&
		geometry.x==10&&geometry.y==30&&geometry.width==458&&geometry.height==762,
		"a fullscreen window keeps only the cutout insets");
	state.cutout_extend_ids[state.cutout_extend_count++]=window.id;
	check(wm_safe_area_window_geometry(&state,&window,false,&geometry)==0&&
		geometry.x==0&&geometry.y==32&&geometry.width==480&&geometry.height==720,
		"an extending normal window ignores the cutout but not the shell chrome");
	check(wm_safe_area_window_geometry(&state,&window,true,&geometry)==0&&
		geometry.x==0&&geometry.y==0&&geometry.width==480&&geometry.height==800,
		"an extending fullscreen window covers the output");
	state.safe_left=state.safe_right=state.safe_top=state.safe_bottom=0;
	state.mobile_layout=false;
	check(wm_safe_area_window_geometry(&state,&window,false,&geometry)==1,
		"desktop windows keep their own placement when no fullscreen policy asks");
	state.form_factor=GUI_FORM_FACTOR_TABLET;
	state.output_width=1200;
	state.output_height=800;
	state.safe_left=24;
	state.safe_right=32;
	state.status_h=state.nav_h=0;
	check(wm_frame_workspace_geometry(&state,&geometry)==0&&
		geometry.x==24&&geometry.width==1144,
		"tablet split and float workspaces honor both horizontal safe insets");
}

static void test_migration_client_reap(void){
	wm_state*state=calloc(1,sizeof(*state));
	struct window_event event={
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_DESTROYED,.window_id=91,
	};
	struct window_event received;
	check(state!=NULL,"migration slot test allocates state");
	if(!state)return;
	state->running=true;
	state->bus=-1;
	gui_window_client_init(&state->manager);
	state->manager.id=1;
	gui_window_client_init(&state->migration_clients[0]);
	state->migration_client_used[0]=true;
	state->migration_clients[0].id=91;
	state->migration_clients[0].events=calloc(
		GUI_WINDOW_EVENT_QUEUE,sizeof(*state->migration_clients[0].events)
	);
	check(state->migration_clients[0].events!=NULL,
		"migration event client allocates its event queue");
	if(!state->migration_clients[0].events){free(state);return;}
	event.window_id=92;
	gui_window_client_deliver(&state->migration_clients[0],&event,1);
	check(wm_state_step(state,0)==0&&state->migration_client_used[0],
		"an unrelated destroyed window does not release a migration owner");
	event.window_id=91;
	gui_window_client_deliver(&state->migration_clients[0],&event,1);
	check(wm_state_step(state,0)==0&&!state->migration_client_used[0],
		"the destination destroy event releases its migration owner slot");
	(void)received;
	gui_window_client_close(&state->manager);
	free(state);
}

int window_manager_activation_selftest_main(int argc,char**argv){
	(void)argc;(void)argv;
	test_idle_poll_policy();
	test_deferred_frame_activation();
	test_show_focus_admission();
	test_show_busy_application();
	test_busy_window_id_reused();
	if(failures)return 1;
	puts("window-manager activation selftest: all checks passed");
	return 0;
}

int main(int argc,char**argv){
	if(argc==11&&!strcmp(argv[1],"--input-caller"))return wm_test_input_caller_main(argv);
	if(argc==2&&!strcmp(argv[1],"--scene-ipc"))return wm_test_scene_ipc(0);
	if(argc==2&&!strcmp(argv[1],"--scene-first-frame"))return wm_test_scene_first_frame(0);
	if(argc==2&&!strcmp(argv[1],"--scene-frames"))return wm_test_scene_frames(0);
	if(argc==3&&!strcmp(argv[1],"--scene-shell"))return wm_test_scene_shell((unsigned)strtoul(argv[2],NULL,10));
	if(argc==2&&!strcmp(argv[1],"--deferred-activation")){
		return window_manager_activation_selftest_main(argc,argv);
	}
	if(argc==2&&!strcmp(argv[1],"--output-change")){
		test_output_physical_revision();
		if(failures)return 1;
		puts("window-manager output change: all checks passed");
		return 0;
	}
	test_scene_owner();
	test_pidfd_liveness();
	test_frame_capacity();
	test_activity_tracking();
	test_activity_property();
	test_ime_layout_sync();
	test_navigation_schema();
	test_back_timeout_target();
	test_gesture_claim_ealready();
	test_back_begin_serialization();
	test_ime_status_live_property();
	test_ime_status_blocked_owner();
	test_ime_status_property();
	test_idle_poll_policy();
	test_deferred_frame_activation();
	test_show_focus_admission();
	test_show_busy_application();
	test_busy_window_id_reused();
	test_app_list();
	test_cursor_restack_contention();
	test_frameless_birth_pin();
	test_claim_restart_race();
	test_output_event_waits();
	test_ready_object();
	test_send_key_authorization();
	test_launcher_restack();
	test_migration_client_reap();
	test_snapshot_capture();
	test_frame_state();
	test_workarea_state();
	test_rotation_lock();
	test_workarea_reflow();
	test_output_reflow_state();
	test_output_refresh_reflow();
	test_output_refresh_rotation();
	test_output_refresh_mobile_hotplug();
	test_prefs_change_retry();
	test_output_refresh_stale_refs();
	test_supervisor_identity();
	test_system_windows();
	test_shell_trust();
	test_keys_of_new_window();
	test_output_lock();
	test_kiosk_armed();
	test_system_chrome();
	test_authorize_touchpad_duplicate_fd();
	test_frame_move_bounds();
	test_chrome_layout();
	test_runtime_dpi();
	test_eink_window_policy();
	test_font_lifecycle();
	test_cli_dpi();
	test_visibility_rollback();
	test_show_ends_minimized();
	test_frame_request_dispatch();
	test_frame_request_authorization();
	test_border_input();
	test_decorated_maximize();
	test_snap_placement();
	test_drag_edge_placement();
	test_snap_shortcuts();
	test_frameless_shortcuts();
	test_snap_output_reflow();
	test_maximize_rollback();
	test_nested_transient_geometry();
	test_nested_transient_cleanup();
	test_configuration_retry_path();
	test_kiosk_policy();
	test_fullscreen_gestures();
	test_gesture_policy_and_multitouch();
	test_gesture_window_layout();
	test_gesture_quick_switch_dispatch();
	test_locked_input();
	test_kiosk_confinement();
	test_modal_gone();
	test_transient_focus();
	test_navigation_state_revision();
	test_exclusion_revision_fence();
	test_output_physical_revision();
	test_output_refresh_gesture_retry();
	test_replayed_touch_activity();
	test_handheld_input_authorization();
	test_handheld_kiosk_input_policy();
	test_handheld_pause_groups();
	test_handheld_pause_intents();
	test_handheld_pause_production_recovery();
	test_handheld_pause_reconcile_unconfirmed();
	test_kernel_owned_gesture_route();
	test_window_reference_lifetime();
	test_resize_preview_deferred_present();
	test_resize_preview_present_path();
	test_claimed_back_progress_survives_resolve();
	test_safe_area_geometry();
	test_send_key_production_authorization();
	test_input_caller_policy();
	test_input_production_authorization();
	test_screenshot_production_authorization();
	if(failures){
		printf("window-manager selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("window-manager selftest: all checks passed");
	return 0;
}
