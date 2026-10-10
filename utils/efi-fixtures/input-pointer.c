/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"input-contract.h"

static bool relative_mode_equal(void){
	efi_simple_pointer_mode*actual=input_probe.relative_mode,*expected=&input_probe.saved_relative;
	return actual->res_x==expected->res_x&&actual->res_y==expected->res_y&&actual->res_z==expected->res_z&&
		actual->left_btn==expected->left_btn&&actual->right_btn==expected->right_btn;
}

static bool absolute_mode_equal(void){
	efi_absolute_pointer_mode*actual=input_probe.absolute_mode,*expected=&input_probe.saved_absolute;
	return actual->abs_min_x==expected->abs_min_x&&actual->abs_min_y==expected->abs_min_y&&actual->abs_min_z==expected->abs_min_z&&
		actual->abs_max_x==expected->abs_max_x&&actual->abs_max_y==expected->abs_max_y&&actual->abs_max_z==expected->abs_max_z&&
		actual->attrs==expected->attrs;
}

static bool relative_quiet(void){
	efi_simple_pointer_state state={0};
	return input_status(input_probe.relative->get_state(input_probe.relative,&state),EFI_NOT_READY)&&
		input_event_quiet(input_probe.relative->wait_for_input);
}

static bool absolute_quiet(void){
	efi_absolute_pointer_state state={0};
	return input_status(input_probe.absolute->get_state(input_probe.absolute,&state),EFI_NOT_READY)&&
		input_event_quiet(input_probe.absolute->wait_for_input);
}

static bool validation(void){
	input_probe.phase=L"pointer protocols validate This and unmapped/null State buffers";
	efi_simple_pointer_protocol*relative=input_probe.relative;
	efi_absolute_pointer_protocol*absolute=input_probe.absolute;
	efi_simple_pointer_state relative_state={0};
	efi_absolute_pointer_state absolute_state={0};
	if(!input_status(relative->reset(NULL,false),EFI_INVALID_PARAMETER)||
		!input_status(relative->reset((void*)absolute,false),EFI_INVALID_PARAMETER)||
		!input_status(absolute->reset(NULL,false),EFI_INVALID_PARAMETER)||
		!input_status(absolute->reset((void*)relative,false),EFI_INVALID_PARAMETER)||
		!input_status(relative->get_state(NULL,&relative_state),EFI_INVALID_PARAMETER)||
		!input_status(relative->get_state((void*)absolute,&relative_state),EFI_INVALID_PARAMETER)||
		!input_status(relative->get_state(relative,NULL),EFI_INVALID_PARAMETER)||
		!input_status(relative->get_state(relative,(void*)1),EFI_INVALID_PARAMETER)||
		!input_status(absolute->get_state(NULL,&absolute_state),EFI_INVALID_PARAMETER)||
		!input_status(absolute->get_state((void*)relative,&absolute_state),EFI_INVALID_PARAMETER)||
		!input_status(absolute->get_state(absolute,NULL),EFI_INVALID_PARAMETER)||
		!input_status(absolute->get_state(absolute,(void*)1),EFI_INVALID_PARAMETER))return false;
	if(!input_status(relative->reset(relative,false),EFI_SUCCESS)||!input_status(absolute->reset(absolute,false),EFI_SUCCESS))return false;
	return relative_quiet()&&absolute_quiet();
}

static bool relative_patched_read(efi_simple_pointer_state*state){
	efi_simple_pointer_mode*mode=input_probe.relative_mode;
	mode->res_x=UINT64_MAX;
	mode->res_y=1;
	mode->res_z=0;
	mode->left_btn=mode->right_btn=false;
	input_probe.relative->mode=(void*)1;
	efi_status status=input_probe.relative->get_state(input_probe.relative,state);
	input_probe.relative->mode=mode;
	return input_status(status,EFI_SUCCESS)&&
		input_valid(relative_mode_equal(),L"SimplePointer trusted patched public Mode instead of mirroring its private mode");
}

