/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../input-options.h"
#include"../touchpad.h"
#include"../axis-navigation.h"
#include"../car-layout.h"
#include"../car-dispatch.h"
#include"../desktop-list.h"
#include"../desktop-shortcuts.h"
#include"../keyboard-grid.h"
#include"../controller-keyboard.h"
#include"../ime-host.h"
#include"../desktop-tabs.h"
#include"../launcher-apps.h"
#include"../launcher-page.h"
#include"../launch-state.h"
#include"../mobile-navigation.h"
#include<errno.h>
#include<gui/wm-client.h>
#include<gui/i18n.h>
#include<gui/shell-prefs.h>
#include<limits.h>
#include<locale.h>
#include<linux/input-event-codes.h>
#include<linux/input.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>

#ifndef DESKTOP_SHELL_MOBILE_MRU_MAX
typedef enum desktop_shell_mobile_tap_target {
	DESKTOP_SHELL_MOBILE_TAP_WORKSPACE,
	DESKTOP_SHELL_MOBILE_TAP_TASK_GRID,
	DESKTOP_SHELL_MOBILE_TAP_EMPTY_LABEL,
	DESKTOP_SHELL_MOBILE_TAP_TASK_CARD,
} desktop_shell_mobile_tap_target;
typedef struct desktop_shell_mobile_mru_entry {
	uint32_t id;
	uint64_t birth;
} desktop_shell_mobile_mru_entry;
#define DESKTOP_SHELL_MOBILE_MRU_MAX 64U
typedef struct desktop_shell_mobile_mru {
	desktop_shell_mobile_mru_entry items[DESKTOP_SHELL_MOBILE_MRU_MAX];
	size_t count;
} desktop_shell_mobile_mru;
typedef enum desktop_shell_mobile_scroll_phase {
	DESKTOP_SHELL_MOBILE_SCROLL_BEGIN,
	DESKTOP_SHELL_MOBILE_SCROLL_MOTION,
	DESKTOP_SHELL_MOBILE_SCROLL_END,
} desktop_shell_mobile_scroll_phase;
typedef struct desktop_shell_mobile_scroll_state {
	int32_t offset_x;
	bool active;
	bool accessibility_suspended;
} desktop_shell_mobile_scroll_state;
extern int desktop_shell_mobile_mru_note(
	desktop_shell_mobile_mru*,uint32_t,uint64_t
)__attribute__((weak));
extern int desktop_shell_mobile_navigation_previous_task(
	const desktop_shell_mobile_mru*,uint32_t,uint64_t,
	const struct wm_window_info*,size_t,uint32_t*,uint64_t*
)__attribute__((weak));
extern void desktop_shell_mobile_mru_clear(desktop_shell_mobile_mru*)
	__attribute__((weak));
extern bool desktop_shell_mobile_navigation_reveal_bars(
	uint32_t,bool*,bool*
)__attribute__((weak));
extern bool desktop_shell_mobile_navigation_scroll_update(
	desktop_shell_mobile_scroll_state*,desktop_shell_mobile_scroll_phase,int32_t
)__attribute__((weak));
extern bool desktop_shell_mobile_navigation_app_gone(
	bool,bool,bool,bool*
)__attribute__((weak));
extern unsigned desktop_shell_mobile_production_selftest(void)
	__attribute__((weak));
#endif
extern unsigned desktop_shell_radio_policy_selftest(void);
extern int desktop_shell_shade_flick_selftest(unsigned late_ms);
extern unsigned desktop_shell_closed_shade_selftest(void);

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void test_radio_policy(void){
	check(desktop_shell_radio_policy_selftest()==0,
		"radio discovery prefers authorized entries and status icons require connection");
}

static void check_named(bool condition,const char*message){
	check(condition,message);
	if(condition)printf("PASS: %s\n",message);
}

static void test_shade_flick(void){
	check_named(desktop_shell_shade_flick_selftest(0)==1,
		"a short fast pull opens the shade when its events carry no time");
	check_named(desktop_shell_shade_flick_selftest(300)==0,
		"the same pull held still before the lift is no flick");
}

static void test_closed_shade(void){
	unsigned failed=desktop_shell_closed_shade_selftest();
	check_named(!(failed&1U),"a closed shade that shows what is current is left alone");
	check_named(!(failed&6U),"a change under the closed shade waits until it holds still");
	check_named(!(failed&8U),"a settled change is drawn before the next pull");
	check_named(!(failed&32U),"under a dark display it waits without a timer, and is drawn once that is lit");
	check_named(!(failed&64U),"a change is drawn once, whatever came of it, and the next one again");
	check_named(!(failed&128U),"what did not reach the closed shade's window is left for the pull to draw");
	check_named(!(failed&16U),"an open shade and a watch's draw themselves");
}

static const desktop_shell_controller_item*controller_emitted;
static size_t controller_emitted_index;

static bool controller_emit(
	void*opaque,const desktop_shell_controller_item*item,size_t index
){
	(void)opaque;
	controller_emitted=item;
	controller_emitted_index=index;
	return true;
}

struct controller_key_record{
	uint32_t target;
	uint32_t code;
	bool pressed;
};

struct controller_key_sink{
	struct controller_key_record records[32];
	size_t count;
};

static int controller_key_hook(
	const char*path,uint32_t target,uint32_t code,bool pressed,void*opaque
){
	struct controller_key_sink*sink=opaque;
	(void)path;
	if(!sink||sink->count>=sizeof(sink->records)/sizeof(sink->records[0]))return -1;
	sink->records[sink->count++]=(struct controller_key_record){target,code,pressed};
	return 0;
}

static void test_mobile_navigation(void){
	desktop_shell_mobile_navigation navigation={0};
	desktop_shell_mobile_mru mru={0};
	desktop_shell_mobile_scroll_state scroll={0};
	desktop_shell_mobile_recents_action action;
	struct wm_window_info windows[]={
		/* ShowDesktop hides the task surface, but the app remains alive. */
		{.id=1,.birth=1},
		{.id=2,.birth=2,.flags=WINDOW_STATE_VISIBLE},
		{.id=3,.birth=3,.flags=WINDOW_STATE_VISIBLE},
	};
	uint32_t previous_id=0;
	uint64_t previous_birth=0;
	bool status_bar=false,navigation_bar=false;
	check(desktop_shell_mobile_navigation_recents_tap(
		&navigation,false,100,&action
	)==0&&action==DESKTOP_SHELL_MOBILE_RECENTS_OPEN,
		"the first Recents tap opens the task switcher");
	check(desktop_shell_mobile_navigation_recents_tap(
		&navigation,true,200,&action
	)==0&&action==DESKTOP_SHELL_MOBILE_RECENTS_PREVIOUS,
		"a quick second Recents tap switches to the previous task");
	check(desktop_shell_mobile_navigation_recents_tap(
		&navigation,true,1000,&action
	)==0&&action==DESKTOP_SHELL_MOBILE_RECENTS_CLOSE,
		"a later Recents tap closes the task switcher");
	check(desktop_shell_mobile_navigation_empty_tap(
		true,DESKTOP_SHELL_MOBILE_TAP_WORKSPACE
	)&&desktop_shell_mobile_navigation_empty_tap(
		true,DESKTOP_SHELL_MOBILE_TAP_TASK_GRID
	)&&desktop_shell_mobile_navigation_empty_tap(
		true,DESKTOP_SHELL_MOBILE_TAP_EMPTY_LABEL
	)&&!desktop_shell_mobile_navigation_empty_tap(
		true,DESKTOP_SHELL_MOBILE_TAP_TASK_CARD
	)&&!desktop_shell_mobile_navigation_empty_tap(
		false,DESKTOP_SHELL_MOBILE_TAP_TASK_GRID
	),"task-grid and empty-label taps dismiss only Recents background");
	if(desktop_shell_mobile_mru_note&&
		desktop_shell_mobile_navigation_previous_task)
	check(desktop_shell_mobile_mru_note(&mru,1,1)==0&&
		desktop_shell_mobile_mru_note(&mru,2,2)==0&&
		desktop_shell_mobile_mru_note(&mru,3,3)==0&&
		desktop_shell_mobile_navigation_previous_task(
			&mru,2,2,windows,3,&previous_id,&previous_birth
		)==1&&previous_id==1&&previous_birth==1,
		"the production Recents double-tap follows MRU rather than birth order");
	if(desktop_shell_mobile_mru_clear)
		desktop_shell_mobile_mru_clear(&mru);
	if(desktop_shell_mobile_mru_note&&
		desktop_shell_mobile_mru_clear)
	check(desktop_shell_mobile_mru_note(&mru,2,2)==0&&
		desktop_shell_mobile_mru_note(&mru,3,3)==0&&
		desktop_shell_mobile_mru_note(&mru,1,1)==0&&
		desktop_shell_mobile_mru_note(&mru,4,4)==0&&
		desktop_shell_mobile_mru_note(&mru,3,3)==0&&
		mru.count==4U&&mru.items[0].id==3U&&mru.items[1].id==4U&&
		mru.items[2].id==1U&&mru.items[3].id==2U,
		"re-noting an existing task preserves every MRU entry");
	if(desktop_shell_mobile_navigation_reveal_bars)
	check(desktop_shell_mobile_navigation_reveal_bars(
		WINDOW_GESTURE_EDGE_TOP,&status_bar,&navigation_bar
	)&&status_bar&&!navigation_bar&&
		desktop_shell_mobile_navigation_reveal_bars(
		WINDOW_GESTURE_EDGE_BOTTOM,&status_bar,&navigation_bar
		)&&!status_bar&&navigation_bar,
		"an edge reveal exposes only the named system bar");
	if(desktop_shell_mobile_navigation_scroll_update)
	check(!desktop_shell_mobile_navigation_scroll_update(
		&scroll,DESKTOP_SHELL_MOBILE_SCROLL_BEGIN,12
	)&&scroll.active&&scroll.accessibility_suspended&&scroll.offset_x==12&&
		!desktop_shell_mobile_navigation_scroll_update(
			&scroll,DESKTOP_SHELL_MOBILE_SCROLL_MOTION,48
		)&&scroll.active&&scroll.accessibility_suspended&&scroll.offset_x==48&&
		desktop_shell_mobile_navigation_scroll_update(
			&scroll,DESKTOP_SHELL_MOBILE_SCROLL_END,64
		)&&!scroll.active&&!scroll.accessibility_suspended&&scroll.offset_x==64,
		"the retained Recents scroll path suspends and republishes accessibility");
	if(desktop_shell_mobile_navigation_app_gone){
		bool pending=false;
		check(!desktop_shell_mobile_navigation_app_gone(
			true,true,true,&pending
		)&&pending&&desktop_shell_mobile_navigation_app_gone(
			true,false,false,&pending
		)&&!pending,
			"an app killed under the shade is recovered when the shade closes");
	}
}

