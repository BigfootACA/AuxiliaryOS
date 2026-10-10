/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-input-test"
#include"input-test-private.h"

static void relative_mode_test(efi_input_test_context*context){
	efi_domain*a=context->domains[EFI_INPUT_TEST_A],*b=context->domains[EFI_INPUT_TEST_B];
	efi_input_device*va=context->views[EFI_INPUT_TEST_A][EFI_INPUT_TEST_MOUSE];
	efi_input_device*vb=context->views[EFI_INPUT_TEST_B][EFI_INPUT_TEST_MOUSE];
	efi_simple_pointer_protocol pa={0},pb={0};
	efi_simple_pointer_mode original={0},other={0};
	if(!efi_input_test_check(
		!mm_copy_from_user(a->mm,&pa,va->addresses[EFI_INPUT_INTERFACE_RELATIVE],sizeof(pa))&&
		!mm_copy_from_user(b->mm,&pb,vb->addresses[EFI_INPUT_INTERFACE_RELATIVE],sizeof(pb))&&
		!mm_copy_from_user(a->mm,&original,(uintn_t)pa.mode,sizeof(original)),
		"snapshot writable public Mode pointers backed by independently owned Runtime pages"
	))return;
	efi_simple_pointer_mode patched={.res_x=UINT64_MAX,.res_y=UINT64_MAX,.res_z=UINT64_MAX};
	uintn_t pointer=context->pages[EFI_INPUT_TEST_B];
	uintn_t field=va->addresses[EFI_INPUT_INTERFACE_RELATIVE]+offsetof(efi_simple_pointer_protocol,mode);
	if(!efi_input_test_check(
		!mm_copy_to_user(a->mm,(uintn_t)pa.mode,&patched,sizeof(patched))&&!mm_copy_to_user(a->mm,field,&pointer,sizeof(pointer)),
		"caller can patch its public Mode object and redirect its public Mode pointer"
	))return;
	efi_simple_pointer_state state={0};
	efi_input_test_check(
		efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_MOUSE,EFI_INPUT_RELATIVE_GET_STATE,&state,sizeof(state))==EFI_NOT_READY&&
		!mm_copy_from_user(a->mm,&patched,(uintn_t)pa.mode,sizeof(patched))&&
		patched.res_x==original.res_x&&patched.res_y==original.res_y&&patched.res_z==original.res_z&&
		patched.left_btn==original.left_btn&&patched.right_btn==original.right_btn,
		"saved provider call uses private capabilities and mirrors its genuinely owned Mode rather than a patched foreign pointer"
	);
	efi_input_test_check(
		!mm_copy_from_user(b->mm,&other,(uintn_t)pb.mode,sizeof(other))&&
		other.res_x==original.res_x&&other.res_y==original.res_y&&other.res_z==original.res_z&&
		other.left_btn==original.left_btn&&other.right_btn==original.right_btn,
		"public Mode mutation in the first Runtime leaves the second Runtime's capabilities intact"
	);
	uintn_t current=0;
	efi_input_test_check(
		!mm_copy_from_user(a->mm,&current,field,sizeof(current))&&current==pointer,
		"provider method does not silently undo the caller's writable public protocol pointer patch"
	);
	pointer=(uintn_t)pa.mode;
	efi_input_test_check(!mm_copy_to_user(a->mm,field,&pointer,sizeof(pointer)),"restore only the fixture's public Mode pointer patch");
}

static void absolute_mode_test(efi_input_test_context*context){
	efi_domain*a=context->domains[EFI_INPUT_TEST_A],*b=context->domains[EFI_INPUT_TEST_B];
	efi_input_device*va=context->views[EFI_INPUT_TEST_A][EFI_INPUT_TEST_TABLET];
	efi_input_device*vb=context->views[EFI_INPUT_TEST_B][EFI_INPUT_TEST_TABLET];
	efi_absolute_pointer_protocol pa={0},pb={0};
	efi_absolute_pointer_mode original={0},patched={0},other={0};
	if(!efi_input_test_check(
		!mm_copy_from_user(a->mm,&pa,va->addresses[EFI_INPUT_INTERFACE_ABSOLUTE],sizeof(pa))&&
		!mm_copy_from_user(b->mm,&pb,vb->addresses[EFI_INPUT_INTERFACE_ABSOLUTE],sizeof(pb))&&
		!mm_copy_from_user(a->mm,&original,(uintn_t)pa.mode,sizeof(original)),
		"snapshot both real AbsolutePointer Mode views"
	))return;
	patched.abs_min_x=UINT64_MAX;
	patched.abs_max_x=1;
	uintn_t pointer=context->pages[EFI_INPUT_TEST_B];
	uintn_t field=va->addresses[EFI_INPUT_INTERFACE_ABSOLUTE]+offsetof(efi_absolute_pointer_protocol,mode);
	(void)mm_copy_to_user(a->mm,(uintn_t)pa.mode,&patched,sizeof(patched));
	(void)mm_copy_to_user(a->mm,field,&pointer,sizeof(pointer));
	efi_absolute_pointer_state state={0};
	efi_input_test_check(
		efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TABLET,EFI_INPUT_ABSOLUTE_GET_STATE,&state,sizeof(state))==EFI_NOT_READY&&
		!mm_copy_from_user(a->mm,&patched,(uintn_t)pa.mode,sizeof(patched))&&
		!mm_copy_from_user(b->mm,&other,(uintn_t)pb.mode,sizeof(other))&&
		patched.abs_min_x==original.abs_min_x&&patched.abs_max_x==original.abs_max_x&&patched.abs_max_y==original.abs_max_y&&
		patched.abs_max_z==original.abs_max_z&&patched.attrs==original.attrs&&other.abs_max_x==original.abs_max_x,
		"absolute normalization and pressure capability remain private despite caller-owned Mode patches"
	);
	pointer=(uintn_t)pa.mode;
	efi_input_test_check(!mm_copy_to_user(a->mm,field,&pointer,sizeof(pointer)),"restore the fixture's writable AbsolutePointer Mode pointer");
}

