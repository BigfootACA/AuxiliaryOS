/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-input-test"
#include"input-test-private.h"

static void mode_test(efi_input_test_context*context){
	efi_domain*domain=context->domains[EFI_INPUT_TEST_A];
	efi_input_device*mouse=context->views[EFI_INPUT_TEST_A][EFI_INPUT_TEST_MOUSE];
	efi_input_device*tablet=context->views[EFI_INPUT_TEST_A][EFI_INPUT_TEST_TABLET];
	efi_simple_pointer_protocol relative={0};
	efi_simple_pointer_mode mode={0};
	efi_absolute_pointer_protocol absolute={0};
	efi_absolute_pointer_mode abs_mode={0};
	efi_input_test_check(
		mouse->relative&&tablet->absolute&&
		!mm_copy_from_user(domain->mm,&relative,mouse->addresses[EFI_INPUT_INTERFACE_RELATIVE],sizeof(relative))&&
		!mm_copy_from_user(domain->mm,&mode,(uintn_t)relative.mode,sizeof(mode))&&
		mode.res_x==8&&mode.res_y==8&&mode.res_z==1&&mode.left_btn&&mode.right_btn,
		"SimplePointer publishes real XY/button capabilities and the documented nominal mouse/wheel resolutions"
	);
	efi_input_test_check(
		!mm_copy_from_user(domain->mm,&absolute,tablet->addresses[EFI_INPUT_INTERFACE_ABSOLUTE],sizeof(absolute))&&
		!mm_copy_from_user(domain->mm,&abs_mode,(uintn_t)absolute.mode,sizeof(abs_mode))&&
		!abs_mode.abs_min_x&&!abs_mode.abs_min_y&&!abs_mode.abs_min_z&&
		abs_mode.abs_max_x==1000&&abs_mode.abs_max_y==1000&&abs_mode.abs_max_z==255&&
		(abs_mode.attrs&(EFI_ABSP_SupportsPressureAsZ|EFI_ABSP_SupportsAltActive))==
		(EFI_ABSP_SupportsPressureAsZ|EFI_ABSP_SupportsAltActive),
		"AbsolutePointer normalizes signed hardware ranges and publishes pressure/alternate-button attributes"
	);
}

static void mouse_test(efi_input_test_context*context){
	input_dev*device=context->devices[EFI_INPUT_TEST_MOUSE];
	input_event(device,EV_REL,REL_X,12);
	input_event(device,EV_REL,REL_Y,-3);
	input_event(device,EV_REL,REL_WHEEL,2);
	input_event(device,EV_KEY,BTN_LEFT,1);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_MOUSE))return;
	efi_input_device*va=context->views[EFI_INPUT_TEST_A][EFI_INPUT_TEST_MOUSE];
	efi_input_device*vb=context->views[EFI_INPUT_TEST_B][EFI_INPUT_TEST_MOUSE];
	efi_domain*a=context->domains[EFI_INPUT_TEST_A];
	uintn_t output=context->pages[EFI_INPUT_TEST_A]+EFI_INPUT_TEST_STATE_OFFSET;
	uint64_t args[8]={vb->addresses[EFI_INPUT_INTERFACE_RELATIVE],output};
	efi_input_test_check(
		efi_provider_invoke(a,EFI_PROVIDER_INPUT,EFI_INPUT_RELATIVE_GET_STATE,args)==EFI_INVALID_PARAMETER,
		"relative GetState rejects foreign This while retaining its complete physical frame"
	);
	efi_input_test_check(
		efi_input_test_call(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_MOUSE,EFI_INPUT_RELATIVE_GET_STATE,context->pages[EFI_INPUT_TEST_B])==
		EFI_INVALID_PARAMETER&&
		efi_input_test_call(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_MOUSE,EFI_INPUT_RELATIVE_GET_STATE,0)==EFI_INVALID_PARAMETER&&
		efi_input_test_call(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_MOUSE,EFI_INPUT_RELATIVE_GET_STATE,context->readonly)==EFI_INVALID_PARAMETER,
		"foreign, null and read-only relative destinations cannot consume motion or buttons"
	);
	efi_input_test_check(
		!efi_event_check(a,va->wait_handles[EFI_INPUT_INTERFACE_RELATIVE])&&
		!efi_event_check(a,va->wait_handles[EFI_INPUT_INTERFACE_RELATIVE]),
		"relative readiness remains level-triggered while the completed frame is queued"
	);
	input_event(device,EV_KEY,BTN_LEFT,0);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_MOUSE))return;
	efi_simple_pointer_state state={0};
	efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_MOUSE,EFI_INPUT_RELATIVE_GET_STATE,&state,sizeof(state))&&
		state.rel_move_x==12&&state.rel_move_y==-3&&state.rel_move_z==2&&state.left_btn&&!state.right_btn,
		"GetState returns a completed motion/press frame even after the hardware has already released its button"
	);
	efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_MOUSE,EFI_INPUT_RELATIVE_GET_STATE,&state,sizeof(state))&&
		!state.rel_move_x&&!state.rel_move_y&&!state.rel_move_z&&!state.left_btn&&!state.right_btn,
		"a quick physical release remains a distinct queued state rather than disappearing behind the press"
	);
	efi_input_test_check(
		efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_MOUSE,EFI_INPUT_RELATIVE_GET_STATE,&state,sizeof(state))==EFI_NOT_READY&&
		efi_event_check(a,va->wait_handles[EFI_INPUT_INTERFACE_RELATIVE])==EFI_NOT_READY,
		"quiet relative state and its wait event become NOT_READY after the last complete frame"
	);
	efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_B,EFI_INPUT_TEST_MOUSE,EFI_INPUT_RELATIVE_GET_STATE,&state,sizeof(state))&&
		state.rel_move_x==12&&state.left_btn,
		"the peer Runtime retains its independently subscribed original mouse press"
	);
	(void)efi_input_test_reset(context,EFI_INPUT_TEST_B,EFI_INPUT_TEST_MOUSE,EFI_INPUT_RELATIVE_RESET);
	input_event(device,EV_REL,REL_X,5);
	efi_input_test_check(
		efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_MOUSE,EFI_INPUT_RELATIVE_GET_STATE,&state,sizeof(state))==EFI_NOT_READY,
		"an incomplete generic input frame does not prematurely expose relative motion"
	);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_MOUSE))return;
	efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_MOUSE,EFI_INPUT_RELATIVE_GET_STATE,&state,sizeof(state))&&state.rel_move_x==5,
		"SYN_REPORT exposes the same previously incomplete motion without losing it"
	);
}