static void test_mobile_production_path(void){
	if(!desktop_shell_mobile_production_selftest)return;
	unsigned failures=desktop_shell_mobile_production_selftest();
	check_named(!(failures&1U),
		"production Recents event bubbling classifies grid padding and cards");
	check_named(!(failures&2U),
		"production Recents scroll callback retains motion and republishes at end");
	check_named(!(failures&4U),
		"production shell wait wakes at the immersive reveal deadline");
	check_named(!(failures&16U),
		"production shell wait ignores a stale deadline after reveal dismissal");
	check_named(!(failures&8U),
		"production app-death recovery skips focused-window re-adoption");
	check_named(!(failures&32U),
		"production Recents task builder scrolls the active card proxy into view");
	check_named(!(failures&64U),
		"production app task changes only probe for app death");
	check_named(!(failures&128U),
		"production Recents refresh waits for the shade to close");
	check_named(!(failures&512U),
		"production app view follows a quick switch once the window list can be read");
	check_named(!(failures&1024U),
		"production quick switch names an untitled application");
	check_named(!(failures&2048U),
		"production Recents shows an icon for a window without a picture");
	check_named(!(failures&4096U),
		"production lock screen has the darkened wallpaper behind it, and its gradient without one");
	check_named(!(failures&8192U),
		"production app view follows an application started by something else, and Home leaves it");
	check_named(!(failures&16384U),
		"production app view follows an application started by something else after a launch that failed");
	check_named(!(failures&32768U),
		"production launch card waits for the next frame of an open application, and goes if it closes");
	check_named(!(failures&65536U),
		"production launch card stays at rest and keeps its content as the output turns");
}

static void test_axis_navigation(void){
	int64_t vertical=0,horizontal=0;
	check(desktop_shell_axis_steps(&vertical,&horizontal,REL_WHEEL_HI_RES,60)==0&&
		vertical==60,"partial high-resolution wheel input remains below one navigation step");
	check(desktop_shell_axis_steps(&vertical,&horizontal,REL_WHEEL_HI_RES,60)==-1&&
		!vertical,"high-resolution vertical wheel input emits one previous-page step at 120 units");
	check(desktop_shell_axis_steps(&vertical,&horizontal,REL_HWHEEL_HI_RES,240)==2&&
		!horizontal,"high-resolution horizontal wheel input preserves forward direction and magnitude");
	check(desktop_shell_axis_steps(&vertical,&horizontal,REL_WHEEL,-3)==3,
		"legacy vertical wheel detents map directly to forward page steps");
	check(desktop_shell_axis_page(1,4,20)==3&&desktop_shell_axis_page(2,4,-20)==0,
		"page navigation clamps oversized steps at both collection boundaries");
	check(desktop_shell_axis_wrap(0,4,-1)==3&&desktop_shell_axis_wrap(3,4,2)==1,
		"desktop navigation wraps in both directions without overflow");
}

static void test_mobile_launch_refresh(void){
	check(desktop_shell_mobile_launch_refresh_needed(true,true,true),
		"a task event refreshes a launched app before its first window");
	check(!desktop_shell_mobile_launch_refresh_needed(true,false,true),
		"an app launch waits for its event instead of polling each loop");
	check(!desktop_shell_mobile_launch_refresh_needed(false,false,true),
		"a pending launch waits for its WM task event instead of polling");
	check(!desktop_shell_mobile_launch_refresh_needed(false,false,false),
		"Home does not poll after the first window clears launch state");
	check(!desktop_shell_launch_wait_expired(4999,1000,true)&&
		desktop_shell_launch_wait_expired(6000,1000,true)&&
		!desktop_shell_launch_wait_expired(6000,1000,false),
		"a failed registry launch has a bounded no-window wait");
	check(!desktop_shell_launch_timeout_should_abort(true,true)&&
		desktop_shell_launch_timeout_should_abort(true,false)&&
		!desktop_shell_launch_timeout_should_abort(false,false),
		"a timeout rescans the current WM list before hiding a running app");
}

static void test_registry_launch_identity(void){
	desktop_shell_launcher_apps apps={0};
	static const char descriptor[]=
		"[Desktop Entry]\n"
		"Type=Application\n"
		"Name=Registry fixture\n"
		"Exec=/bin/pkgd pkg launch registry-fixture registry-fixture.main\n";
	const char*path="/tmp/application.desktop";
	FILE*file=fopen(path,"w");
	check(file&&fputs(descriptor,file)>=0&&fclose(file)==0,
		"write the installed package desktop descriptor fixture");
	check(desktop_shell_launcher_apps_add_registry(&apps,
		"registry-fixture","Registry fixture",
		"/bin/pkgd pkg launch registry-fixture registry-fixture.main",
		NULL,path
	)==0&&apps.count==1&&apps.items[0].id&&
		!strcmp(apps.items[0].id,"registry-fixture")&&
		!strcmp(apps.items[0].program,"/bin/pkgd pkg launch registry-fixture registry-fixture.main"),
		"the package registry ID overrides application.desktop's generic filename ID");
	if(apps.count==1)
		check(desktop_shell_launch_window_matches(
			apps.items[0].id,900,apps.items[0].id,77
		)&&!desktop_shell_launch_window_matches(
			apps.items[0].id,900,"other-fixture",77
		)&&desktop_shell_launch_window_matches(
			apps.items[0].id,900,apps.items[0].id,77
		),"kiosk matching follows the apphost identity after pkgd exits");
	unlink(path);
	desktop_shell_launcher_apps_clear(&apps);
}