static void reset_isolation_test(efi_input_test_context*context){
	input_dev*device=context->devices[EFI_INPUT_TEST_TOUCHPAD];
	(void)efi_input_test_reset(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_BASIC_RESET);
	(void)efi_input_test_reset(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_RELATIVE_RESET);
	(void)efi_input_test_reset(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_ABSOLUTE_RESET);
	input_event(device,EV_KEY,BTN_TOUCH,1);
	input_event(device,EV_ABS,ABS_X,140);
	input_event(device,EV_ABS,ABS_Y,240);
	input_event(device,EV_REL,REL_WHEEL,4);
	input_event(device,EV_KEY,KEY_A,1);
	(void)efi_input_test_reset(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_RELATIVE_RESET);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_TOUCHPAD))return;
	efi_simple_pointer_state relative={0};
	efi_absolute_pointer_state absolute={0};
	efi_input_key key={0};
	efi_input_test_check(
		efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_RELATIVE_GET_STATE,&relative,sizeof(relative))==EFI_NOT_READY&&
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_ABSOLUTE_GET_STATE,&absolute,sizeof(absolute))&&
		absolute.cur_x==240&&absolute.cur_y==440&&absolute.active_buttons==EFI_ABSP_TouchActive&&
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_BASIC_READ,&key,sizeof(key))&&key.unicode_char==L'a',
		"relative Reset filters its pre-reset motion while preserving absolute/key events in the same unfinished generic frame"
	);
	efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_B,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_RELATIVE_GET_STATE,&relative,sizeof(relative))&&
		relative.rel_move_z==4&&relative.left_btn&&
		!efi_input_test_read(context,EFI_INPUT_TEST_B,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_BASIC_READ,&key,sizeof(key))&&key.unicode_char==L'a',
		"Reset in one Runtime leaves its peer's original unfinished-frame pointer and keyboard subscription untouched"
	);
	input_event(device,EV_ABS,ABS_X,170);
	input_event(device,EV_ABS,ABS_Y,270);
	input_event(device,EV_REL,REL_WHEEL,5);
	input_event(device,EV_KEY,KEY_A,2);
	(void)efi_input_test_reset(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_ABSOLUTE_RESET);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_TOUCHPAD))return;
	efi_input_test_check(
		efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_ABSOLUTE_GET_STATE,&absolute,sizeof(absolute))==EFI_NOT_READY&&
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_RELATIVE_GET_STATE,&relative,sizeof(relative))&&
		relative.rel_move_x==30&&relative.rel_move_y==30&&relative.rel_move_z==5&&
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_BASIC_READ,&key,sizeof(key))&&key.unicode_char==L'a',
		"absolute Reset filters only its old-sequence state while relative movement and keyboard repeat survive"
	);
	input_event(device,EV_ABS,ABS_X,180);
	input_event(device,EV_ABS,ABS_Y,280);
	input_event(device,EV_REL,REL_WHEEL,6);
	input_event(device,EV_KEY,KEY_A,2);
	(void)efi_input_test_reset(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_BASIC_RESET);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_TOUCHPAD))return;
	efi_input_test_check(
		efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_BASIC_READ,&key,sizeof(key))==EFI_NOT_READY&&
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_RELATIVE_GET_STATE,&relative,sizeof(relative))&&
		relative.rel_move_x==10&&relative.rel_move_y==10&&relative.rel_move_z==6&&
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_TOUCHPAD,EFI_INPUT_ABSOLUTE_GET_STATE,&absolute,sizeof(absolute))&&
		absolute.cur_x==280&&absolute.cur_y==480,
		"keyboard Reset leaves both pointer streams intact while filtering its pending character"
	);
	input_event(device,EV_KEY,KEY_A,0);
	input_event(device,EV_KEY,BTN_TOUCH,0);
	(void)efi_input_test_sync(context,EFI_INPUT_TEST_TOUCHPAD);
}

void efi_input_test_isolation(efi_input_test_context*context){
	relative_mode_test(context);
	absolute_mode_test(context);
	reset_isolation_test(context);
}
