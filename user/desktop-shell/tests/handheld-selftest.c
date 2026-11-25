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
	bool fail;
}checkpoint_fixture;

static int checkpoint(void*opaque,uint32_t generation){
	checkpoint_fixture*fixture=opaque;
	fixture->calls++;
	fixture->generation=generation;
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
		&handheld,EV_ABS,ABS_HAT0Y,-1,&event)>0&&
		event.action==DESKTOP_SHELL_HANDHELD_ACTION_FOCUS_UP,
		"negative hat Y maps to focus up");
	check(desktop_shell_handheld_map_input(
		&handheld,EV_ABS,ABS_RX,1234,&event)>0&&
		event.action==DESKTOP_SHELL_HANDHELD_ACTION_ANALOG&&event.value==1234,
		"analog axes preserve their raw Linux value");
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
	check(desktop_shell_handheld_init(&handheld,1920,1080,true,false)==0,
		"lifecycle fixture initializes");
	fixture.fail=true;
	errno=0;
	check(desktop_shell_handheld_pause(&handheld,checkpoint,&fixture)<0&&
		errno==EIO&&handheld.phase==DESKTOP_SHELL_HANDHELD_ACTIVE&&fixture.calls==1,
		"checkpoint failure leaves the game active");
	fixture.fail=false;
	check(desktop_shell_handheld_pause(&handheld,checkpoint,&fixture)==0&&
		handheld.phase==DESKTOP_SHELL_HANDHELD_PAUSED&&fixture.generation==
		handheld.checkpoint_generation,
		"pause checkpoints before entering the paused phase");
	check(desktop_shell_handheld_pause(&handheld,checkpoint,&fixture)==0&&
		fixture.calls==2,
		"repeated pause is idempotent without another checkpoint");
	check(desktop_shell_handheld_suspend(&handheld,checkpoint,&fixture)==0&&
		handheld.phase==DESKTOP_SHELL_HANDHELD_SUSPENDED,
		"suspend checkpoints a paused game and quiesces it");
	check(desktop_shell_handheld_resume(&handheld)==0&&
		handheld.phase==DESKTOP_SHELL_HANDHELD_ACTIVE&&
		handheld.input_generation!=handheld.checkpoint_generation,
		"resume creates a fresh input generation");
	errno=0;
	check(desktop_shell_handheld_suspend(&handheld,NULL,NULL)<0&&errno==EINVAL&&
		handheld.phase==DESKTOP_SHELL_HANDHELD_ACTIVE,
		"suspend without a checkpoint callback fails closed");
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

int main(void){
	test_init_and_mapping();
	test_lifecycle();
	test_profiles();
	if(failures){
		printf("desktop-shell-handheld: %u passed, %u failed\n",checks-failures,failures);
		return 1;
	}
	printf("desktop-shell-handheld: %u passed, 0 failed\n",checks);
	return 0;
}