static void tablet_test(efi_input_test_context*context){
	input_dev*device=context->devices[EFI_INPUT_TEST_TABLET];
	input_event(device,EV_ABS,ABS_X,-200);
	input_event(device,EV_ABS,ABS_Y,900);
	input_event(device,EV_ABS,ABS_PRESSURE,300);
	input_event(device,EV_KEY,BTN_TOUCH,1);
	input_event(device,EV_KEY,BTN_RIGHT,1);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_TABLET))return;
	uint64_t args[8]={
		context->views[EFI_INPUT_TEST_B][EFI_INPUT_TEST_TABLET]->addresses[EFI_INPUT_INTERFACE_ABSOLUTE],
		context->pages[EFI_INPUT_TEST_A]+EFI_INPUT_TEST_STATE_OFFSET,
	};
	efi_input_test_check(
		efi_provider_invoke(context->domains[EFI_INPUT_TEST_A],EFI_PROVIDER_INPUT,EFI_INPUT_ABSOLUTE_GET_STATE,args)==EFI_INVALID_PARAMETER,
		"absolute GetState rejects another Runtime's This without consuming its own signed-range contact"
	);
	efi_input_test_check(
		efi_input_test_call(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TABLET,EFI_INPUT_ABSOLUTE_GET_STATE,context->pages[EFI_INPUT_TEST_B])==
		EFI_INVALID_PARAMETER&&
		efi_input_test_call(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TABLET,EFI_INPUT_ABSOLUTE_GET_STATE,context->readonly)==EFI_INVALID_PARAMETER,
		"absolute GetState rejects foreign and read-only destinations before consuming a contact frame"
	);
	input_event(device,EV_ABS,ABS_X,350);
	input_event(device,EV_ABS,ABS_Y,250);
	input_event(device,EV_ABS,ABS_PRESSURE,5);
	input_event(device,EV_KEY,BTN_TOUCH,0);
	input_event(device,EV_KEY,BTN_RIGHT,0);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_TABLET))return;
	efi_absolute_pointer_state state={0};
	efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TABLET,EFI_INPUT_ABSOLUTE_GET_STATE,&state,sizeof(state))&&
		state.cur_x==0&&state.cur_y==1000&&state.cur_z==255&&state.active_buttons==(EFI_ABSP_TouchActive|EFI_ABS_AltActive),
		"absolute input clamps out-of-range signed axes and pressure while preserving contact/alternate buttons"
	);
	efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TABLET,EFI_INPUT_ABSOLUTE_GET_STATE,&state,sizeof(state))&&
		state.cur_x==450&&state.cur_y==450&&!state.cur_z&&!state.active_buttons,
		"absolute release retains its final normalized position and clears pressure/contact state"
	);
	efi_input_test_check(
		efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TABLET,EFI_INPUT_ABSOLUTE_GET_STATE,&state,sizeof(state))==EFI_NOT_READY,
		"absolute input is NOT_READY after queued contact and release frames are consumed"
	);
	input_event(device,EV_KEY,BTN_LEFT,1);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_TABLET))return;
	input_event(device,EV_KEY,BTN_LEFT,0);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_TABLET))return;
	efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TABLET,EFI_INPUT_ABSOLUTE_GET_STATE,&state,sizeof(state))&&
		state.cur_x==450&&state.cur_y==450&&!state.cur_z&&state.active_buttons==EFI_ABSP_TouchActive,
		"an absolute tablet's physical left click remains active even when its advertised BTN_TOUCH is released"
	);
	efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TABLET,EFI_INPUT_ABSOLUTE_GET_STATE,&state,sizeof(state))&&
		state.cur_x==450&&state.cur_y==450&&!state.active_buttons,
		"a physical left-button release remains queued behind the absolute tablet click"
	);
}