static void test_car_layout(void){
	desktop_shell_car_layout layout;
	size_t selection=0,search_length;
	char search_query[16];
	uint32_t edge,gap,available;
	layout=desktop_shell_car_layout_make(1280,720,12,200,0);
	edge=shell_prefs_scale(24U,200);
	gap=shell_prefs_scale(12U,200);
	available=1280-edge*2U;
	check(layout.columns==3&&layout.rows==3&&layout.capacity==9&&
		layout.page==0&&layout.page_count==2&&layout.shown==9&&
		layout.cell_width>=300&&layout.cell_height>=180,
		"car layout keeps large touch targets and paginates its controls");
	check(layout.gap_x==gap&&layout.gap_y==gap&&
		(uint64_t)layout.columns*layout.cell_width+
		(uint64_t)(layout.columns-1U)*layout.gap_x<=available&&
		(uint64_t)layout.rows*layout.cell_height+
		(uint64_t)(layout.rows-1U)*layout.gap_y<=
		720-edge*2U,
		"car grid reserves row and column gaps before sizing every cell");
	layout=desktop_shell_car_layout_make(1280,720,12,200,99);
	check(layout.page==1&&layout.first==9&&layout.shown==3,
		"car layout clamps an out-of-range page to the final controls");
	layout=desktop_shell_car_layout_make(320,180,1,200,0);
	check(layout.columns==1&&layout.rows==1&&layout.capacity==1&&
		layout.cell_width>0&&layout.cell_height>0,
		"car layout keeps one usable target on a small display");
	layout=desktop_shell_car_layout_make(0,720,1,200,0);
	check(!layout.capacity&&!layout.page_count,
		"car layout rejects a missing display width");
	layout=desktop_shell_car_layout_make(1280,720,1,0,0);
	check(!layout.capacity&&!layout.page_count,
		"car layout rejects an unknown density");
	layout=desktop_shell_car_layout_make(1280,720,0,200,0);
	check(layout.capacity==9&&layout.page_count==1&&!layout.shown,
		"car layout keeps an empty control set on a stable page");
	check(desktop_shell_car_page_selection(0,9,12)==0&&
		desktop_shell_car_page_selection(1,9,12)==9&&
		desktop_shell_car_page_selection(2,9,12)==SIZE_MAX,
		"car page changes select the first visible control and reject empty pages");
	check(desktop_shell_car_page_transition(
		true,true,0,1,2,9,12,&selection)&&selection==9,
		"Car page dispatch selects the first visible control after a page change");
	check(!desktop_shell_car_input_allowed(
		true,false,DESKTOP_SHELL_CAR_INPUT_KEY,false,false,false)&&
		!desktop_shell_car_input_allowed(
			true,false,DESKTOP_SHELL_CAR_INPUT_AXIS,false,false,false)&&
		!desktop_shell_car_input_allowed(
			true,true,DESKTOP_SHELL_CAR_INPUT_SEARCH,false,false,false)&&
		desktop_shell_car_input_allowed(
			true,true,DESKTOP_SHELL_CAR_INPUT_KEY,false,false,false)&&
		!desktop_shell_car_input_allowed(
			true,true,DESKTOP_SHELL_CAR_INPUT_KEY,true,false,false),
		"Car key, wheel and search dispatch are scoped to Home with modifiers blocked");
	selection=19;
	search_query[0]=0;
	search_length=0;
	(void)desktop_shell_car_home_state_normalize(
		false,0,0,24,search_query,&search_length,&selection
	);
	(void)desktop_shell_car_home_state_normalize(
		false,9,9,24,search_query,&search_length,&selection
	);
	check(selection==9,
		"Car Home rebuild moves a prior selection onto the visible page");
	selection=3;
	memcpy(search_query,"music",6);
	search_length=5;
	(void)desktop_shell_car_home_state_normalize(
		false,0,0,24,search_query,&search_length,&selection
	);
	check(!search_length&&!search_query[0],
		"Car Home rebuild clears a search query without a visible search field");
	(void)desktop_shell_car_home_state_normalize(
		false,0,0,0,search_query,&search_length,&selection
	);
	(void)desktop_shell_car_home_state_normalize(
		false,0,0,0,search_query,&search_length,&selection
	);
	check(selection==DESKTOP_SHELL_KEYBOARD_NO_INDEX,
		"Car Home rebuild leaves an empty page unselected");
	selection=4;
	memcpy(search_query,"maps",5);
	search_length=4;
	(void)desktop_shell_car_home_state_normalize(
		true,0,1,8,search_query,&search_length,&selection
	);
	check(selection==0&&search_length==4&&!strcmp(search_query,"maps"),
		"a visible search field keeps its query while normalizing selection");
	selection=4;
	memcpy(search_query,"route",6);
	search_length=5;
	check(desktop_shell_launcher_state_transition(
		DESKTOP_SHELL_LAUNCHER_CAR,DESKTOP_SHELL_LAUNCHER_DESKTOP,
		8,8,24,search_query,&search_length,&selection
		)&&selection==8&&search_length==5&&!strcmp(search_query,"route"),
		"Car page state moves to the visible desktop page with search preserved");
	check(desktop_shell_launcher_state_transition(
		DESKTOP_SHELL_LAUNCHER_DESKTOP,DESKTOP_SHELL_LAUNCHER_CAR,
		4,4,24,search_query,&search_length,&selection
		)&&selection==4&&!search_length&&!search_query[0],
		"returning to Car clears hidden search and selects its visible page");
}

static void test_input_options(void){
	desktop_shell_input_specs specs={0};
	char paths[64][32];
	for(size_t index=0;index<64;index++){
		unsigned output=index==63U?49U:(unsigned)index;
		(void)snprintf(paths[index],sizeof(paths[index]),"/dev/input/event%zu",index);
		check(desktop_shell_input_specs_add(
			&specs,paths[index],output,index%2U!=0
		)==0,"input configuration grows beyond the former 32-device limit");
	}
	check(specs.count==64&&specs.capacity>=specs.count&&
		!strcmp(specs.items[0].path,"/dev/input/event0")&&
		!specs.items[0].output_bound&&specs.items[0].output==0&&
		specs.items[63].output_bound&&specs.items[63].output==49,
		"dynamic input configuration preserves paths and output bindings");
	errno=0;
	check(desktop_shell_input_specs_add(
		&specs,"/dev/input/invalid",UINT32_MAX,true
	)<0&&errno==EINVAL&&specs.count==64,
		"input configuration rejects the reserved all-ones output index");
	desktop_shell_input_specs_clear(&specs);
	check(!specs.items&&!specs.count&&!specs.capacity,
		"input configuration cleanup releases all dynamic storage");
}

static int touchpad_feed(
	desktop_shell_touchpad*state,uint16_t type,uint16_t code,int32_t value,
	desktop_shell_touchpad_event*events,size_t*count
){
	struct input_event input={.type=type,.code=code,.value=value};
	return desktop_shell_touchpad_feed(
		state,&input,events,DESKTOP_SHELL_TOUCHPAD_MAX_EVENTS,count
	);
}