static bool relative_reports(void){
	input_probe.phase=L"physical relative motion and separate button release survive public Mode patch";
	efi_simple_pointer_protocol*pointer=input_probe.relative;
	efi_simple_pointer_mode*mode=&input_probe.saved_relative;
	if(!input_valid(mode->left_btn&&mode->res_z,L"actual raw mouse does not advertise the tested left button and wheel"))return false;
	if(!input_number(mode->res_x,8,L"raw mouse X resolution differs from EDK nominal policy")||
		!input_number(mode->res_y,8,L"raw mouse Y resolution differs from EDK nominal policy"))return false;
	if(!input_checkpoint(L"EFI relative input ready\r\n")||!input_wait(pointer->wait_for_input))return false;
	if(!input_status(pointer->get_state(pointer,(void*)1),EFI_INVALID_PARAMETER)||
		!input_status(input_probe.boot->check_event(pointer->wait_for_input),EFI_SUCCESS))return false;
	efi_simple_pointer_state state={0};
	if(!relative_patched_read(&state)||!input_number((int64_t)state.rel_move_x,7,L"relative X delta changed")||
		!input_number((int64_t)state.rel_move_y,(uint64_t)(int64_t)-3,L"relative Y delta changed")||
		!input_number((int64_t)state.rel_move_z,1,L"relative wheel delta changed")||
		!input_valid(state.left_btn&&!state.right_btn,L"relative press frame omitted its actual left button"))return false;
	if(!input_wait(pointer->wait_for_input)||!input_status(pointer->get_state(pointer,&state),EFI_SUCCESS)||
		!input_number((int64_t)state.rel_move_x,0,L"release frame repeats relative X movement")||
		!input_number((int64_t)state.rel_move_y,0,L"release frame repeats relative Y movement")||
		!input_number((int64_t)state.rel_move_z,0,L"release frame repeats relative wheel movement")||
		!input_valid(!state.left_btn&&!state.right_btn,L"relative button release was lost"))return false;
	if(!relative_quiet()||!input_status(pointer->reset(pointer,true),EFI_SUCCESS))return false;
	return relative_quiet();
}

static bool absolute_coordinate(uint32_t qmp,uint64_t minimum,uint64_t maximum,uint64_t*coordinate){
	if(!input_valid(maximum>=minimum,L"actual absolute pointer range is reversed"))return false;
	uint64_t range=maximum-minimum;
	qmp=MIN(qmp,EFI_INPUT_PROBE_QMP_ABSOLUTE_MAX);
	uint64_t quotient=range/EFI_INPUT_PROBE_QMP_ABSOLUTE_MAX;
	uint64_t remainder=range%EFI_INPUT_PROBE_QMP_ABSOLUTE_MAX;
	*coordinate=minimum+quotient*qmp+remainder*qmp/EFI_INPUT_PROBE_QMP_ABSOLUTE_MAX;
	return true;
}

static bool absolute_patched_read(efi_absolute_pointer_state*state){
	efi_absolute_pointer_mode*mode=input_probe.absolute_mode;
	mode->abs_min_x=mode->abs_min_y=mode->abs_min_z=UINT64_MAX;
	mode->abs_max_x=mode->abs_max_y=mode->abs_max_z=0;
	mode->attrs=UINT32_MAX;
	input_probe.absolute->mode=(void*)1;
	efi_status status=input_probe.absolute->get_state(input_probe.absolute,state);
	input_probe.absolute->mode=mode;
	return input_status(status,EFI_SUCCESS)&&
		input_valid(absolute_mode_equal(),L"AbsolutePointer trusted patched public ranges instead of mirroring its private mode");
}

static bool absolute_reports(void){
	input_probe.phase=L"physical absolute coordinates and Touch release use actual private axis ranges";
	efi_absolute_pointer_protocol*pointer=input_probe.absolute;
	efi_absolute_pointer_mode*mode=&input_probe.saved_absolute;
	uint64_t expected_x=0,expected_y=0;
	if(!absolute_coordinate(10000,mode->abs_min_x,mode->abs_max_x,&expected_x)||
		!absolute_coordinate(20000,mode->abs_min_y,mode->abs_max_y,&expected_y))return false;
	if(!input_checkpoint(L"EFI absolute input ready\r\n")||!input_wait(pointer->wait_for_input))return false;
	if(!input_status(pointer->get_state(pointer,NULL),EFI_INVALID_PARAMETER)||
		!input_status(input_probe.boot->check_event(pointer->wait_for_input),EFI_SUCCESS))return false;
	efi_absolute_pointer_state state={0};
	if(!absolute_patched_read(&state)||!input_number(state.cur_x,expected_x,L"absolute X does not scale from QMP into actual exposed mode")||
		!input_number(state.cur_y,expected_y,L"absolute Y does not scale from QMP into actual exposed mode")||
		!input_number(state.active_buttons,EFI_ABSP_TouchActive,L"absolute press frame lost TouchActive"))return false;
	if(!(mode->attrs&EFI_ABSP_SupportsPressureAsZ)&&!input_number(state.cur_z,mode->abs_min_z,L"tablet fabricated unsupported pressure"))return false;
	if(!input_wait(pointer->wait_for_input)||!input_status(pointer->get_state(pointer,&state),EFI_SUCCESS)||
		!input_number(state.cur_x,expected_x,L"absolute release changed its retained X position")||
		!input_number(state.cur_y,expected_y,L"absolute release changed its retained Y position")||
		!input_number(state.active_buttons,0,L"absolute button release was lost"))return false;
	if(!absolute_quiet()||!input_status(pointer->reset(pointer,true),EFI_SUCCESS))return false;
	return absolute_quiet();
}

bool input_pointer_tests(void){
	return validation()&&relative_reports()&&absolute_reports();
}
