/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-input-test"
#include"input-test-private.h"

static void reset_pair(efi_input_test_context*context,efi_input_test_device kind,efi_input_method method){
	(void)efi_input_test_reset(context,EFI_INPUT_TEST_A,kind,method);
	(void)efi_input_test_reset(context,EFI_INPUT_TEST_B,kind,method);
}

static void large_motion_test(efi_input_test_context*context){
	reset_pair(context,EFI_INPUT_TEST_MOUSE,EFI_INPUT_RELATIVE_RESET);
	input_dev*device=context->devices[EFI_INPUT_TEST_MOUSE];
	efi_input_test_hold(context,EFI_INPUT_TEST_MOUSE);
	input_event(device,EV_KEY,BTN_LEFT,1);
	input_event(device,EV_REL,REL_X,INT32_MAX);
	input_event(device,EV_REL,REL_X,INT32_MAX);
	input_event(device,EV_REL,REL_Y,INT32_MIN);
	input_event(device,EV_REL,REL_Y,INT32_MIN);
	input_event(device,EV_REL,REL_WHEEL,7);
	input_sync(device);
	input_event(device,EV_KEY,BTN_LEFT,0);
	input_sync(device);
	efi_input_test_release(context,EFI_INPUT_TEST_MOUSE);
	if(!efi_input_test_settle(context,EFI_INPUT_TEST_MOUSE))return;
	efi_simple_pointer_state state={0};
	efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_MOUSE,EFI_INPUT_RELATIVE_GET_STATE,&state,sizeof(state))&&
		state.rel_move_x==INT32_MAX&&state.rel_move_y==INT32_MIN&&state.rel_move_z==7&&state.left_btn,
		"large physical motion returns bounded INT32 chunks without changing the frame's button state"
	);
	efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_MOUSE,EFI_INPUT_RELATIVE_GET_STATE,&state,sizeof(state))&&
		state.rel_move_x==INT32_MAX&&state.rel_move_y==INT32_MIN&&!state.rel_move_z&&state.left_btn,
		"the next GetState preserves the exact remaining INT64 movement rather than wrapping or dropping it"
	);
	efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_MOUSE,EFI_INPUT_RELATIVE_GET_STATE,&state,sizeof(state))&&
		!state.rel_move_x&&!state.rel_move_y&&!state.rel_move_z&&!state.left_btn,
		"a later button release stays behind every chunk of its preceding movement frame"
	);
	efi_input_test_check(
		efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_MOUSE,EFI_INPUT_RELATIVE_GET_STATE,&state,sizeof(state))==EFI_NOT_READY,
		"large movement leaves no spurious trailing chunks once its exact remainder is consumed"
	);
}

static void relative_overflow_test(efi_input_test_context*context){
	reset_pair(context,EFI_INPUT_TEST_MOUSE,EFI_INPUT_RELATIVE_RESET);
	input_dev*device=context->devices[EFI_INPUT_TEST_MOUSE];
	efi_input_test_hold(context,EFI_INPUT_TEST_MOUSE);
	for(unsigned frame=0;frame<EFI_INPUT_POINTER_CAPACITY+2;frame++){
		input_event(device,EV_REL,REL_X,1);
		input_event(device,EV_KEY,BTN_LEFT,!(frame&1));
		input_sync(device);
	}
	efi_input_test_release(context,EFI_INPUT_TEST_MOUSE);
	if(!efi_input_test_settle(context,EFI_INPUT_TEST_MOUSE))return;
	input_subscription_status status={0};
	efi_input_test_check(
		!input_stream_status(context->views[EFI_INPUT_TEST_A][EFI_INPUT_TEST_MOUSE]->subscription,&status)&&!status.dropped,
		"finite pointer overflow pressure stays inside the generic subscription capacity"
	);
	efi_input_test_check(
		efi_input_test_call(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_MOUSE,EFI_INPUT_RELATIVE_GET_STATE,context->pages[EFI_INPUT_TEST_B])==
		EFI_INVALID_PARAMETER,
		"an invalid destination does not consume the pending relative overflow error"
	);
	efi_simple_pointer_state state={0};
	efi_input_test_check(
		efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_MOUSE,EFI_INPUT_RELATIVE_GET_STATE,&state,sizeof(state))==EFI_DEVICE_ERROR,
		"real completed-frame FIFO overflow reports DEVICE_ERROR once"
	);
	bool ready=false,quiet=false;
	for(unsigned frame=0;frame<EFI_INPUT_POINTER_CAPACITY+2;frame++){
		efi_status result=efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_MOUSE,EFI_INPUT_RELATIVE_GET_STATE,&state,sizeof(state));
		if(result==EFI_NOT_READY){
			quiet=true;
			break;
		}
		if(result!=EFI_SUCCESS)break;
		ready=true;
	}
	efi_input_test_check(ready&&quiet&&!state.left_btn,"overflow recovery retains the final actual button release and drains to NOT_READY");
	efi_input_test_check(
		efi_input_test_read(context,EFI_INPUT_TEST_B,EFI_INPUT_TEST_MOUSE,EFI_INPUT_RELATIVE_GET_STATE,&state,sizeof(state))==EFI_DEVICE_ERROR,
		"consuming one Runtime's overflow error does not clear its peer's independent overflow condition"
	);
	reset_pair(context,EFI_INPUT_TEST_MOUSE,EFI_INPUT_RELATIVE_RESET);
}