static void test_touchpad(void){
	desktop_shell_touchpad state;
	desktop_shell_touchpad_event events[DESKTOP_SHELL_TOUCHPAD_MAX_EVENTS];
	unsigned production_failures=0;
	size_t count=0;
	desktop_shell_touchpad_init(&state);
	check(desktop_shell_touchpad_production_selftest!=NULL,
		"the desktop-shell selftest links the production touchpad path");
	if(desktop_shell_touchpad_production_selftest)
		production_failures=desktop_shell_touchpad_production_selftest();
	check(desktop_shell_touchpad_production_selftest&&
		!(production_failures&DESKTOP_SHELL_TOUCHPAD_TEST_UNGRAB_RETRY),
		"a failed phone-WM ungrab remains pending through own-WM restart");
	check(desktop_shell_touchpad_production_selftest&&
		!(production_failures&DESKTOP_SHELL_TOUCHPAD_TEST_DISCONNECTED_UNLOCK),
		"unlock waits for an open touchscreen before reacquiring its kernel grab");
	check(desktop_shell_touchpad_production_selftest&&
		!(production_failures&DESKTOP_SHELL_TOUCHPAD_TEST_OTHER),
		"production destination-WM lifecycle, own-WM restart, disable and lock paths");
	check(desktop_shell_touchpad_production_selftest&&
		!(production_failures&DESKTOP_SHELL_TOUCHPAD_TEST_SEND_RETRY),
		"production teardown retries a failed release and frame sync before route disable");
	check(desktop_shell_touchpad_production_selftest&&
		!(production_failures&DESKTOP_SHELL_TOUCHPAD_TEST_REOPEN_BACKOFF),
		"production input reopen waits for the rejected route retry deadline");
	check_named(desktop_shell_touchpad_production_selftest&&
		!(production_failures&DESKTOP_SHELL_TOUCHPAD_TEST_LOCK_RETRY),
		"production lock retries a failed release without reacquiring the route");
	check_named(desktop_shell_touchpad_production_selftest&&
		!(production_failures&DESKTOP_SHELL_TOUCHPAD_TEST_REOPEN_RELEASE),
		"production reopen keeps a pending release on the open phone input");
	check_named(desktop_shell_touchpad_production_selftest&&
		!(production_failures&DESKTOP_SHELL_TOUCHPAD_TEST_CLEAR_ROUTE),
		"production consumes a deferred route clear when a stop retry succeeds");
	check_named(desktop_shell_touchpad_production_selftest&&
		!(production_failures&DESKTOP_SHELL_TOUCHPAD_TEST_RELEASE_BACKOFF),
		"production bounds denied release retries and gives up cleanly");
	check_named(desktop_shell_touchpad_production_selftest&&
		!(production_failures&DESKTOP_SHELL_TOUCHPAD_TEST_IDLE_LOCK),
		"production idle timeout releases the external touchpad before locking");
	check_named(desktop_shell_touchpad_production_selftest&&
		!(production_failures&DESKTOP_SHELL_TOUCHPAD_TEST_LOCK_FAILURE),
		"a lock the manager does not take keeps its lock screen and is asked for again");
	check_named(desktop_shell_touchpad_production_selftest&&
		!(production_failures&DESKTOP_SHELL_TOUCHPAD_TEST_LOCK_LATE),
		"unlocking meanwhile ends a lock that is only taken later");
	check_named(desktop_shell_touchpad_production_selftest&&
		!(production_failures&DESKTOP_SHELL_TOUCHPAD_TEST_LOCK_KEYS),
		"the lock screen holds the keys by itself until the manager locks the output");
	check_named(desktop_shell_touchpad_production_selftest&&
		!(production_failures&DESKTOP_SHELL_TOUCHPAD_TEST_KIOSK),
		"a kiosk opens nothing of the desktop and starts its program again");
	check_named(desktop_shell_touchpad_production_selftest&&
		!(production_failures&DESKTOP_SHELL_TOUCHPAD_TEST_RESTRICTED),
		"keys the shell reads itself do nothing on a desktop that is locked or a kiosk");
	check_named(desktop_shell_touchpad_production_selftest&&
		!(production_failures&DESKTOP_SHELL_TOUCHPAD_TEST_LOCK_COMMANDS),
		"commands of an accessibility client do nothing on the desktop behind a lock screen");
	check_named(desktop_shell_touchpad_production_selftest&&
		!(production_failures&DESKTOP_SHELL_TOUCHPAD_TEST_KIOSK_LOST),
		"a kiosk program without a window is started again, also after a new manager or a reused id");
	check(desktop_shell_touchpad_wm_action(true,false,true,true)==-1&&
		desktop_shell_touchpad_wm_action(true,true,true,false)==1&&
		desktop_shell_touchpad_wm_action(true,true,false,false)==0&&
		desktop_shell_touchpad_wm_action(false,true,true,false)==0,
		"WM loss releases the touchpad grab and WM return reacquires it only with an open input");
	check(desktop_shell_touchpad_lock_action(true,true,true,true)==-1&&
		desktop_shell_touchpad_lock_action(true,true,true,false)==0&&
		desktop_shell_touchpad_lock_action(true,false,true,false)==1&&
		desktop_shell_touchpad_lock_action(true,false,false,false)==0&&
		desktop_shell_touchpad_lock_action(false,true,true,true)==0,
		"locking releases an active external route and unlock reacquires only with open input");
	check(desktop_shell_touchpad_retry_due(true,true,true,false,500,500)&&
		!desktop_shell_touchpad_retry_due(true,true,true,false,499,500)&&
		!desktop_shell_touchpad_retry_due(true,false,true,false,500,500)&&
		!desktop_shell_touchpad_retry_due(false,true,true,false,500,500)&&
		!desktop_shell_touchpad_retry_due(true,true,false,false,500,500)&&
		!desktop_shell_touchpad_retry_due(true,true,true,true,500,500),
		"a denied or absent destination retries after a bounded delay without detaching phone input");
	check(desktop_shell_touchpad_route_preserved(true,true)&&
		!desktop_shell_touchpad_route_preserved(true,false)&&
		!desktop_shell_touchpad_route_preserved(false,true),
		"a disconnected touch panel keeps an explicit route for reopen, while disable clears it");
	check(desktop_shell_touchpad_escape_key(KEY_ESC,1)&&
		desktop_shell_touchpad_escape_key(KEY_BACK,1)&&
		!desktop_shell_touchpad_escape_key(KEY_ESC,0)&&
		!desktop_shell_touchpad_escape_key(KEY_A,1),
		"keyboard Escape and Back are recognized as touchpad route exits");
	check(touchpad_feed(&state,EV_ABS,ABS_MT_TRACKING_ID,1,events,&count)==0&&
		!count,"disabled phone touch is not consumed by the desktop route");
	check(desktop_shell_touchpad_set_enabled(&state,true)==0&&
		desktop_shell_touchpad_enabled(&state),"touchpad routing enables explicitly");
	check(touchpad_feed(&state,EV_ABS,ABS_MT_SLOT,0,events,&count)==1&&
		touchpad_feed(&state,EV_ABS,ABS_MT_TRACKING_ID,1,events,&count)==1&&
		touchpad_feed(&state,EV_ABS,ABS_MT_POSITION_X,100,events,&count)==1&&
		touchpad_feed(&state,EV_ABS,ABS_MT_POSITION_Y,100,events,&count)==1&&
		touchpad_feed(&state,EV_SYN,SYN_REPORT,0,events,&count)==1&&count==0,
		"a contact starts without pressing the desktop pointer");
	check(touchpad_feed(&state,EV_ABS,ABS_MT_POSITION_X,120,events,&count)==1&&
		touchpad_feed(&state,EV_ABS,ABS_MT_POSITION_Y,105,events,&count)==1&&
		touchpad_feed(&state,EV_SYN,SYN_REPORT,0,events,&count)>0&&count==3&&
		events[0].type==EV_REL&&events[0].code==REL_X&&events[0].value==20&&
		events[1].type==EV_REL&&events[1].code==REL_Y&&events[1].value==5&&
		events[2].type==EV_SYN,
		"phone motion moves without holding the desktop button");
	check(touchpad_feed(&state,EV_ABS,ABS_MT_TRACKING_ID,-1,events,&count)==1&&
		touchpad_feed(&state,EV_SYN,SYN_REPORT,0,events,&count)==1&&count==0,
		"lifting a moved contact does not synthesize a click");
	check(touchpad_feed(&state,EV_ABS,ABS_MT_TRACKING_ID,2,events,&count)==1&&
		touchpad_feed(&state,EV_SYN,SYN_REPORT,0,events,&count)==1&&
		touchpad_feed(&state,EV_ABS,ABS_MT_TRACKING_ID,-1,events,&count)==1&&
		touchpad_feed(&state,EV_SYN,SYN_REPORT,0,events,&count)==1&&count==3&&
		events[0].type==EV_KEY&&events[0].code==BTN_LEFT&&events[0].value==1&&
		events[1].type==EV_KEY&&events[1].code==BTN_LEFT&&events[1].value==0&&
		events[2].type==EV_SYN,"a stationary contact becomes a tap click");
	desktop_shell_touchpad_event_sent(&state,&events[0]);
	desktop_shell_touchpad_event_sent(&state,&events[1]);
	desktop_shell_touchpad_event_sent(&state,&events[2]);
	check(!state.button_down,"a completed tap releases the tracked desktop button");
	check(touchpad_feed(&state,EV_ABS,ABS_MT_TRACKING_ID,5,events,&count)==1&&
		touchpad_feed(&state,EV_ABS,ABS_MT_TRACKING_ID,-1,events,&count)==1&&
		touchpad_feed(&state,EV_SYN,SYN_REPORT,0,events,&count)==1&&count==3&&
		events[0].value==1&&events[1].value==0,
		"a tap emits a down/up pair without pre-acknowledging either event");
	desktop_shell_touchpad_event_sent(&state,&events[0]);
	desktop_shell_touchpad_event_sent(&state,&events[1]);
	check(!state.button_down,
		"a tap does not commit before its SYN_REPORT is acknowledged");
	check(desktop_shell_touchpad_release(&state,events,
		DESKTOP_SHELL_TOUCHPAD_MAX_EVENTS,&count)==0&&count==2&&
		events[0].type==EV_KEY&&events[0].value==0&&events[1].type==EV_SYN,
		"teardown closes a tap frame whose sync was not acknowledged");
	desktop_shell_touchpad_event_sent(&state,&events[0]);
	desktop_shell_touchpad_event_sent(&state,&events[1]);
	check(desktop_shell_touchpad_set_enabled(&state,true)==0&&
		desktop_shell_touchpad_enabled(&state),
		"the route can resume after an uncommitted tap");
	check(touchpad_feed(&state,EV_KEY,BTN_LEFT,1,events,&count)==1&&
		touchpad_feed(&state,EV_SYN,SYN_REPORT,0,events,&count)>0&&count==2&&
		events[0].type==EV_KEY&&events[0].value==1,
		"an explicit button press is emitted before acknowledgement");
	desktop_shell_touchpad_event_sent(&state,&events[0]);
	desktop_shell_touchpad_event_sent(&state,&events[1]);
	check(state.button_down,"a press is committed when its frame sync succeeds");
	check(touchpad_feed(&state,EV_ABS,ABS_MT_TRACKING_ID,3,events,&count)==1&&
		touchpad_feed(&state,EV_ABS,ABS_MT_POSITION_X,100,events,&count)==1&&
		touchpad_feed(&state,EV_SYN,SYN_REPORT,0,events,&count)==1&&count==0&&
		touchpad_feed(&state,EV_ABS,ABS_MT_POSITION_X,160,events,&count)==1&&
		touchpad_feed(&state,EV_SYN,SYN_REPORT,0,events,&count)>0&&count==2&&
		events[0].type==EV_REL&&events[1].type==EV_SYN,
		"an explicit button drag moves while held");
	check(touchpad_feed(&state,EV_KEY,BTN_LEFT,0,events,&count)==1&&
		touchpad_feed(&state,EV_SYN,SYN_REPORT,0,events,&count)>0&&count==2&&
		events[0].type==EV_KEY&&events[0].value==0,
		"an explicit button release is emitted while still held");
	desktop_shell_touchpad_event_sent(&state,&events[0]);
	check(state.button_down,
		"an accepted BTN_LEFT up waits for its SYN_REPORT before changing state");
	check(desktop_shell_touchpad_release(&state,events,
		DESKTOP_SHELL_TOUCHPAD_MAX_EVENTS,&count)==0&&count==2&&
		events[0].type==EV_KEY&&events[0].value==0&&events[1].type==EV_SYN,
		"teardown retries the release after its frame sync fails");
	desktop_shell_touchpad_event_sent(&state,&events[0]);
	desktop_shell_touchpad_event_sent(&state,&events[1]);
	check(!state.button_down,"a successful teardown sync commits the release");
	check(desktop_shell_touchpad_set_enabled(&state,true)==0,
		"the route can resume after failed normal-release teardown");
	check(touchpad_feed(&state,EV_ABS,ABS_MT_PRESSURE,4,events,&count)==1&&
		!count&&touchpad_feed(&state,EV_ABS,ABS_MT_TOOL_TYPE,1,events,&count)==1&&
		!count&&touchpad_feed(&state,EV_KEY,BTN_TOOL_FINGER,1,events,&count)==1&&
		!count,"touch metadata is consumed without leaking to the phone UI");
	check(touchpad_feed(&state,EV_KEY,BTN_LEFT,1,events,&count)==1&&
		touchpad_feed(&state,EV_SYN,SYN_REPORT,0,events,&count)>0&&
		count==2&&events[0].type==EV_KEY&&events[0].value==1,
		"output removal tracks a button before teardown");
	desktop_shell_touchpad_event_sent(&state,&events[0]);
	desktop_shell_touchpad_event_sent(&state,&events[1]);
	check(desktop_shell_touchpad_release(&state,events,
		DESKTOP_SHELL_TOUCHPAD_MAX_EVENTS,&count)==0&&count==2&&
		events[0].type==EV_KEY&&events[0].value==0&&events[1].type==EV_SYN&&
		!desktop_shell_touchpad_enabled(&state),
		"output removal releases a held button and disables routing");
	check(desktop_shell_touchpad_set_enabled(&state,true)==0&&
		touchpad_feed(&state,EV_ABS,ABS_MT_TRACKING_ID,4,events,&count)==1&&
		touchpad_feed(&state,EV_SYN,SYN_REPORT,0,events,&count)==1&&
		desktop_shell_touchpad_enabled(&state),
		"a reconnected touch panel starts a fresh route");
	check(touchpad_feed(&state,EV_ABS,ABS_MT_TRACKING_ID,6,events,&count)==1&&
		touchpad_feed(&state,EV_ABS,ABS_MT_TRACKING_ID,-1,events,&count)==1&&
		state.tap_pending&&
		touchpad_feed(&state,EV_SYN,SYN_DROPPED,0,events,&count)==1&&
		!state.tap_pending&&!count&&
		touchpad_feed(&state,EV_SYN,SYN_REPORT,0,events,&count)==1&&!count,
		"SYN_DROPPED cancels a pending tap instead of clicking after a lost frame");
	check(touchpad_feed(&state,EV_KEY,BTN_LEFT,1,events,&count)==1&&
		touchpad_feed(&state,EV_SYN,SYN_REPORT,0,events,&count)==1&&count==2,
		"a button press is tracked before a dropped frame");
	desktop_shell_touchpad_event_sent(&state,&events[0]);
	desktop_shell_touchpad_event_sent(&state,&events[1]);
	check(touchpad_feed(&state,EV_SYN,SYN_DROPPED,0,events,&count)==1&&
		count==2&&events[0].type==EV_KEY&&events[0].value==0&&
		state.button_down,
		"a dropped-frame release waits for its SYN_REPORT acknowledgement");
	desktop_shell_touchpad_event_sent(&state,&events[0]);
	check(state.button_down&&desktop_shell_touchpad_release(&state,events,
		DESKTOP_SHELL_TOUCHPAD_MAX_EVENTS,&count)==0&&count==2&&
		events[0].type==EV_KEY&&events[0].value==0,
		"a failed dropped-frame sync leaves teardown able to retry release");
}

