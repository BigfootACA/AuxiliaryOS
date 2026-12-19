/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../handheld-shell.h"
#include<errno.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<string.h>

static unsigned failures;
static unsigned checks;

static void check(bool condition,const char*message){
	checks++;
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

typedef struct pause_fixture{
	unsigned calls;
	uint32_t generation;
	bool fail;
}pause_fixture;

typedef struct restore_fixture{
	unsigned calls;
	uint32_t generation;
	uint32_t focus;
	uint32_t view;
	bool fail;
}restore_fixture;

typedef struct rollback_fixture{
	unsigned calls;
	uint32_t generation;
	bool fail;
}rollback_fixture;

typedef struct focus_fixture{
	uint64_t now_ms;
	uint64_t waited_ms[2];
	unsigned waits;
	unsigned queries;
	bool found;
	bool focused;
	bool focus_after_second_wait;
	bool interrupt_first_wait;
	bool interrupt_after_deadline;
}focus_fixture;

static uint64_t focus_now(void*opaque){
	return ((focus_fixture*)opaque)->now_ms;
}

static int focus_window(
	void*opaque,uint32_t id,uint64_t birth,bool*found,bool*focused
){
	focus_fixture*fixture=opaque;
	fixture->queries++;
	if(id!=7||birth!=9){errno=ENOENT;return -1;}
	*found=fixture->found;
	*focused=fixture->focused;
	return 0;
}

static int focus_wait(void*opaque,uint64_t timeout_ms){
	focus_fixture*fixture=opaque;
	fixture->waits++;
	if(fixture->waits<=2)fixture->waited_ms[fixture->waits-1U]=timeout_ms;
	if(fixture->interrupt_first_wait&&fixture->waits==1){
		errno=EINTR;
		return -1;
	}
	if(fixture->focus_after_second_wait){
		fixture->now_ms+=50;
		if(fixture->waits==2)fixture->focused=true;
		return 0;
	}
	fixture->now_ms+=timeout_ms;
	if(fixture->interrupt_after_deadline&&fixture->waits>1){
		errno=EINTR;
		return -1;
	}
	return 0;
}

static void test_focus_wait(void){
	static const desktop_shell_handheld_focus_wait_ops ops={
		.now_ms=focus_now,.window_state=focus_window,.wait_event=focus_wait,
	};
	focus_fixture fixture={
		.now_ms=100,.found=true,.focus_after_second_wait=true,
	};
	check(desktop_shell_handheld_wait_focus(&ops,&fixture,7,9,250)==0&&
		fixture.waits==2&&fixture.waited_ms[0]==250&&
		fixture.waited_ms[1]==200,
		"focus wait wakes on a WM event before its deadline");
	fixture=(focus_fixture){
		.now_ms=100,.found=true,.focus_after_second_wait=true,
		.interrupt_first_wait=true,
	};
	check(desktop_shell_handheld_wait_focus(&ops,&fixture,7,9,250)==0&&
		fixture.waits==2&&fixture.waited_ms[0]==250&&
		fixture.waited_ms[1]==250,
		"focus wait retries an interrupted WM poll before its deadline");
	fixture=(focus_fixture){
		.now_ms=100,.found=true,.interrupt_after_deadline=true,
	};
	errno=0;
	check(desktop_shell_handheld_wait_focus(&ops,&fixture,7,9,250)<0&&
		errno==ETIMEDOUT&&fixture.waits==1&&fixture.waited_ms[0]==250,
		"focus wait times out when the window never receives focus");
}

__attribute__((weak)) int desktop_shell_handheld_pause_validate(
	int lifecycle_result,bool target_gone,bool paused,int32_t owner_pid,
	bool stopped,uint32_t generation,
	desktop_shell_handheld_pause_fn rollback,void*opaque
){
	(void)target_gone;(void)paused;(void)owner_pid;(void)stopped;
	(void)generation;(void)rollback;(void)opaque;
	if(lifecycle_result<0)return -1;
	errno=EIO;
	return -1;
}

__attribute__((weak)) bool desktop_shell_handheld_paused_key_allowed(
	const desktop_shell_handheld*handheld,uint16_t code
){
	(void)handheld;(void)code;
	return true;
}

static int restore_context(
	void*opaque,uint32_t generation,uint32_t focus,uint32_t view
){
	restore_fixture*fixture=opaque;
	fixture->calls++;
	fixture->generation=generation;
	fixture->focus=focus;
	fixture->view=view;
	if(fixture->fail){errno=EIO;return -1;}
	return 0;
}

static int pause_ui(void*opaque,uint32_t generation){
	pause_fixture*fixture=opaque;
	fixture->calls++;
	fixture->generation=generation;
	if(fixture->fail){errno=EIO;return -1;}
	return 0;
}

static int rollback_pause(void*opaque,uint32_t generation){
	rollback_fixture*fixture=opaque;
	fixture->calls++;
	fixture->generation=generation;
	if(fixture->fail){errno=EIO;return -1;}
	return 0;
}

static void test_pause_rollback(void){
	rollback_fixture fixture={0};
	errno=EACCES;
	check(desktop_shell_handheld_pause_validate(
		-1,false,true,42,false,7,rollback_pause,&fixture)<0&&
		errno==EACCES&&fixture.calls==0,
		"a rejected lifecycle call does not send a compensating resume");
	errno=0;
	check(desktop_shell_handheld_pause_validate(
		0,false,true,42,false,7,rollback_pause,&fixture)<0&&
		errno==EIO&&fixture.calls==1&&fixture.generation==8,
		"an accepted pause that is not stopped is rolled back immediately");
	check(desktop_shell_handheld_pause_validate(
		0,true,true,42,false,9,rollback_pause,&fixture)<0&&
		fixture.calls==1,
		"a gone target fails closed without trying to resume a new target");
	check(desktop_shell_handheld_pause_validate(
		0,false,true,42,true,10,rollback_pause,&fixture)==0&&
		fixture.calls==1,
		"a validated stopped target keeps the pause lease");
}

static void test_init_and_mapping(void){
	desktop_shell_handheld handheld;
	desktop_shell_handheld_event event;
	errno=0;
	check(desktop_shell_handheld_init(&handheld,1280,720,true,true)==0&&
		desktop_shell_handheld_is_fullscreen(&handheld)&&handheld.touch_secondary,
		"landscape handheld input is fullscreen with touch as secondary input");
	check(desktop_shell_handheld_init(&handheld,720,1280,true,true)<0&&errno==EINVAL,
		"portrait output is rejected instead of silently rotating the shell");
	check(desktop_shell_handheld_init(&handheld,1280,720,false,true)<0&&errno==EINVAL,
		"a handheld without a gamepad is rejected");
	check(desktop_shell_handheld_map_input(
		&handheld,EV_KEY,BTN_DPAD_LEFT,1,&event)>0&&
		event.action==DESKTOP_SHELL_HANDHELD_ACTION_FOCUS_LEFT&&event.pressed,
		"D-pad left maps to semantic focus movement");
	check(desktop_shell_handheld_map_input(
		&handheld,EV_KEY,BTN_SOUTH,1,&event)>0&&
		event.action==DESKTOP_SHELL_HANDHELD_ACTION_ACTIVATE,
		"the south face button activates the focused control");
	check(desktop_shell_handheld_map_input(
		&handheld,EV_KEY,BTN_START,1,&event)>0&&
		event.action==DESKTOP_SHELL_HANDHELD_ACTION_PAUSE,
		"the start button is reserved for in-game pause");
	check(desktop_shell_handheld_map_input(
		&handheld,EV_KEY,KEY_VOLUMEUP,1,&event)==0&&
		event.action==DESKTOP_SHELL_HANDHELD_ACTION_NONE,
		"volume keys are unsupported without an audio consumer");
	check(desktop_shell_handheld_map_input(
		&handheld,EV_KEY,KEY_VOLUMEDOWN,1,&event)==0&&
		event.action==DESKTOP_SHELL_HANDHELD_ACTION_NONE,
		"volume down is not claimed by the shell");
	check(desktop_shell_handheld_map_input(
		&handheld,EV_ABS,ABS_HAT0Y,-1,&event)>0&&
		event.action==DESKTOP_SHELL_HANDHELD_ACTION_FOCUS_UP,
		"negative hat Y maps to focus up");
	check(desktop_shell_handheld_map_input(
		&handheld,EV_ABS,ABS_RX,1234,&event)>0&&
		event.action==DESKTOP_SHELL_HANDHELD_ACTION_ANALOG&&event.value==1234,
		"analog axes preserve their raw Linux value");
	check(desktop_shell_handheld_map_input(
		&handheld,EV_KEY,BTN_TL,2,&event)>0&&event.value==2&&
		event.type==EV_KEY&&event.code==BTN_TL&&
		event.action==DESKTOP_SHELL_HANDHELD_ACTION_SHOULDER_LEFT,
		"left shoulder repeat retains its raw evdev value");
	check(desktop_shell_handheld_map_input(
		&handheld,EV_KEY,BTN_TR2,0,&event)>0&&!event.pressed&&
		event.action==DESKTOP_SHELL_HANDHELD_ACTION_TRIGGER_RIGHT,
		"right trigger release is preserved");
	check(desktop_shell_handheld_map_input(
		&handheld,EV_ABS,ABS_Z,8192,&event)>0&&event.value==8192,
		"left trigger axis keeps its raw evdev value");
	check(desktop_shell_handheld_map_input(
		&handheld,EV_ABS,ABS_RZ,0,&event)>0&&event.value==0,
		"right trigger axis neutral value is preserved");
	check(desktop_shell_handheld_map_input(
		&handheld,EV_KEY,BTN_THUMBL,1,&event)>0&&event.code==BTN_THUMBL&&
		event.action==DESKTOP_SHELL_HANDHELD_ACTION_STICK_LEFT,
		"left stick click keeps its Linux button identity");
	check(desktop_shell_handheld_map_input(
		&handheld,EV_REL,REL_X,1,&event)==0&&
		event.action==DESKTOP_SHELL_HANDHELD_ACTION_NONE,
		"pointer relative motion is not mistaken for a gamepad axis");
	errno=0;
	check(desktop_shell_handheld_map_input(
		&handheld,EV_KEY,BTN_SOUTH,3,&event)<0&&errno==EINVAL,
		"invalid key values are rejected");
}

static void test_lifecycle(void){
	desktop_shell_handheld handheld;
	pause_fixture fixture={0};
	restore_fixture restored={0};
	check(desktop_shell_handheld_init(&handheld,1920,1080,true,false)==0,
		"lifecycle fixture initializes");
	fixture.fail=true;
	errno=0;
	check(desktop_shell_handheld_pause(&handheld,pause_ui,&fixture)<0&&
		errno==EIO&&handheld.phase==DESKTOP_SHELL_HANDHELD_ACTIVE&&fixture.calls==1&&
		handheld.input_generation==1&&handheld.pause_generation==0,
		"pause callback failure leaves phase and input generation unchanged");
	fixture.fail=false;
	check(desktop_shell_handheld_pause(&handheld,pause_ui,&fixture)==0&&
		handheld.phase==DESKTOP_SHELL_HANDHELD_PAUSED&&fixture.generation==
		handheld.pause_generation,
		"pause runs the shell UI callback before entering paused");
	check(desktop_shell_handheld_pause(&handheld,pause_ui,&fixture)==0&&
		fixture.calls==2,
		"repeated pause is idempotent without another callback");
	check(desktop_shell_handheld_save_context(&handheld,42,2)==0&&
		handheld.saved_focus==42&&handheld.saved_view==2,
		"pause keeps focused window and shell view for UI restore");
	restored.fail=true;
	errno=0;
	check(desktop_shell_handheld_resume(&handheld,NULL,NULL)<0&&errno==EINVAL&&
		handheld.phase==DESKTOP_SHELL_HANDHELD_PAUSED,
		"resume without a restore callback fails closed");
	check(desktop_shell_handheld_resume(&handheld,restore_context,&restored)<0&&
		errno==EIO&&handheld.phase==DESKTOP_SHELL_HANDHELD_PAUSED&&
		handheld.input_generation==handheld.pause_generation,
		"failed restore leaves paused state and generation unchanged");
	restored.fail=false;
	check(desktop_shell_handheld_resume(&handheld,restore_context,&restored)==0&&
		handheld.phase==DESKTOP_SHELL_HANDHELD_ACTIVE&&
		handheld.input_generation!=handheld.pause_generation&&
		restored.focus==42&&restored.view==2&&
		restored.generation==handheld.input_generation,
		"resume restores focused window and view before publishing a new generation");
	check(!desktop_shell_handheld_shell_gestures_allowed(&handheld,true)&&
		desktop_shell_handheld_shell_gestures_allowed(&handheld,false),
		"shell gestures stay disabled for a focused game and enabled on shell views");
	handheld.phase=DESKTOP_SHELL_HANDHELD_PAUSED;
	check(!desktop_shell_handheld_paused_key_allowed(&handheld,BTN_DPAD_LEFT)&&
		!desktop_shell_handheld_paused_key_allowed(&handheld,BTN_EAST)&&
		!desktop_shell_handheld_paused_key_allowed(&handheld,BTN_SOUTH),
		"paused overlay blocks D-pad, Back and face keys from the app");
	check(desktop_shell_handheld_paused_key_allowed(&handheld,BTN_START)&&
		desktop_shell_handheld_paused_key_allowed(&handheld,KEY_PAUSE),
		"paused overlay keeps only pause/resume keys actionable");
}

static void test_input_routes(void){
	desktop_shell_handheld handheld;
	desktop_shell_handheld no_touch;
	desktop_shell_handheld_event event;
	desktop_shell_handheld_route route;
	check(desktop_shell_handheld_init(&handheld,1280,720,true,true)==0,
		"route fixture initializes");
	check(desktop_shell_handheld_route_input(
		&handheld,EV_KEY,BTN_TL,2,true,false,true,&route,&event
	)==0&&route==DESKTOP_SHELL_HANDHELD_ROUTE_WINDOW&&event.code==BTN_TL&&
		event.type==EV_KEY&&event.value==2,
		"focused application gets raw controller identity and repeat events");
	check(desktop_shell_handheld_route_input(
		&handheld,EV_KEY,BTN_DPAD_LEFT,1,true,false,true,&route,&event
	)==0&&route==DESKTOP_SHELL_HANDHELD_ROUTE_WINDOW&&
		event.code==BTN_DPAD_LEFT,
		"focused application receives D-pad navigation instead of shell focus");
	check(desktop_shell_handheld_route_input(
		&handheld,EV_KEY,BTN_SOUTH,1,true,false,true,&route,&event
	)==0&&route==DESKTOP_SHELL_HANDHELD_ROUTE_WINDOW&&
		event.code==BTN_SOUTH,
		"focused application receives the face button instead of shell activation");
	check(desktop_shell_handheld_route_input(
		&handheld,EV_KEY,BTN_DPAD_LEFT,1,true,false,false,&route,&event
	)==0&&route==DESKTOP_SHELL_HANDHELD_ROUTE_SHELL,
		"D-pad navigation remains a shell action without an application focus");
	check(desktop_shell_handheld_route_input(
		&handheld,EV_KEY,BTN_START,1,true,false,true,&route,&event
	)==0&&route==DESKTOP_SHELL_HANDHELD_ROUTE_SHELL,
		"trusted pause stays with the shell while a game has focus");
	check(desktop_shell_handheld_route_input(
		&handheld,EV_KEY,KEY_VOLUMEUP,1,true,false,true,&route,&event
	)==0&&route==DESKTOP_SHELL_HANDHELD_ROUTE_DROP,
		"unsupported volume input is dropped instead of reaching an application");
	check(desktop_shell_handheld_route_input(
		&handheld,EV_KEY,KEY_POWER,1,true,false,true,&route,&event
	)==0&&route==DESKTOP_SHELL_HANDHELD_ROUTE_DROP,
		"power input is left to the power service instead of this shell");
	check(desktop_shell_handheld_route_input(
		&handheld,EV_ABS,ABS_MT_POSITION_X,123,true,true,true,&route,&event
	)==0&&route==DESKTOP_SHELL_HANDHELD_ROUTE_WINDOW&&
		event.type==EV_ABS&&event.code==ABS_MT_POSITION_X&&event.value==123&&
		!desktop_shell_handheld_shell_gestures_allowed(&handheld,true),
		"touch coordinates route to the focused game without shell pointer clicks");
	check(desktop_shell_handheld_route_input(
		&handheld,EV_ABS,ABS_MT_POSITION_X,123,true,true,false,&route,&event
	)==0&&route==DESKTOP_SHELL_HANDHELD_ROUTE_POINTER,
		"touch remains secondary shell navigation outside a game");
	check(desktop_shell_handheld_init(&no_touch,1280,720,true,false)==0&&
		desktop_shell_handheld_route_input(
			&no_touch,EV_ABS,ABS_MT_POSITION_X,123,false,true,true,&route,&event
		)==0&&route==DESKTOP_SHELL_HANDHELD_ROUTE_DROP,
		"touch input is dropped when the handheld profile disables touch");
	check(desktop_shell_handheld_route_input(
		&handheld,EV_KEY,BTN_TL,0,true,false,true,&route,&event
	)==0&&route==DESKTOP_SHELL_HANDHELD_ROUTE_WINDOW&&event.value==0,
		"controller button neutral values reach the focused application");
	check(desktop_shell_handheld_set_controller(&handheld,false)==0&&
		!handheld.controller_connected&&
		desktop_shell_handheld_shell_gestures_allowed(&handheld,false)&&
		desktop_shell_handheld_route_input(
			&handheld,EV_KEY,BTN_SOUTH,1,true,false,true,&route,&event
		)==0&&route==DESKTOP_SHELL_HANDHELD_ROUTE_DROP,
		"disconnect drops stale controller input and invalidates its gesture state");
	check(desktop_shell_handheld_set_controller(&handheld,true)==0&&
		desktop_shell_handheld_route_input(
			&handheld,EV_KEY,BTN_SOUTH,1,true,false,false,&route,&event
		)==0&&route==DESKTOP_SHELL_HANDHELD_ROUTE_SHELL,
		"controller reconnect restores physical focus navigation");
}

static void test_profiles(void){
	desktop_shell_handheld handheld;
	check(desktop_shell_handheld_init(&handheld,1280,720,true,true)==0,
		"profile fixture initializes");
	check(desktop_shell_handheld_set_profile(
		&handheld,DESKTOP_SHELL_HANDHELD_PROFILE_PERFORMANCE,
		DESKTOP_SHELL_HANDHELD_PROFILE_BALANCED
	)==0&&handheld.requested_profile==DESKTOP_SHELL_HANDHELD_PROFILE_PERFORMANCE&&
		handheld.effective_profile==DESKTOP_SHELL_HANDHELD_PROFILE_BALANCED,
		"thermal policy clamps performance to the effective profile");
	errno=0;
	check(desktop_shell_handheld_set_profile(&handheld,99,
		DESKTOP_SHELL_HANDHELD_PROFILE_BALANCED)<0&&errno==EINVAL,
		"unknown power profiles are rejected");
}

static void test_policy_edges(void){
	desktop_shell_handheld handheld;
	check(desktop_shell_handheld_init(&handheld,1280,720,true,true)==0,
		"policy fixture initializes in landscape");
	check(desktop_shell_handheld_is_press_edge(1)&&
		!desktop_shell_handheld_is_press_edge(2)&&
		!desktop_shell_handheld_is_press_edge(0),
		"reserved actions ignore evdev repeat and release values");
	check(desktop_shell_handheld_is_touch_code(EV_KEY,BTN_TOUCH)&&
		desktop_shell_handheld_is_touch_code(EV_ABS,ABS_MT_POSITION_X)&&
		desktop_shell_handheld_is_touch_code(EV_SYN,SYN_REPORT)&&
		!desktop_shell_handheld_is_touch_code(EV_KEY,KEY_POWER)&&
		!desktop_shell_handheld_is_touch_code(EV_KEY,KEY_VOLUMEUP),
		"touchscreen side keys remain shell keys");
	check(desktop_shell_handheld_input_target(42,7)==42&&
		desktop_shell_handheld_input_target(0,7)==7,
		"raw input follows the current focused modal leaf");
	handheld.phase=DESKTOP_SHELL_HANDHELD_PAUSED;
	handheld.input_generation=9;
	handheld.pause_generation=9;
	handheld.saved_focus=42;
	check(desktop_shell_handheld_cancel_overlay(&handheld)==0&&
		handheld.phase==DESKTOP_SHELL_HANDHELD_ACTIVE&&
		handheld.input_generation==10&&handheld.pause_generation==0&&
		!handheld.saved_focus,
		"Home/tasks cancellation returns a paused shell to usable active state");
	check(desktop_shell_handheld_cancel_overlay(&handheld)==0&&
		handheld.phase==DESKTOP_SHELL_HANDHELD_ACTIVE,
		"cancelling an already active overlay is harmless");
}

int main(void){
	test_init_and_mapping();
	test_focus_wait();
	test_lifecycle();
	test_pause_rollback();
	test_input_routes();
	test_profiles();
	test_policy_edges();
	if(failures){
		printf("desktop-shell-handheld: %u passed, %u failed\n",checks-failures,failures);
		return 1;
	}
	printf("desktop-shell-handheld: %u passed, 0 failed\n",checks);
	return 0;
}
