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
	check(gui_watch_focus_action_for_axis(
		GUI_WATCH_INPUT_BUTTONS,REL_DIAL,-1,&action)==0&&
		action==GUI_WATCH_FOCUS_PREVIOUS&&
		gui_watch_focus_action_for_axis(
			GUI_WATCH_INPUT_BUTTONS,REL_WHEEL,1,&action)==0&&
		action==GUI_WATCH_FOCUS_NEXT,
		"button Watch routes crown and rotary axes into focus navigation");
	check(gui_watch_focus_action_for_gesture(
		GUI_WATCH_INPUT_TOUCH,-80,0,true,&action)==0&&
		action==GUI_WATCH_FOCUS_BACK&&
		gui_watch_focus_action_for_gesture(
			GUI_WATCH_INPUT_TOUCH,0,-80,true,&action)==0&&
		action==GUI_WATCH_FOCUS_HOME,
		"touch Watch routes back and home gestures");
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

static void test_boundaries_and_policy(void){
	gui_watch_display display={
		.width=64,.height=64,.dpi=160,
		.shape=GUI_WATCH_SHAPE_SQUARE,.input=GUI_WATCH_INPUT_TOUCH,
	};
	gui_rect output={.width=64,.height=64},inner;
	gui_watch_layout layout;
	uint32_t cell_width=0,cell_height=0;
	gui_watch_policy policy,before;
	gui_watch_transaction transaction;
	gui_watch_power normal={
		.state=GUI_WATCH_POWER_NORMAL,.refresh_hz=60,
		.animations=true,.gpu=true,
	},after;
	gui_watch_focus_action action;
	check(gui_watch_layout_make(&display,&output,&layout)<0&&errno==ENOSPC,
		"a square output whose safe region cannot hold a target is rejected");
	display.width=45;display.height=45;output.width=45;output.height=45;
	check(gui_watch_layout_make(&display,&output,&layout)<0&&errno==ENOSPC,
		"45dp square rejects the one-pixel safe region");
	display.width=87;display.height=87;output.width=87;output.height=87;
	check(gui_watch_layout_make(&display,&output,&layout)<0&&errno==ENOSPC,
		"87dp square rejects content below its minimum target");
	display.width=70;display.height=70;output.width=70;output.height=70;
	display.shape=GUI_WATCH_SHAPE_ROUND;
	check(gui_watch_layout_make(&display,&output,&layout)<0&&errno==ENOSPC,
		"70dp round rejects a grid whose cells do not fit");
	display.width=240;display.height=240;output.width=240;output.height=240;
	display.shape=GUI_WATCH_SHAPE_SQUARE;
	check(gui_watch_layout_make(&display,&output,&layout)==0&&
		layout.content.width>=2U*layout.minimum_target&&
		gui_watch_grid_cells(&layout,layout.content.width,layout.content.height,
			12,8,&cell_width,&cell_height)==0&&
		cell_width*2U+8U<=layout.content.width-24U&&
		cell_height*2U+8U<=layout.content.height-24U,
		"square layout leaves room for a real two by two grid");
	check(layout.minimum_cell<layout.minimum_target&&
		gui_watch_grid_cells(&layout,layout.content.width,layout.content.height,
			12,8,&cell_width,&cell_height)==0&&
		cell_width>=layout.minimum_cell&&cell_height>=layout.minimum_cell,
		"grid cells keep their own minimum touch target");
		inner=(gui_rect){
			.x=layout.content.x,.y=layout.content.y,
			.width=layout.content.width,.height=layout.content.height,
		};
	check(gui_watch_rect_contains(&output,&inner),
		"Watch content stays inside the output bounds");
	display.shape=GUI_WATCH_SHAPE_ROUND;
	check(gui_watch_policy_prepare(&display,&output,7,&policy)==0&&policy.valid&&
		policy.layout.round_clip&&policy.generation==7,
		"round policy carries a validated clip and output generation");
	check(!gui_watch_fullscreen_allowed(&policy,false)&&
		gui_watch_fullscreen_allowed(&policy,true),
		"Watch policy rejects an app fullscreen request but permits system chrome");
	before=policy;
	check(gui_watch_transaction_prepare(&before,&display,&output,8,&transaction)==0&&
		gui_watch_transaction_step(&transaction,GUI_WATCH_TXN_PUBLISH,true)==0&&
		gui_watch_transaction_step(&transaction,GUI_WATCH_TXN_PERSIST,true)<0&&
		transaction.step==GUI_WATCH_TXN_PUBLISH&&
		gui_watch_transaction_step(&transaction,GUI_WATCH_TXN_RESIZE,false)<0&&
		transaction.step==GUI_WATCH_TXN_ROLLED_BACK&&
		transaction.candidate.generation==before.generation&&
		gui_watch_transaction_step(&transaction,GUI_WATCH_TXN_PERSIST,true)<0&&
		!transaction.committed,
		"Watch transaction enforces step order and keeps rollback terminal");
	check(gui_watch_power_transition(&normal,GUI_WATCH_POWER_AMBIENT,true,&after)==0&&
		after.state==GUI_WATCH_POWER_AMBIENT&&!after.animations&&after.refresh_hz==1&&
		gui_watch_power_transition(&after,GUI_WATCH_POWER_LOW,true,&after)==0&&
		after.state==GUI_WATCH_POWER_LOW&&after.refresh_hz==0,
		"ambient and low power transitions disable animation and refresh");
	check(gui_watch_power_transition(&normal,GUI_WATCH_POWER_AMBIENT,false,&after)<0&&
		errno==ENODEV&&normal.state==GUI_WATCH_POWER_NORMAL,
		"power transition failure preserves the normal state");
	display.input=GUI_WATCH_INPUT_MIXED;
	check(gui_watch_layout_make(&display,&output,&layout)==0&&layout.button_navigation&&
		gui_watch_focus_action_for_gesture(GUI_WATCH_INPUT_MIXED,0,-80,true,&action)==0&&
		action==GUI_WATCH_FOCUS_HOME,
		"mixed Watch input keeps both button focus and touch gestures");
}

int main(void){
	test_square_touch();
	test_round_buttons();
	test_negative();
	test_boundaries_and_policy();
	if(failures){
		printf("gui watch shell selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("gui watch shell selftest: all checks passed");
	return 0;
}