static void test_desktop_list(void){
	desktop_shell_desktop_list list={0};
	for(uint32_t id=64;id;id--)
		check(desktop_shell_desktop_list_append(&list,id)==0,
			"desktop registry grows beyond the former eight-desktop limit");
	check(desktop_shell_desktop_list_append(&list,32)==0&&list.count==65,
		"desktop registry appends desktop identifiers in constant time");
	desktop_shell_desktop_list_sort(&list);
	check(list.count==64&&list.capacity>=list.count&&list.items[0]==1&&list.items[63]==64,
		"desktop registry sorts and deduplicates every dynamically stored identifier");
	check(desktop_shell_desktop_list_find(&list,37)==36&&
		desktop_shell_desktop_list_find(&list,100)==SIZE_MAX,
		"desktop registry finds present identifiers and rejects missing identifiers");
	desktop_shell_desktop_list_clear(&list);
	check(!list.items&&!list.count&&!list.capacity,
		"desktop registry cleanup releases all dynamic storage");
}

static void test_desktop_tabs(void){
	desktop_shell_tab_layout layout=desktop_shell_tab_layout_make(800,64,7);
	desktop_shell_tab_hit hit;
	check(layout.paged&&layout.capacity==8&&layout.first==56&&layout.shown==8&&
		layout.page==7&&layout.page_count==8&&layout.end_x==432&&
		layout.right_reserve==144,
		"desktop tab layout paginates a large registry without consuming the task bar");
	hit=desktop_shell_tab_layout_hit(&layout,layout.x+layout.stride+4,10);
	check(hit.kind==DESKTOP_SHELL_TAB_HIT_DESKTOP&&hit.index==57,
		"desktop tab hit testing maps the current page to global desktop indices");
	check(desktop_shell_tab_layout_hit(&layout,layout.previous_x+4,10).kind==
		DESKTOP_SHELL_TAB_HIT_PREVIOUS&&
		desktop_shell_tab_layout_hit(&layout,layout.next_x+4,10).kind==
		DESKTOP_SHELL_TAB_HIT_NEXT,
		"desktop tab page controls are independently pointer accessible");
	layout=desktop_shell_tab_layout_make(320,64,SIZE_MAX);
	check(layout.paged&&layout.capacity==2&&layout.page==31&&layout.first==62&&
		layout.shown==2&&layout.end_x<=240&&layout.right_reserve==80,
		"narrow desktop panels clamp the requested page and preserve the clock reserve");
	layout=desktop_shell_tab_layout_make(800,4,9);
	check(!layout.paged&&layout.capacity==4&&layout.page==0&&layout.shown==4&&layout.end_x==232,
		"small desktop registries keep direct unpaged tabs");
	shell_prefs_set_ui_dpi(SHELL_PREFS_DPI_DEFAULT*2U);
	layout=desktop_shell_tab_layout_make(1600,64,7);
	hit=desktop_shell_tab_layout_hit(
		&layout,layout.x+layout.stride+4,(int32_t)shell_prefs_px(30U)
	);
	check(hit.kind==DESKTOP_SHELL_TAB_HIT_DESKTOP&&hit.index==57,
		"desktop tab hit testing follows the scaled top-bar band");
	hit=desktop_shell_tab_layout_hit(
		&layout,layout.x+layout.stride+4,(int32_t)shell_prefs_px(5U)
	);
	check(hit.kind==DESKTOP_SHELL_TAB_HIT_NONE,
		"desktop tab hit testing rejects pointer positions above the scaled band");
	shell_prefs_set_ui_dpi(SHELL_PREFS_DPI_DEFAULT);
}

static void test_launcher_apps(void){
	desktop_shell_launcher_apps apps={0};
	char name[32],program[48];
	check(!desktop_shell_launcher_apps_add(&apps,"Builtin fixture","/bin/fixture")&&
		!desktop_shell_launcher_apps_load_registry(&apps)&&apps.count>=1&&
		!strcmp(apps.items[0].program,"/bin/fixture"),
		"an optional package registry preserves builtin applications on a fresh boot");
	desktop_shell_launcher_apps_clear(&apps);
	for(size_t index=0;index<64;index++){
		(void)snprintf(name,sizeof(name),"Application %zu",index);
		(void)snprintf(program,sizeof(program),"/bin/application-%zu",index);
		check(desktop_shell_launcher_apps_add(&apps,name,program)==0,
			"launcher registry grows beyond the former sixteen-application limit");
	}
	check(apps.count==64&&apps.capacity>=apps.count&&
		!strcmp(desktop_shell_launcher_app_title(&apps.items[63]),"Application 63"),
		"dynamic launcher registry preserves every application entry");
	check(desktop_shell_launcher_apps_add_spec(
		&apps,"Application 63=/bin/replacement"
	)==0&&apps.count==64&&!strcmp(apps.items[63].program,"/bin/replacement"),
		"launcher application specifications replace matching names deterministically");
	desktop_shell_launcher_apps_filter(&apps,"TiOn 6");
	check(apps.filtered_count==5&&apps.filtered[0]==6&&apps.filtered[4]==63,
		"launcher search filters the complete dynamic application registry");
	errno=0;
	check(desktop_shell_launcher_apps_add_spec(&apps,"invalid")==-1&&
		errno==EINVAL&&apps.count==64,
		"launcher registry rejects malformed application specifications without mutation");
	desktop_shell_launcher_apps_clear(&apps);
	check(!apps.items&&!apps.filtered&&!apps.count&&!apps.capacity,
		"launcher registry cleanup releases all owned application state");
}

/* An application's desktop entry supplies every display name. */
static void test_launcher_entries(void){
	static const char entry[]=
		"[Desktop Entry]\n"
		"Type=Application\n"
		"Name=Files\n"
		"Name[zh_CN]=文件\n"
		"Exec=/kifs/bin/file-manager\n"
		"Icon=folder\n"
		"MimeType=application/json;\n";
	desktop_shell_launcher_apps apps={0};
	FILE*file=fopen("/tmp/file-manager.desktop","w");
	check(file&&fputs(entry,file)>=0&&fclose(file)==0,"write an application entry");
	check(desktop_shell_launcher_apps_load(&apps,"/tmp/file-manager.desktop")==0&&apps.count==1&&
		!strcmp(apps.items[0].id,"file-manager")&&
		!strcmp(apps.items[0].name,"Files")&&!strcmp(apps.items[0].program,"/kifs/bin/file-manager")&&
		apps.items[0].mime_type_count==1&&
		!strcmp(apps.items[0].mime_types[0],"application/json")&&
		!strcmp(apps.items[0].icon,"folder"),
		"a desktop entry gives the name, program and icon");
	(void)gui_i18n_set_locale("zh-CN");
	check(!strcmp(desktop_shell_launcher_app_title(&apps.items[0]),"文件"),
		"the supplied localized name is shown");
	desktop_shell_launcher_apps_filter(&apps,"文件");
	check(apps.filtered_count==1,"search finds an application by its localized name");
	desktop_shell_launcher_apps_filter(&apps,"files");
	check(apps.filtered_count==1,"search still finds it by the entry's name");
	(void)gui_i18n_set_locale("en");
	check(!strcmp(desktop_shell_launcher_app_title(&apps.items[0]),"Files"),"the default Name applies without a locale match");
	check(desktop_shell_launcher_apps_load(&apps,"/no-such-entry.desktop")<0&&apps.count==1,
		"a missing entry adds nothing");
	unlink("/tmp/file-manager.desktop");
	desktop_shell_launcher_apps_clear(&apps);
}

