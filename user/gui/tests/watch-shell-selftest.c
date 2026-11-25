/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/watch-shell.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<string.h>

static unsigned int failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void test_square_touch(void){
	gui_watch_display display={
		.width=240,.height=240,.dpi=160,
		.shape=GUI_WATCH_SHAPE_SQUARE,.input=GUI_WATCH_INPUT_TOUCH,
	};
	gui_rect output={.width=240,.height=240};
	gui_watch_layout layout;
	check(gui_watch_display_is_small(&display),
		"a compact square output is a Watch display");
	check(gui_watch_layout_make(&display,&output,&layout)==0&&
		layout.content.x>0&&layout.content.y>0&&
		layout.content.width<output.width&&layout.content.height<output.height&&
		layout.minimum_target>=44&&layout.touch_first&&
		!layout.button_navigation&&!layout.round_clip&&
		layout.max_visible_apps==4&&layout.max_task_stack==2,
		"touch Watch layout keeps a target-safe square workspace and bounded stack");
}

static void test_round_buttons(void){
	gui_watch_display display={
		.width=240,.height=240,.dpi=160,
		.shape=GUI_WATCH_SHAPE_ROUND,.input=GUI_WATCH_INPUT_BUTTONS,
	};
	gui_rect output={.width=240,.height=240};
	gui_watch_layout layout;
	gui_watch_focus_action action=GUI_WATCH_FOCUS_NONE;
	check(gui_watch_layout_make(&display,&output,&layout)==0&&
		layout.round_clip&&!layout.touch_first&&layout.button_navigation&&
		layout.content.width==layout.content.height,
		"button-only round Watch layout uses an inscribed safe region");
	check(gui_watch_focus_action_for_key(
		GUI_WATCH_INPUT_BUTTONS,BTN_DPAD_UP,1,&action)==0&&
		action==GUI_WATCH_FOCUS_PREVIOUS&&
		gui_watch_focus_action_for_key(
			GUI_WATCH_INPUT_BUTTONS,BTN_DPAD_DOWN,1,&action)==0&&
		action==GUI_WATCH_FOCUS_NEXT&&
		gui_watch_focus_action_for_key(
			GUI_WATCH_INPUT_BUTTONS,BTN_SOUTH,1,&action)==0&&
		action==GUI_WATCH_FOCUS_ACTIVATE&&
		gui_watch_focus_action_for_key(
			GUI_WATCH_INPUT_BUTTONS,KEY_BACK,1,&action)==0&&
		action==GUI_WATCH_FOCUS_BACK,
		"button-only Watch maps navigation and activation to focus actions");
}

static void test_negative(void){
	gui_watch_display display={
		.width=40,.height=40,.dpi=160,
		.shape=GUI_WATCH_SHAPE_SQUARE,.input=GUI_WATCH_INPUT_TOUCH,
	};
	gui_rect output={.width=40,.height=40};
	gui_watch_layout layout;
	gui_watch_focus_action action=GUI_WATCH_FOCUS_ACTIVATE;
	errno=0;
	check(!gui_watch_display_is_small(&display),
		"a surface below the minimum target size is rejected");
	check(gui_watch_layout_make(&display,&output,&layout)<0&&errno==ENOSPC,
		"a Watch layout rejects a safe region too small for controls");
	display.shape=(gui_watch_shape)99;
	errno=0;
	check(gui_watch_layout_make(&display,&output,&layout)<0&&errno==EINVAL,
		"an unknown Watch shape is rejected");
	check(gui_watch_focus_action_for_key(
		GUI_WATCH_INPUT_BUTTONS,KEY_UP,0,&action)==0&&
		action==GUI_WATCH_FOCUS_NONE,
		"button release does not move focus");
	check(gui_watch_focus_action_for_key(
		GUI_WATCH_INPUT_TOUCH,KEY_UP,1,&action)<0&&errno==ENOTSUP,
		"touch-primary Watch does not invent button input");
	check(!strcmp(gui_watch_shape_name(GUI_WATCH_SHAPE_ROUND),"round")&&
		!strcmp(gui_watch_input_name(GUI_WATCH_INPUT_BUTTONS),"buttons"),
		"Watch policy names are stable");
}

int main(void){
	test_square_touch();
	test_round_buttons();
	test_negative();
	if(failures){
		printf("gui watch shell selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("gui watch shell selftest: all checks passed");
	return 0;
}
