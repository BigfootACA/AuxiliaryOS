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

typedef struct checkpoint_fixture{
	unsigned calls;
	uint32_t generation;
	const char*method;
	const char*channel;
	const char*contract;
	const char*phase;
	uint32_t revision;
	bool accepted;
	bool ack;
	bool fail;
}checkpoint_fixture;

typedef struct restore_fixture{
	unsigned calls;
	uint32_t generation;
	uint32_t focus;
	uint32_t view;
	bool fail;
}restore_fixture;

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

static int checkpoint(void*opaque,uint32_t generation){
	checkpoint_fixture*fixture=opaque;
	fixture->calls++;
	fixture->generation=generation;
	fixture->method="Checkpoint";
	fixture->channel="HandheldLifecycle";
	fixture->contract="ipcbus-v1";
	fixture->phase="paused";
	fixture->revision=generation;
	fixture->accepted=true;
	fixture->ack=true;
	if(fixture->fail){errno=EIO;return -1;}
	return 0;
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
		&handheld,EV_KEY,KEY_VOLUMEUP,1,&event)>0&&
		event.action==DESKTOP_SHELL_HANDHELD_ACTION_VOLUME_UP,
		"volume up is a shell-owned action");
	check(desktop_shell_handheld_map_input(
		&handheld,EV_KEY,KEY_VOLUMEDOWN,1,&event)>0&&
		event.action==DESKTOP_SHELL_HANDHELD_ACTION_VOLUME_DOWN,
		"volume down is a shell-owned action");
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
	checkpoint_fixture fixture={0};
	restore_fixture restored={0};
	check(desktop_shell_handheld_init(&handheld,1920,1080,true,false)==0,
		"lifecycle fixture initializes");
	fixture.fail=true;
	errno=0;
	check(desktop_shell_handheld_pause(&handheld,checkpoint,&fixture)<0&&
		errno==EIO&&handheld.phase==DESKTOP_SHELL_HANDHELD_ACTIVE&&fixture.calls==1&&
		handheld.input_generation==1&&handheld.checkpoint_generation==0,
		"checkpoint failure leaves phase and input generation unchanged");
	fixture.fail=false;
	check(desktop_shell_handheld_pause(&handheld,checkpoint,&fixture)==0&&
		handheld.phase==DESKTOP_SHELL_HANDHELD_PAUSED&&fixture.generation==
		handheld.checkpoint_generation&&fixture.accepted&&fixture.ack&&
		!strcmp(fixture.method,"Checkpoint")&&
		!strcmp(fixture.channel,"HandheldLifecycle")&&
		!strcmp(fixture.contract,"ipcbus-v1")&&
		!strcmp(fixture.phase,"paused")&&fixture.revision==fixture.generation,
		"pause uses the checkpoint method/channel contract before entering paused");
	check(desktop_shell_handheld_pause(&handheld,checkpoint,&fixture)==0&&
		fixture.calls==2,
		"repeated pause is idempotent without another checkpoint");
	{
		uint32_t generation=handheld.input_generation;
		check(desktop_shell_handheld_suspend(&handheld,checkpoint,&fixture)==0&&
			handheld.phase==DESKTOP_SHELL_HANDHELD_SUSPENDED&&
			fixture.calls==2&&handheld.input_generation==generation,
			"suspending a paused game reuses its checkpoint without a second pause edge");
	}
	check(desktop_shell_handheld_save_context(&handheld,42,2)==0&&
		handheld.saved_focus==42&&handheld.saved_view==2,
		"checkpoint keeps focused window and shell view");
	restored.fail=true;
	errno=0;
	check(desktop_shell_handheld_resume(&handheld,NULL,NULL)<0&&errno==EINVAL&&
		handheld.phase==DESKTOP_SHELL_HANDHELD_SUSPENDED,
		"resume without a restore callback fails closed");
	check(desktop_shell_handheld_resume(&handheld,restore_context,&restored)<0&&
		errno==EIO&&handheld.phase==DESKTOP_SHELL_HANDHELD_SUSPENDED&&
		handheld.input_generation==handheld.checkpoint_generation,
		"failed restore leaves suspended state and generation unchanged");
	restored.fail=false;
	check(desktop_shell_handheld_resume(&handheld,restore_context,&restored)==0&&
		handheld.phase==DESKTOP_SHELL_HANDHELD_ACTIVE&&
		handheld.input_generation!=handheld.checkpoint_generation&&
		restored.focus==42&&restored.view==2&&
		restored.generation==handheld.input_generation,
		"resume restores focused window and view before publishing a new generation");
	check(!desktop_shell_handheld_shell_gestures_allowed(&handheld,true)&&
		desktop_shell_handheld_shell_gestures_allowed(&handheld,false),
		"shell gestures stay disabled for a focused game and enabled on shell views");
	errno=0;
	check(desktop_shell_handheld_suspend(&handheld,NULL,NULL)<0&&errno==EINVAL&&
		handheld.phase==DESKTOP_SHELL_HANDHELD_ACTIVE,
		"suspend without a checkpoint callback fails closed");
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
		&handheld,EV_KEY,BTN_START,1,true,false,true,&route,&event
	)==0&&route==DESKTOP_SHELL_HANDHELD_ROUTE_SHELL,
		"trusted pause stays with the shell while a game has focus");
	check(desktop_shell_handheld_route_input(
		&handheld,EV_KEY,KEY_VOLUMEUP,1,true,false,true,&route,&event
	)==0&&route==DESKTOP_SHELL_HANDHELD_ROUTE_SHELL,
		"volume input cannot be injected into a focused application");
	check(desktop_shell_handheld_route_input(
		&handheld,EV_KEY,KEY_POWER,1,true,false,true,&route,&event
	)==0&&route==DESKTOP_SHELL_HANDHELD_ROUTE_SHELL,
		"power input remains a shell action while a game has focus");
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
	handheld.checkpoint_generation=9;
	handheld.saved_focus=42;
	check(desktop_shell_handheld_cancel_overlay(&handheld)==0&&
		handheld.phase==DESKTOP_SHELL_HANDHELD_ACTIVE&&
		handheld.input_generation==10&&handheld.checkpoint_generation==0&&
		!handheld.saved_focus,
		"Home/tasks cancellation returns a paused shell to usable active state");
	check(desktop_shell_handheld_cancel_overlay(&handheld)==0&&
		handheld.phase==DESKTOP_SHELL_HANDHELD_ACTIVE,
		"cancelling an already active overlay is harmless");
}

int main(void){
	test_init_and_mapping();
	test_lifecycle();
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