static void test_ff_desktop_name(void){
	static const char entry[]=
		"[Desktop Entry]\n"
		"Type=Application\n"
		"Name=Counter\n"
		"Name[zh_CN]=计数器\n"
		"Exec=/bin/counter %U\n"
		"Icon=counter\n"
		"MimeType=text/plain;\n";
	desktop_shell_launcher_apps apps={0};
	FILE*file=fopen("/tmp/ff-desktop-name.desktop","w");
	check(file&&fputs(entry,file)>=0&&fclose(file)==0,
		"ff-desktop-name: write a supplied desktop entry");
	check(desktop_shell_launcher_apps_add(&apps,"Fallback label","/bin/counter")==0&&
		desktop_shell_launcher_apps_load(&apps,"/tmp/ff-desktop-name.desktop")==0,
		"ff-desktop-name: the supplied desktop entry loads");
	(void)gui_i18n_set_locale("zh-CN");
	check(apps.count==1&&!strcmp(desktop_shell_launcher_app_title(&apps.items[0]),"计数器"),
		"ff-desktop-name: supplied localized Name beats label");
	(void)gui_i18n_set_locale("en");
	unlink("/tmp/ff-desktop-name.desktop");
	desktop_shell_launcher_apps_clear(&apps);
}

static void test_launcher_pages(void){
	desktop_shell_launcher_page page=desktop_shell_launcher_page_make(64,9,4);
	check(page.paged&&page.capacity==9&&page.page==4&&page.page_count==8&&
		page.first==36&&page.shown==9,
		"launcher pagination exposes a bounded middle page from a large registry");
	page=desktop_shell_launcher_page_make(64,9,SIZE_MAX);
	check(page.paged&&page.page==7&&page.first==63&&page.shown==1,
		"launcher pagination clamps an out-of-range request to the final partial page");
	page=desktop_shell_launcher_page_make(3,0,2);
	check(page.capacity==1&&page.page_count==3&&page.page==2&&page.first==2&&page.shown==1,
		"launcher pagination normalizes a zero geometry capacity without hiding entries");
	page=desktop_shell_launcher_page_make(0,6,SIZE_MAX);
	check(!page.paged&&page.capacity==6&&page.page==0&&page.page_count==1&&
		!page.first&&!page.shown,
		"launcher pagination keeps an empty registry on one stable empty page");
}

static void test_desktop_shortcuts(void){
	desktop_shell_shortcut_layout layout=desktop_shell_shortcut_layout_make(
		0,40,800,440,64,0
	);
	desktop_shell_shortcut_rect first,vertical,column,final;
	desktop_shell_shortcut_hit hit;
	check(!layout.compact&&layout.page.paged&&layout.columns==7&&layout.rows==3&&
		layout.page.capacity==21&&layout.page.page_count==4&&layout.page.shown==21,
		"production desktop shortcuts reserve a footer and bounded visible capacity");
	first=desktop_shell_shortcut_layout_rect(&layout,0);
	vertical=desktop_shell_shortcut_layout_rect(&layout,1);
	column=desktop_shell_shortcut_layout_rect(&layout,layout.rows);
	check(first.width&&first.height&&vertical.x==first.x&&vertical.y>first.y&&
		column.x>first.x&&column.y==first.y&&
		(int64_t)column.x+column.width<=
			(int64_t)layout.workspace.x+layout.workspace.width,
		"desktop shortcut rectangles fill columns vertically and remain in the workspace");
	hit=desktop_shell_shortcut_layout_hit(
		&layout,first.x+(int32_t)(first.width/2U),first.y+(int32_t)(first.height/2U)
	);
	check(hit.kind==DESKTOP_SHELL_SHORTCUT_HIT_APPLICATION&&hit.index==0&&
		desktop_shell_shortcut_layout_hit(
			&layout,layout.next.x+1,layout.next.y+1
		).kind==DESKTOP_SHELL_SHORTCUT_HIT_NEXT,
		"desktop shortcut hit testing distinguishes global applications and page controls");
	layout=desktop_shell_shortcut_layout_make(0,40,800,440,64,1);
	first=desktop_shell_shortcut_layout_rect(&layout,layout.page.first);
	hit=desktop_shell_shortcut_layout_hit(
		&layout,first.x+(int32_t)(first.width/2U),first.y+(int32_t)(first.height/2U)
	);
	check(layout.page.first==21&&hit.kind==DESKTOP_SHELL_SHORTCUT_HIT_APPLICATION&&
		hit.index==21&&!desktop_shell_shortcut_layout_rect(&layout,0).width,
		"shortcut page hit testing preserves application indices across pages");
	layout=desktop_shell_shortcut_layout_make(0,40,800,440,64,SIZE_MAX);
	final=desktop_shell_shortcut_layout_rect(&layout,63);
	check(layout.page.page==3&&layout.page.first==63&&layout.page.shown==1&&
		final.width&&final.height,
		"shortcut layout clamps an excessive request to the final partial page");
	check(desktop_shell_shortcut_workarea_bottom(&layout,480)==0,
		"an ordinary paged shortcut grid does not reserve dock work-area space");
	layout=desktop_shell_shortcut_layout_make(5,9,120,180,64,SIZE_MAX);
	final=desktop_shell_shortcut_layout_rect(&layout,63);
	check(!layout.compact&&layout.columns==1&&layout.rows==1&&layout.page.page==63&&
		final.x>=layout.workspace.x&&final.y>=layout.workspace.y&&
		(int64_t)final.x+final.width<=
			(int64_t)layout.workspace.x+layout.workspace.width&&
		(int64_t)layout.next.x+layout.next.width<=
			(int64_t)layout.workspace.x+layout.workspace.width,
		"narrow desktop shortcut geometry remains bounded and keeps reachable pagination");
	layout=desktop_shell_shortcut_layout_make(0,40,800,440,7,4);
	check(layout.compact&&!layout.page.paged&&!layout.page.page&&
		!layout.previous.width&&!layout.indicator.width&&!layout.next.width&&
		desktop_shell_shortcut_workarea_bottom(&layout,480)==104,
		"a small desktop registry publishes the compact dock's real work-area inset");
	check(desktop_shell_shortcut_workarea_bottom(NULL,480)==0,
		"missing and ordinary shortcut grids do not reserve dock space");
}

static void test_keyboard_grid(void){
	struct key_case{
		char value;
		uint32_t keycode;
		bool shift;
	};
	static const struct key_case key_cases[]={
		{'a',KEY_A,false},{'b',KEY_B,false},{'f',KEY_F,false},
		{'l',KEY_L,false},{'s',KEY_S,false},{'t',KEY_T,false},
		{'z',KEY_Z,false},{'Q',KEY_Q,true},
		{'0',KEY_0,false},{'7',KEY_7,false},{'_',KEY_MINUS,true},
		{':',KEY_SEMICOLON,true},{'?',KEY_SLASH,true},{'\\',KEY_BACKSLASH,false},
	};
	size_t selection=DESKTOP_SHELL_KEYBOARD_NO_INDEX;
	uint32_t keycode=0;
	char value=0;
	bool shift=false;
	for(size_t index=0;index<sizeof(key_cases)/sizeof(key_cases[0]);index++){
		const struct key_case*test=&key_cases[index];
		check(
			desktop_shell_keyboard_key_for_char(test->value,&keycode,&shift)&&
			keycode==test->keycode&&shift==test->shift,
			"on-screen keyboard maps ASCII labels to Linux evdev keycodes"
		);
		check(
			desktop_shell_keyboard_char_for_key(test->keycode,test->shift,&value)&&
			value==test->value,
			"Linux evdev keycodes map back to the requested ASCII character"
		);
	}
	check(!desktop_shell_keyboard_key_for_char('\x01',&keycode,&shift),
		"on-screen keyboard rejects unsupported control characters");
	check(!desktop_shell_keyboard_char_for_key(KEY_ESC,false,&value),
		"non-printable Linux evdev keys are rejected");
	check(desktop_shell_keyboard_key_for_label("l",&keycode,&shift)&&
		keycode==KEY_L&&!shift,
		"on-screen keyboard accepts a single-character key label");
	check(!desktop_shell_keyboard_key_for_label("1#",&keycode,&shift)&&
		!desktop_shell_keyboard_key_for_label("ABC",&keycode,&shift)&&
		!desktop_shell_keyboard_key_for_label("abc",&keycode,&shift),
		"on-screen keyboard rejects layout selector labels");
	selection=desktop_shell_keyboard_grid_move(
		selection,10,3,DESKTOP_SHELL_KEYBOARD_GRID_ROW_MAJOR,
		DESKTOP_SHELL_KEYBOARD_GRID_RIGHT
	);
	check(selection==0,"row-major keyboard navigation selects the first item on forward entry");
	selection=desktop_shell_keyboard_grid_move(
		selection,10,3,DESKTOP_SHELL_KEYBOARD_GRID_ROW_MAJOR,
		DESKTOP_SHELL_KEYBOARD_GRID_LEFT
	);
	check(selection==9,"row-major keyboard navigation wraps horizontal movement");
	selection=desktop_shell_keyboard_grid_move(
		1,10,3,DESKTOP_SHELL_KEYBOARD_GRID_ROW_MAJOR,
		DESKTOP_SHELL_KEYBOARD_GRID_UP
	);
	check(selection==7,"row-major keyboard navigation preserves columns across an incomplete final row");
	selection=desktop_shell_keyboard_grid_move(
		7,10,3,DESKTOP_SHELL_KEYBOARD_GRID_ROW_MAJOR,
		DESKTOP_SHELL_KEYBOARD_GRID_DOWN
	);
	check(selection==1,"row-major keyboard navigation wraps vertical movement to the first row");
	selection=desktop_shell_keyboard_grid_move(
		0,10,3,DESKTOP_SHELL_KEYBOARD_GRID_COLUMN_MAJOR,
		DESKTOP_SHELL_KEYBOARD_GRID_UP
	);
	check(selection==9,"column-major keyboard navigation wraps movement in storage order");
	selection=desktop_shell_keyboard_grid_move(
		1,10,3,DESKTOP_SHELL_KEYBOARD_GRID_COLUMN_MAJOR,
		DESKTOP_SHELL_KEYBOARD_GRID_RIGHT
	);
	check(selection==4,"column-major keyboard navigation preserves rows across columns");
	selection=desktop_shell_keyboard_grid_move(
		7,10,3,DESKTOP_SHELL_KEYBOARD_GRID_COLUMN_MAJOR,
		DESKTOP_SHELL_KEYBOARD_GRID_RIGHT
	);
	check(selection==1,"column-major keyboard navigation wraps across an incomplete final column");
	selection=desktop_shell_keyboard_grid_move(
		0,0,0,DESKTOP_SHELL_KEYBOARD_GRID_ROW_MAJOR,
		DESKTOP_SHELL_KEYBOARD_GRID_DOWN
	);
	check(selection==DESKTOP_SHELL_KEYBOARD_NO_INDEX,
		"keyboard navigation keeps an empty grid unselected");
}