static void absolute_overflow_test(efi_input_test_context*context){
	input_dev*device=context->devices[EFI_INPUT_TEST_TABLET];
	input_event(device,EV_ABS,ABS_X,0);
	input_event(device,EV_ABS,ABS_Y,0);
	input_event(device,EV_ABS,ABS_PRESSURE,10);
	input_event(device,EV_KEY,BTN_TOUCH,1);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_TABLET))return;
	reset_pair(context,EFI_INPUT_TEST_TABLET,EFI_INPUT_ABSOLUTE_RESET);
	efi_input_test_hold(context,EFI_INPUT_TEST_TABLET);
	for(unsigned frame=0;frame<EFI_INPUT_POINTER_CAPACITY+1;frame++){
		input_event(device,EV_ABS,ABS_X,(int)frame+1);
		input_sync(device);
	}
	input_event(device,EV_ABS,ABS_PRESSURE,0);
	input_event(device,EV_KEY,BTN_TOUCH,0);
	input_sync(device);
	efi_input_test_release(context,EFI_INPUT_TEST_TABLET);
	if(!efi_input_test_settle(context,EFI_INPUT_TEST_TABLET))return;
	efi_absolute_pointer_state state={0};
	efi_input_test_check(
		efi_input_test_call(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TABLET,EFI_INPUT_ABSOLUTE_GET_STATE,context->readonly)==EFI_INVALID_PARAMETER&&
		efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TABLET,EFI_INPUT_ABSOLUTE_GET_STATE,&state,sizeof(state))==EFI_DEVICE_ERROR,
		"read-only rejection preserves the actual absolute FIFO overflow error for a later valid caller"
	);
	bool ready=false,quiet=false;
	for(unsigned frame=0;frame<EFI_INPUT_POINTER_CAPACITY+2;frame++){
		efi_status result=efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TABLET,EFI_INPUT_ABSOLUTE_GET_STATE,&state,sizeof(state));
		if(result==EFI_NOT_READY){
			quiet=true;
			break;
		}
		if(result!=EFI_SUCCESS)break;
		ready=true;
	}
	efi_input_test_check(
		ready&&quiet&&state.cur_x==100+EFI_INPUT_POINTER_CAPACITY+1&&!state.cur_z&&!state.active_buttons,
		"absolute overflow recovery retains final coordinates and clears released pressure/contact state"
	);
	reset_pair(context,EFI_INPUT_TEST_TABLET,EFI_INPUT_ABSOLUTE_RESET);
}

static void generic_resync_test(efi_input_test_context*context){
	input_dev*device=context->devices[EFI_INPUT_TEST_TOUCHPAD];
	efi_input_test_hold(context,EFI_INPUT_TEST_TOUCHPAD);
	input_event(device,EV_KEY,BTN_TOUCH,1);
	input_event(device,EV_ABS,ABS_X,80);
	input_event(device,EV_ABS,ABS_Y,90);
	input_event(device,EV_ABS,ABS_PRESSURE,10);
	input_event(device,EV_SYN,SYN_DROPPED,0);
	input_sync(device);
	efi_input_test_release(context,EFI_INPUT_TEST_TOUCHPAD);
	if(!efi_input_test_settle(context,EFI_INPUT_TEST_TOUCHPAD))return;
	efi_simple_pointer_state relative={0};
	efi_absolute_pointer_state absolute={0};
	efi_input_key key={0};
	efi_input_test_check(
		efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_RELATIVE_GET_STATE,&relative,sizeof(relative))==
		EFI_DEVICE_ERROR&&
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_RELATIVE_GET_STATE,&relative,sizeof(relative))&&
		!relative.rel_move_x&&!relative.rel_move_y&&!relative.rel_move_z&&relative.left_btn,
		"actual SYN_DROPPED reports relative loss once then supplies a current button snapshot with no stale movement"
	);
	efi_input_test_check(
		efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_ABSOLUTE_GET_STATE,&absolute,sizeof(absolute))==
		EFI_DEVICE_ERROR&&
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_ABSOLUTE_GET_STATE,&absolute,sizeof(absolute))&&
		absolute.cur_x==180&&absolute.cur_y==290&&absolute.cur_z==10&&absolute.active_buttons==EFI_ABSP_TouchActive,
		"actual generic resynchronization rebases absolute XY/pressure/contact to the physical endpoint snapshot"
	);
	efi_input_test_check(
		efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_BASIC_READ,&key,sizeof(key))==EFI_DEVICE_ERROR&&
		efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_BASIC_READ,&key,sizeof(key))==EFI_NOT_READY,
		"generic resynchronization reports keyboard loss without fabricating a replacement character"
	);
	input_event(device,EV_KEY,BTN_TOUCH,0);
	input_event(device,EV_ABS,ABS_PRESSURE,0);
	input_event(device,EV_ABS,ABS_X,0);
	input_event(device,EV_ABS,ABS_Y,0);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_TOUCHPAD))return;
	reset_pair(context,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_RELATIVE_RESET);
	reset_pair(context,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_ABSOLUTE_RESET);
	reset_pair(context,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_BASIC_RESET);
}

void efi_input_test_pointer_queues(efi_input_test_context*context){
	large_motion_test(context);
	relative_overflow_test(context);
	absolute_overflow_test(context);
	generic_resync_test(context);
}