static void touchpad_test(efi_input_test_context*context){
	input_dev*device=context->devices[EFI_INPUT_TEST_PRESSURE_PAD];
	input_event(device,EV_ABS,ABS_X,100);
	input_event(device,EV_ABS,ABS_Y,200);
	input_event(device,EV_ABS,ABS_PRESSURE,10);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_PRESSURE_PAD))return;
	efi_simple_pointer_state state={0};
	efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_PRESSURE_PAD,EFI_INPUT_RELATIVE_GET_STATE,&state,sizeof(state))&&
		!state.rel_move_x&&!state.rel_move_y&&state.left_btn,
		"pressure-only touchpad starts a contact without an initial absolute-coordinate jump"
	);
	input_event(device,EV_ABS,ABS_X,115);
	input_event(device,EV_ABS,ABS_Y,225);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_PRESSURE_PAD))return;
	efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_PRESSURE_PAD,EFI_INPUT_RELATIVE_GET_STATE,&state,sizeof(state))&&
		state.rel_move_x==15&&state.rel_move_y==25&&state.left_btn,
		"pressure-only touchpad derives real relative movement without requiring its physical left button"
	);
	input_event(device,EV_ABS,ABS_PRESSURE,0);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_PRESSURE_PAD))return;
	efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_PRESSURE_PAD,EFI_INPUT_RELATIVE_GET_STATE,&state,sizeof(state))&&
		!state.left_btn&&!state.rel_move_x&&!state.rel_move_y,
		"pressure release clears the derived touchpad button without emitting lift-off movement"
	);
	device=context->devices[EFI_INPUT_TEST_UNTRACKED_PAD];
	input_event(device,EV_ABS,ABS_X,20);
	input_event(device,EV_ABS,ABS_Y,30);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_UNTRACKED_PAD))return;
	efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_UNTRACKED_PAD,EFI_INPUT_RELATIVE_GET_STATE,&state,sizeof(state))&&
		state.rel_move_x==20&&state.rel_move_y==30&&!state.left_btn,
		"an indirect pad lacking contact indicators still delivers axis movement without a forced click"
	);
	efi_simple_pointer_protocol pointer={0};
	efi_simple_pointer_mode mode={0};
	efi_input_device*view=context->views[EFI_INPUT_TEST_A][EFI_INPUT_TEST_PRESSURE_PAD];
	efi_domain*domain=context->domains[EFI_INPUT_TEST_A];
	efi_input_test_check(
		!mm_copy_from_user(domain->mm,&pointer,view->addresses[EFI_INPUT_INTERFACE_RELATIVE],sizeof(pointer))&&
		!mm_copy_from_user(domain->mm,&mode,(uintn_t)pointer.mode,sizeof(mode))&&mode.res_x==40&&mode.res_y==50,
		"derived touchpad mode uses the actual signed absolute axes' physical resolutions"
	);
}

void efi_input_test_pointer(efi_input_test_context*context){
	mode_test(context);
	mouse_test(context);
	tablet_test(context);
	touchpad_test(context);
	efi_input_test_pointer_queues(context);
}