static void test_controller_keyboard(void){
	desktop_shell_controller_action action;
	desktop_shell_controller_session session;
	desktop_shell_controller_profile invalid;
	const desktop_shell_controller_profile*profile=
		desktop_shell_controller_profile_default();
	controller_emitted=NULL;
	controller_emitted_index=DESKTOP_SHELL_KEYBOARD_NO_INDEX;
	check(desktop_shell_controller_profile_validate(profile)&&
		profile->columns==11&&profile->item_count==42&&
		profile->items[0].action==DESKTOP_SHELL_CONTROLLER_ITEM_KEY&&
		profile->items[41].action==DESKTOP_SHELL_CONTROLLER_ITEM_CANCEL,
		"controller profile validates data-driven layout, labels, and controls");
	check(desktop_shell_controller_columns(profile,800,160)==11&&
		desktop_shell_controller_columns(profile,320,160)==7&&
		desktop_shell_controller_columns(profile,180,320)==2,
		"controller keyboard chooses a bounded column count for landscape, narrow, and dense layouts");
	invalid=*profile;
	invalid.item_count=DESKTOP_SHELL_CONTROLLER_MAX_ITEMS+1U;
	check(!desktop_shell_controller_profile_validate(&invalid),
		"controller profile rejects layouts larger than the widget storage");
	invalid=*profile;
	invalid.columns=profile->item_count+1U;
	check(!desktop_shell_controller_profile_validate(&invalid),
		"controller profile rejects a column count beyond its item count");
	desktop_shell_controller_session_init(&session,profile);
	check(desktop_shell_controller_session_show(&session,42)&&session.visible&&
		session.target_window==42&&session.selected==0,
		"controller IME show establishes an authorized target and first focus");
	check(desktop_shell_controller_session_event(
		&session,DESKTOP_SHELL_CONTROLLER_RIGHT,true,controller_emit,NULL
	)&&session.selected==1,
		"controller IME D-pad movement changes the focused profile item");
	check(desktop_shell_controller_session_event(
		&session,DESKTOP_SHELL_CONTROLLER_ACTIVATE,true,controller_emit,NULL
	)&&controller_emitted==&profile->items[1]&&controller_emitted_index==1,
		"controller IME confirm emits the focused profile item to its target");
	controller_emitted=NULL;
	check(desktop_shell_controller_session_event(
		&session,DESKTOP_SHELL_CONTROLLER_BACKSPACE,true,controller_emit,NULL
	)&&!controller_emitted&&session.visible,
		"controller IME delete emits a target edit action without changing focus");
	check(desktop_shell_controller_session_event(
		&session,DESKTOP_SHELL_CONTROLLER_CANCEL,true,controller_emit,NULL
	)&&!session.visible&&!session.target_window,
		"controller IME cancel hides the surface and clears its target");
	check(!desktop_shell_controller_session_event(
		&session,DESKTOP_SHELL_CONTROLLER_ACTIVATE,false,controller_emit,NULL
	),"controller IME ignores a release after hide without target delivery");
	check(desktop_shell_controller_session_show(&session,43)&&
		session.selected==0&&session.target_window==43,
		"controller IME show restores first focus after a cancelled session");
	check(desktop_shell_controller_action_for_key(
		BTN_DPAD_LEFT,&action)&&action==DESKTOP_SHELL_CONTROLLER_LEFT,
		"gamepad left selects the previous on-screen key");
	check(desktop_shell_controller_action_for_key(
		BTN_DPAD_RIGHT,&action)&&action==DESKTOP_SHELL_CONTROLLER_RIGHT,
		"gamepad right selects the next on-screen key");
	check(desktop_shell_controller_action_for_key(
		BTN_SOUTH,&action)&&action==DESKTOP_SHELL_CONTROLLER_ACTIVATE,
		"gamepad confirm activates the selected key");
	check(desktop_shell_controller_action_for_key(
		BTN_EAST,&action)&&action==DESKTOP_SHELL_CONTROLLER_BACKSPACE,
		"gamepad back removes one character");
	check(desktop_shell_controller_action_for_key(
		BTN_START,&action)&&action==DESKTOP_SHELL_CONTROLLER_CANCEL,
		"gamepad start cancels the keyboard");
	check(!desktop_shell_controller_action_for_key(KEY_A,&action)&&
		action==DESKTOP_SHELL_CONTROLLER_NONE,
		"ordinary keyboard keys are rejected by the gamepad map");
	check(!desktop_shell_controller_action_for_key(BTN_TL,&action),
		"shoulder buttons do not inject text into the keyboard");
	check(desktop_shell_controller_action_for_key(
		BTN_NORTH,&action)&&action==DESKTOP_SHELL_CONTROLLER_ACTIVATE,
		"the second confirm face button activates the selected key");
}

