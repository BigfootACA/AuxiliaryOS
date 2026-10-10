/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-input-test"
#include"input-test-private.h"

static void contact(input_dev*device,unsigned slot,unsigned tool,int x,int y,int pressure){
	input_mt_slot(device,slot);
	input_mt_report_slot_state(device,tool,true);
	input_event(device,EV_ABS,ABS_MT_POSITION_X,x);
	input_event(device,EV_ABS,ABS_MT_POSITION_Y,y);
	input_event(device,EV_ABS,ABS_MT_PRESSURE,pressure);
}

static bool relative_state(efi_input_test_context*context,int x,int y,bool left,const char*description){
	efi_simple_pointer_state state={0};
	return efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_MULTITOUCH,EFI_INPUT_RELATIVE_GET_STATE,&state,sizeof(state))&&
		state.rel_move_x==x&&state.rel_move_y==y&&!state.rel_move_z&&state.left_btn==left,
		description
	);
}

static bool absolute_state(efi_input_test_context*context,uint64_t x,uint64_t y,uint64_t pressure,bool active,const char*description){
	efi_absolute_pointer_state state={0};
	return efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_MULTITOUCH,EFI_INPUT_ABSOLUTE_GET_STATE,&state,sizeof(state))&&
		state.cur_x==x&&state.cur_y==y&&state.cur_z==pressure&&!!(state.active_buttons&EFI_ABSP_TouchActive)==active,
		description
	);
}

static void relative_quiet(efi_input_test_context*context,const char*description){
	efi_simple_pointer_state state={0};
	efi_input_test_check(
		efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_MULTITOUCH,EFI_INPUT_RELATIVE_GET_STATE,&state,sizeof(state))==EFI_NOT_READY,
		description
	);
}

void efi_input_test_multitouch(efi_input_test_context*context){
	input_dev*device=context->devices[EFI_INPUT_TEST_MULTITOUCH];
	contact(device,1,MT_TOOL_FINGER,100,200,10);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_MULTITOUCH))return;
	(void)relative_state(context,0,0,true,"a new MT contact publishes its button without jumping to absolute coordinates");
	(void)absolute_state(context,200,400,10,true,"a supported MT primary contact supplies normalized XY and its own pressure");
	contact(device,0,MT_TOOL_PALM,500,600,90);
	contact(device,2,MT_TOOL_FINGER,700,750,10);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_MULTITOUCH))return;
	efi_absolute_pointer_state absolute={0};
	efi_input_test_check(
		efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_MULTITOUCH,EFI_INPUT_ABSOLUTE_GET_STATE,&absolute,sizeof(absolute))==
		EFI_NOT_READY,
		"a lower-numbered palm and secondary finger do not steal an already selected primary MT contact"
	);
	relative_quiet(context,"secondary MT contacts do not invent movement on the primary relative pointer");
	contact(device,1,MT_TOOL_FINGER,115,225,10);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_MULTITOUCH))return;
	(void)relative_state(context,15,25,true,"same-identity primary contact movement produces exact relative deltas");
	(void)absolute_state(context,215,425,10,true,"same primary contact updates normalized absolute coordinates");
	input_mt_slot(device,1);
	input_event(device,EV_ABS,ABS_MT_POSITION_X,130);
	input_event(device,EV_ABS,ABS_MT_POSITION_Y,240);
	input_event(device,EV_ABS,ABS_MT_PRESSURE,0);
	input_mt_report_slot_inactive(device);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_MULTITOUCH))return;
	relative_quiet(context,"MT takeover by another tracked contact does not emit a cross-contact relative jump");
	(void)absolute_state(context,800,950,10,true,"after primary release another supported finger becomes the absolute primary");
	contact(device,2,MT_TOOL_FINGER,710,760,10);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_MULTITOUCH))return;
	(void)relative_state(context,10,10,true,"new primary movement is rebased to its own original contact coordinates");
	(void)absolute_state(context,810,960,10,true,"new primary position remains independent of the released slot");
	input_mt_slot(device,2);
	input_mt_report_slot_inactive(device);
	contact(device,2,MT_TOOL_FINGER,200,300,7);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_MULTITOUCH))return;
	relative_quiet(context,"slot reuse with a new tracking ID suppresses its initial relative-coordinate jump");
	(void)absolute_state(context,300,500,7,true,"same-slot tracking replacement uses the new contact's actual position/pressure");
	input_mt_slot(device,2);
	input_event(device,EV_ABS,ABS_MT_POSITION_X,230);
	input_event(device,EV_ABS,ABS_MT_POSITION_Y,330);
	input_event(device,EV_ABS,ABS_MT_PRESSURE,0);
	input_mt_report_slot_inactive(device);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_MULTITOUCH))return;
	(void)relative_state(context,0,0,false,"last supported MT release remains observable with no lift-off motion");
	(void)absolute_state(context,330,530,0,false,"MT release retains final coordinates carried in the release frame");
	contact(device,0,MT_TOOL_PALM,600,650,90);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_MULTITOUCH))return;
	relative_quiet(context,"a remaining palm cannot reactivate the released relative pointer");
	efi_input_test_check(
		efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_MULTITOUCH,EFI_INPUT_ABSOLUTE_GET_STATE,&absolute,sizeof(absolute))==
		EFI_NOT_READY,
		"ignored palm-only changes preserve the last supported pointer position without new absolute input"
	);
}