static void test_controller_ime_observer(void){
	const desktop_shell_controller_profile*profile=
		desktop_shell_controller_profile_default();
	shell_ime ime={
		.controller=true,.visible=true,.target_window=77,.dpi=320,
		.controller_profile=profile,
	};
	struct controller_key_sink sink={0};
	lv_area_t area;
	desktop_shell_controller_session_init(&ime.controller_session,profile);
	check(desktop_shell_controller_session_show(&ime.controller_session,77),
		"controller IME observer test starts a live target session");
	gui_wm_client_test_set_send_key_hook(controller_key_hook,&sink);
	shell_ime_controller_test_event(&ime,BTN_DPAD_RIGHT,1,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	shell_ime_controller_test_event(&ime,BTN_DPAD_RIGHT,0,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	shell_ime_controller_test_event(&ime,BTN_SOUTH,1,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	shell_ime_controller_test_event(&ime,BTN_SOUTH,0,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	check(sink.count==2&&sink.records[0].target==77&&sink.records[0].code==KEY_W&&
		sink.records[0].pressed&&sink.records[1].code==KEY_W&&!sink.records[1].pressed,
		"real controller observer maps D-pad focus and confirm to the selected key");
	shell_ime_controller_test_event(&ime,KEY_A,1,WINDOW_INPUT_SOURCE_KEYBOARD);
	shell_ime_controller_test_event(&ime,KEY_A,0,WINDOW_INPUT_SOURCE_KEYBOARD);
	check(sink.count==4&&sink.records[2].code==KEY_A&&sink.records[2].pressed&&
		sink.records[3].code==KEY_A&&!sink.records[3].pressed,
		"controller IME forwards physical keyboard press and release to its target");
	check(shell_ime_controller_test_select(&ime,33),
		"observer test selects Shift through the production selection state");
	shell_ime_controller_test_event(&ime,BTN_SOUTH,1,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	shell_ime_controller_test_event(&ime,BTN_SOUTH,0,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	check(shell_ime_controller_test_select(&ime,0),
		"observer test selects a letter after Shift");
	shell_ime_controller_test_event(&ime,BTN_SOUTH,1,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	shell_ime_controller_test_event(&ime,BTN_SOUTH,0,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	check(sink.count==8&&sink.records[4].code==KEY_LEFTSHIFT&&
		sink.records[5].code==KEY_Q&&sink.records[5].pressed&&
		sink.records[6].code==KEY_Q&&!sink.records[6].pressed&&
		sink.records[7].code==KEY_LEFTSHIFT&&!sink.records[7].pressed,
		"observer Shift emits the complete modifier and letter sequence");
	check(shell_ime_controller_test_select(&ime,34),
		"observer test selects Symbols through the production selection state");
	shell_ime_controller_test_event(&ime,BTN_SOUTH,1,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	shell_ime_controller_test_event(&ime,BTN_SOUTH,0,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	check(shell_ime_controller_test_select(&ime,0),
		"observer test selects the first symbol after Symbols");
	shell_ime_controller_test_event(&ime,BTN_SOUTH,1,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	shell_ime_controller_test_event(&ime,BTN_SOUTH,0,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	check(sink.count==10&&sink.records[8].code==KEY_1&&sink.records[8].pressed&&
		sink.records[9].code==KEY_1&&!sink.records[9].pressed,
		"observer Symbols emits the alternate key sequence");
	check(shell_ime_controller_test_select(&ime,38),
		"observer test selects Delete through the production selection state");
	shell_ime_controller_test_event(&ime,BTN_SOUTH,1,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	shell_ime_controller_test_event(&ime,BTN_SOUTH,0,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	check(sink.count==12&&sink.records[10].code==KEY_BACKSPACE&&
		sink.records[11].code==KEY_BACKSPACE&&!sink.records[11].pressed,
		"observer Delete emits a complete backspace sequence");
	check(shell_ime_controller_test_select(&ime,39),
		"observer test selects Enter through the production selection state");
	shell_ime_controller_test_event(&ime,BTN_SOUTH,1,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	shell_ime_controller_test_event(&ime,BTN_SOUTH,0,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	check(sink.count==14&&sink.records[12].code==KEY_ENTER&&
		sink.records[13].code==KEY_ENTER&&!sink.records[13].pressed,
		"observer Enter emits a complete enter sequence");
	check(shell_ime_controller_test_select(&ime,41)&&
		shell_ime_controller_test_geometry(&ime,180,320)&&ime.columns==2&&
		ime.rows==21&&ime.controller_session.selected==41,
		"controller relayout keeps the selected item and scrolls a narrow portrait grid");
	check(shell_ime_controller_test_geometry(&ime,800,320)&&ime.columns==9&&
		ime.rows==5&&ime.controller_session.selected==41,
		"controller relayout recomputes columns and preserves selection after rotation");
	check(aux_lv_init()==0&&shell_ime_controller_test_build(&ime,180,320),
		"observer test builds the real narrow LVGL controller grid");
	check(shell_ime_controller_test_select(&ime,0),
		"observer test starts the real grid at the first visible key");
	for(unsigned step=0;step<20;step++){
		shell_ime_controller_test_event(&ime,BTN_DPAD_DOWN,1,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
		shell_ime_controller_test_event(&ime,BTN_DPAD_DOWN,0,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	}
	shell_ime_controller_test_event(&ime,BTN_DPAD_RIGHT,1,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	shell_ime_controller_test_event(&ime,BTN_DPAD_RIGHT,0,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	lv_obj_update_layout(ime.test_screen);
	lv_obj_get_coords(ime.keys[41],&area);
	check(ime.selected==41&&ime.controller_session.selected==41&&
		lv_obj_has_state(ime.keys[41],LV_STATE_FOCUSED)&&
		area.y1>=lv_obj_get_y(ime.test_screen)&&
		area.y2<lv_obj_get_y(ime.test_screen)+(int32_t)lv_obj_get_height(ime.test_screen)&&
		shell_ime_controller_test_scroll_y(&ime)>0,
		"production D-pad focus follows the visible off-screen LVGL key");
	check(shell_ime_controller_test_geometry(&ime,800,320)&&
		ime.controller_session.selected==41&&ime.selected==41,
		"real grid relayout preserves the D-pad selection after rotation");
	shell_ime_controller_test_event(&ime,BTN_DPAD_RIGHT,1,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	shell_ime_controller_test_focus_lost(&ime);
	shell_ime_controller_test_event(&ime,BTN_DPAD_RIGHT,0,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	check(sink.count==14&&!ime.visible&&!ime.target_window,
		"focus loss neutralizes a held key and hides the controller IME");
	check(shell_ime_controller_test_show(&ime,99)&&
		shell_ime_controller_test_select(&ime,0),
		"observer test replaces the authorized target after hide");
	shell_ime_controller_test_event(&ime,BTN_SOUTH,1,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	shell_ime_controller_test_event(&ime,BTN_SOUTH,0,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	check(sink.count==16&&sink.records[14].target==99&&
		sink.records[15].target==99,
		"observer delivery follows the replaced target");
	shell_ime_controller_test_event(&ime,BTN_WEST,1,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	shell_ime_controller_test_event(&ime,BTN_WEST,0,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
	check(!ime.visible&&!ime.target_window,
		"observer Cancel hides the IME and clears its target");
	{
		size_t before=sink.count;
		shell_ime_controller_test_event(&ime,BTN_SOUTH,1,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
		shell_ime_controller_test_event(&ime,BTN_SOUTH,0,WINDOW_INPUT_SOURCE_REMOTE_CONTROL);
		check(sink.count==before,
			"observer events after Cancel cannot deliver to a hidden target");
	}
	gui_wm_client_test_set_send_key_hook(NULL,NULL);
	shell_ime_controller_test_destroy(&ime);
}

static void test_ime_status_retry(void){
	uint32_t pending=1U<<4;
	uint64_t retry_after;
	check_named(shell_ime_status_due(true,&pending,1U<<4,0,100)&&!pending,
		"a watched IME change is consumed before its property read");
	retry_after=shell_ime_status_retry_after(100);
	check_named(retry_after==200&&!shell_ime_status_due(
		true,&pending,1U<<4,retry_after,199
	),"a failed watched read waits for its retry deadline");
	check_named(shell_ime_status_due(true,&pending,1U<<4,retry_after,200),
		"a failed watched read retries at its deadline");
	check_named(shell_ime_status_due(false,NULL,0,0,100),
		"an unwatched IME poll runs when no retry is pending");
	check_named(!shell_ime_status_due(false,NULL,0,200,199),
		"an unwatched IME poll respects its retry deadline");
}

static void test_ime_status_value(ipcbus_writer*writer){
	ipcbus_writer_init(writer,NULL,0);
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"id");ipcbus_write_int(writer,7);
	ipcbus_write_key(writer,"birth");ipcbus_write_int(writer,9);
	ipcbus_write_key(writer,"visible");ipcbus_write_bool(writer,true);
	ipcbus_write_key(writer,"touch");ipcbus_write_bool(writer,true);
	ipcbus_write_key(writer,"field");ipcbus_write_bool(writer,true);
	ipcbus_write_key(writer,"keyboard");ipcbus_write_bool(writer,false);
	ipcbus_write_map_end(writer);
}

static void test_ime_status_fetch(void){
	char path[64];
	ipcbus_writer writer;
	gui_wm_ime_status status={0};
	uint32_t pending=1U<<4;
	uint64_t retry_after=0;
	int owner,property=-1;

	snprintf(path,sizeof(path),"/test/desktop-shell-ime-%ld",(long)getpid());
	owner=ipcbus_create();
	check_named(owner>=0,"open a delayed IME status property owner");
	if(owner<0)return;
	check_named(shell_ime_status_fetch(
		true,&pending,1U<<4,&retry_after,100,
		shell_ime_status_read,path,&status
	)<0&&!pending&&retry_after==200,
		"a missing watched IME property schedules a bounded retry");
	test_ime_status_value(&writer);
	property=ipcbus_create_property_writer(
		owner,path,"ImeStatus",IPCBUS_PROP_READONLY,&writer,NULL,NULL
	);
	ipcbus_writer_fini(&writer);
	check_named(property>=0,"publish the delayed IME status property");
	if(property>=0)check_named(shell_ime_status_fetch(
		true,&pending,1U<<4,&retry_after,150,
		shell_ime_status_read,path,&status
	)==0&&retry_after==200,
		"the production IME status read does not retry before its deadline");
	if(property>=0)check_named(shell_ime_status_fetch(
		true,&pending,1U<<4,&retry_after,200,
		shell_ime_status_read,path,&status
	)==1&&retry_after==0&&status.visible&&status.window_id==7,
		"the delayed IME property updates status at the retry deadline");
	if(property>=0)(void)ipcbus_close(property);
	(void)ipcbus_destroy(owner);
}

int main(void){
	test_mobile_navigation();
	test_mobile_production_path();
	test_radio_policy();
	test_axis_navigation();
	test_mobile_launch_refresh();
	test_registry_launch_identity();
	test_car_layout();
	test_input_options();
	test_touchpad();
	test_shade_flick();
	test_closed_shade();
	test_desktop_list();
	test_desktop_tabs();
	test_launcher_apps();
	test_launcher_entries();
	test_ff_desktop_name();
	test_launcher_pages();
	test_desktop_shortcuts();
	test_keyboard_grid();
	test_controller_keyboard();
	test_controller_ime_observer();
	test_ime_status_retry();
	test_ime_status_fetch();
	if(failures){
		printf("desktop-shell selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("desktop-shell selftest: all checks passed");
	return 0;
}
