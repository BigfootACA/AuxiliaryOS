/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"input-contract.h"
#include<efi/protocols/hii_database.h>

static bool validation(void){
	input_probe.phase=L"physical keyboard validates This, guest pointers and quiet input";
	efi_simple_text_input_protocol*basic=input_probe.basic;
	efi_simple_text_input_ex_protocol*extended=input_probe.extended;
	efi_input_key key={0};
	efi_key_data data={0};
	efi_key_toggle_state reserved=EFI_TOGGLE_STATE_VALID|EFI_INPUT_PROBE_RESERVED_TOGGLE;
	if(!input_status(basic->reset(NULL,false),EFI_INVALID_PARAMETER)||
		!input_status(extended->reset((void*)basic,false),EFI_INVALID_PARAMETER)||
		!input_status(basic->read_key_stroke(NULL,&key),EFI_INVALID_PARAMETER)||
		!input_status(basic->read_key_stroke(basic,NULL),EFI_INVALID_PARAMETER)||
		!input_status(basic->read_key_stroke(basic,(void*)1),EFI_INVALID_PARAMETER)||
		!input_status(extended->read_key_stroke_ex(NULL,&data),EFI_INVALID_PARAMETER)||
		!input_status(extended->read_key_stroke_ex((void*)basic,&data),EFI_INVALID_PARAMETER)||
		!input_status(extended->read_key_stroke_ex(extended,NULL),EFI_INVALID_PARAMETER)||
		!input_status(extended->read_key_stroke_ex(extended,(void*)1),EFI_INVALID_PARAMETER)||
		!input_status(extended->set_state(NULL,&reserved),EFI_INVALID_PARAMETER)||
		!input_status(extended->set_state(extended,NULL),EFI_INVALID_PARAMETER)||
		!input_status(extended->set_state(extended,(void*)1),EFI_INVALID_PARAMETER)||
		!input_status(extended->set_state(extended,&reserved),EFI_INVALID_PARAMETER))return false;
	if(!input_status(basic->reset(basic,false),EFI_SUCCESS)||!input_status(extended->reset(extended,false),EFI_SUCCESS)||
		!input_status(basic->read_key_stroke(basic,&key),EFI_NOT_READY)||
		!input_status(extended->read_key_stroke_ex(extended,&data),EFI_NOT_READY))return false;
	return input_status(input_probe.boot->check_event(basic->wait_for_key),EFI_NOT_READY)&&
		input_status(input_probe.boot->check_event(extended->wait_for_key_ex),EFI_NOT_READY);
}

static bool read_extended(efi_key_data*key){
	efi_simple_text_input_ex_protocol*extended=input_probe.extended;
	if(!input_wait(extended->wait_for_key_ex))return false;
	if(!input_status(extended->read_key_stroke_ex(extended,NULL),EFI_INVALID_PARAMETER)||
		!input_status(input_probe.boot->check_event(extended->wait_for_key_ex),EFI_SUCCESS))return false;
	return input_status(extended->read_key_stroke_ex(extended,key),EFI_SUCCESS);
}

static bool quiet_extended(void){
	efi_key_data key={0};
	return input_status(input_probe.extended->read_key_stroke_ex(input_probe.extended,&key),EFI_NOT_READY)&&
		input_event_quiet(input_probe.extended->wait_for_key_ex);
}

static bool set_toggle(efi_key_toggle_state toggle);

static bool physical_keys(void){
	input_probe.phase=L"physical keyboard uppercase, scan codes and release filtering";
	efi_simple_text_input_ex_protocol*extended=input_probe.extended;
	efi_key_data key={0};
	if(!input_status(extended->read_key_stroke_ex(extended,&key),EFI_NOT_READY))return false;
	if(key.state.toggle&EFI_TOGGLE_STATE_VALID){
		input_probe.saved_toggle=EFI_TOGGLE_STATE_VALID|(key.state.toggle&EFI_INPUT_PROBE_ACTIVE_TOGGLES);
		input_probe.active_toggle=input_probe.saved_toggle;
		input_probe.toggle_saved=true;
		if((input_probe.saved_toggle&EFI_CAPS_LOCK_ACTIVE)&&!set_toggle(input_probe.saved_toggle&~EFI_CAPS_LOCK_ACTIVE))return false;
	}
	if(!input_checkpoint(L"EFI keyboard input ready\r\n")||!read_extended(&key))return false;
	if(!input_number(key.state.shift,EFI_SHIFT_STATE_VALID|EFI_LEFT_SHIFT_PRESSED,L"uppercase key did not retain actual left shift state")||
		!input_number(key.key.unicode_char,L'A',L"shift-left plus a did not produce uppercase A")||
		!input_number(key.key.scan_code,SCAN_NULL,L"printable key contains a scan code")||
		!input_valid((key.state.toggle&EFI_TOGGLE_STATE_VALID)&&!(key.state.toggle&EFI_KEY_STATE_EXPOSED),
			L"default keyboard toggle state is invalid or exposes modifier-only keys"))return false;
	if(!read_extended(&key)||!input_number(key.key.scan_code,SCAN_UP,L"arrow-up key was lost or reordered")||
		!input_number(key.key.unicode_char,CHAR_NULL,L"arrow-up key contains a printable character")||
		!input_number(key.state.shift,EFI_SHIFT_STATE_VALID,L"arrow-up retained released shift state"))return false;
	if(!read_extended(&key)||!input_number(key.key.scan_code,SCAN_F12,L"F12 key was lost or reordered")||
		!input_number(key.key.unicode_char,CHAR_NULL,L"F12 key contains a printable character"))return false;
	return quiet_extended();
}

static bool set_toggle(efi_key_toggle_state toggle){
	if(!input_status(input_probe.extended->set_state(input_probe.extended,&toggle),EFI_SUCCESS))return false;
	input_probe.active_toggle=toggle;
	return true;
}

static efi_status efiapi notify_key(efi_key_data*key){
	if(!key){
		input_probe.notify_valid=false;
		return EFI_INVALID_PARAMETER;
	}
	input_probe.notify_key=*key;
	if(key->key.scan_code!=SCAN_NULL||key->key.unicode_char!=L'b')input_probe.notify_valid=false;
	unsigned calls=__atomic_load_n(&input_probe.notify_calls,__ATOMIC_RELAXED)+1;
	__atomic_store_n(&input_probe.notify_calls,calls,__ATOMIC_RELEASE);
	return EFI_SUCCESS;
}

static bool notify_validation(efi_key_data*pattern){
	efi_simple_text_input_ex_protocol*extended=input_probe.extended;
	void*handle=NULL;
	return input_status(extended->register_key_notify(NULL,pattern,notify_key,&handle),EFI_INVALID_PARAMETER)&&
		input_status(extended->register_key_notify(extended,NULL,notify_key,&handle),EFI_INVALID_PARAMETER)&&
		input_status(extended->register_key_notify(extended,(void*)1,notify_key,&handle),EFI_INVALID_PARAMETER)&&
		input_status(extended->register_key_notify(extended,pattern,NULL,&handle),EFI_INVALID_PARAMETER)&&
		input_status(extended->register_key_notify(extended,pattern,(void*)1,&handle),EFI_INVALID_PARAMETER)&&
		input_status(extended->register_key_notify(extended,pattern,notify_key,NULL),EFI_INVALID_PARAMETER)&&
		input_status(extended->register_key_notify(extended,pattern,notify_key,(void*)1),EFI_INVALID_PARAMETER)&&
		input_status(extended->unregister_key_notify(extended,NULL),EFI_INVALID_PARAMETER)&&
		input_status(extended->unregister_key_notify(extended,(void*)1),EFI_INVALID_PARAMETER);
}

static bool physical_notify(void){
	input_probe.phase=L"physical keyboard SetState and duplicate image-owned notification";
	efi_simple_text_input_ex_protocol*extended=input_probe.extended;
	efi_key_toggle_state base=input_probe.saved_toggle&EFI_SCROLL_LOCK_ACTIVE;
	if(!set_toggle(base|EFI_TOGGLE_STATE_VALID|EFI_KEY_STATE_EXPOSED|EFI_NUM_LOCK_ACTIVE|EFI_CAPS_LOCK_ACTIVE)||
		!set_toggle(base|EFI_TOGGLE_STATE_VALID|EFI_KEY_STATE_EXPOSED|EFI_NUM_LOCK_ACTIVE))return false;
	efi_key_data pattern={.key={SCAN_NULL,L'b'}};
	if(!notify_validation(&pattern)||
		!input_status(extended->register_key_notify(extended,&pattern,notify_key,&input_probe.notify_handle),EFI_SUCCESS))return false;
	if(!input_status(extended->register_key_notify(extended,&pattern,notify_key,&input_probe.duplicate_handle),EFI_SUCCESS))return false;
	if(!input_valid(input_probe.notify_handle&&input_probe.duplicate_handle==input_probe.notify_handle,
		L"duplicate key/function notification created a different handle"))return false;
	input_probe.duplicate_handle=NULL;
	if(!input_checkpoint(L"EFI keyboard notify ready\r\n"))return false;
	efi_key_data key={0};
	if(!read_extended(&key)||!input_number(key.key.unicode_char,L'b',L"key notification consumed or changed its source key")||
		!input_number(key.key.scan_code,SCAN_NULL,L"notification key unexpectedly contains a scan code")||
		!input_number(key.state.toggle,input_probe.active_toggle,L"SetState did not retain actual NumLock and EXPOSED state"))return false;
	uint64_t before=0,now=0;
	if(!input_timestamp(&before))return false;
	for(unsigned attempt=0;attempt<8000&&!__atomic_load_n(&input_probe.notify_calls,__ATOMIC_ACQUIRE);attempt++){
		if(!input_timestamp(&now)||!input_valid(now>=before,L"notification clock moved backwards"))return false;
		if(now-before>=EFI_INPUT_PROBE_TIMEOUT_US)break;
		if(!input_status(input_probe.boot->stall(1000),EFI_SUCCESS))return false;
	}
	if(!input_number(__atomic_load_n(&input_probe.notify_calls,__ATOMIC_ACQUIRE),1,L"native image key callback did not execute exactly once")||
		!input_valid(input_probe.notify_valid,L"native image key callback received invalid key data")||
		!input_number(input_probe.notify_key.state.toggle,input_probe.active_toggle,L"guest callback key state differs from its queued read"))return false;
	void*registered=input_probe.notify_handle;
	if(!input_status(extended->unregister_key_notify(extended,registered),EFI_SUCCESS))return false;
	input_probe.notify_handle=NULL;
	if(!input_status(extended->unregister_key_notify(extended,registered),EFI_INVALID_PARAMETER))return false;
	return quiet_extended();
}

static bool physical_modifiers(void){
	input_probe.phase=L"physical exposed Ctrl press/release is independent of Basic readiness";
	efi_key_toggle_state state=input_probe.active_toggle|EFI_CAPS_LOCK_ACTIVE;
	if(!set_toggle(state)||!input_checkpoint(L"EFI keyboard modifier input ready\r\n"))return false;
	for(unsigned report=0;report<2;report++){
		if(!input_wait(input_probe.extended->wait_for_key_ex))return false;
		efi_input_key basic={0};
		if(!input_status(input_probe.boot->check_event(input_probe.basic->wait_for_key),EFI_NOT_READY)||
			!input_status(input_probe.basic->read_key_stroke(input_probe.basic,&basic),EFI_NOT_READY)||
			!input_status(input_probe.boot->check_event(input_probe.extended->wait_for_key_ex),EFI_SUCCESS))return false;
		efi_key_data key={0};
		if(!input_status(input_probe.extended->read_key_stroke_ex(input_probe.extended,&key),EFI_SUCCESS)||
			!input_number(key.key.scan_code,SCAN_NULL,L"modifier-only report contains a scan code")||
			!input_number(key.key.unicode_char,CHAR_NULL,L"modifier-only report contains a character")||
			!input_number(key.state.toggle,input_probe.active_toggle,L"exposed modifier omitted valid NumLock/CapsLock state"))return false;
		uint32_t expected=EFI_SHIFT_STATE_VALID|(report==0?EFI_LEFT_CONTROL_PRESSED:0);
		if(!input_number(key.state.shift,expected,L"exposed modifier press/release state was lost or reordered"))return false;
	}
	if(!quiet_extended())return false;
	return set_toggle(input_probe.saved_toggle);
}

typedef struct input_layout_package{
	efi_hii_package_list_header header;
	efi_hii_keyboard_package_hdr package;
	struct{
		uint16_t length;
		efi_guid guid;
		uint32_t offset;
		uint8_t count;
		efi_key_descriptor keys[7];
		uint16_t descriptions;
	}__attribute__((packed)) layout;
	efi_hii_package_header end;
}__attribute__((packed)) input_layout_package;

static bool layout_key(char16 character,uint16_t scan,uint32_t modifiers){
	efi_key_data key={0};
	return read_extended(&key)&&
		input_number(key.key.unicode_char,character,L"HII layout produced the wrong Unicode character")&&
		input_number(key.key.scan_code,scan,L"HII layout produced the wrong scan code")&&
		input_number(key.state.shift,EFI_SHIFT_STATE_VALID|modifiers,L"HII layout lost physical modifier state");
}

static bool physical_layout(void){
	input_probe.phase=L"HII layout selection and physical Unicode, AltGr, keypad and dead keys";
	static const efi_guid database_guid=EFI_HII_DATABASE_PROTOCOL_GUID;
	static const efi_guid layout_guid={0x4c2d671b,0xbfc3,0x4cb1,{0xa9,0xbb,0x0e,0x4f,0x09,0x20,0xa3,0x46}};
	static const efi_guid list_guid={0x7c2ee6a0,0x19d3,0x4234,{0xa0,0x8c,0x22,0x00,0x40,0x83,0x6e,0x12}};
	efi_hii_database_protocol*database=NULL;
	efi_hii_handle handle=NULL;
	input_layout_package list={
		.header={.guid=list_guid,.length=sizeof(list)},
		.package={{.length=sizeof(list.package)+sizeof(list.layout),.type=EFI_HII_PACKAGE_KEYBOARD_LAYOUT},1},
		.layout={
			.length=sizeof(list.layout),.guid=layout_guid,.offset=offsetof(typeof(list.layout),descriptions),.count=7,
			.keys={
				{efi_key_c1,0x00e4,0x00c4,L'@',0x00a7,EFI_NULL_MODIFIER,EFI_AFFECTED_BY_STANDARD_SHIFT|EFI_AFFECTED_BY_CAPS_LOCK},
				{efi_key_a2,0,0,0,0,EFI_ALT_GR_MODIFIER,0},
				{efi_key_one,L'1',L'1',0,0,EFI_END_MODIFIER,EFI_AFFECTED_BY_STANDARD_SHIFT|EFI_AFFECTED_BY_NUM_LOCK},
				{efi_key_c11,0x00b4,0,0,0,EFI_NS_KEY_MODIFIER,0},
				{efi_key_d3,0x00e9,0x00c9,0,0,EFI_NS_KEY_DEPENDENCY_MODIFIER,EFI_AFFECTED_BY_STANDARD_SHIFT|EFI_AFFECTED_BY_CAPS_LOCK},
				{efi_key_d3,L'e',L'E',0,0,EFI_NULL_MODIFIER,EFI_AFFECTED_BY_STANDARD_SHIFT|EFI_AFFECTED_BY_CAPS_LOCK},
				{efi_key_up_arrow,0,0,0,0,EFI_UP_ARROW_MODIFIER,0},
			},
		},
		.end={.type=EFI_HII_PACKAGE_END,.length=sizeof(list.end)},
	};
	if(!input_status(input_probe.boot->locate_proto(&database_guid,NULL,(void**)&database),EFI_SUCCESS)||
		!input_status(database->new_package_list(database,&list.header,NULL,&handle),EFI_SUCCESS))return false;

	efi_hii_handle rejected=NULL;
	list.header.guid.data1++;
	bool valid=input_status(database->new_package_list(database,&list.header,NULL,&rejected),EFI_INVALID_PARAMETER);
	if(rejected)(void)database->remove_package_list(database,rejected);
	list.layout.keys[5].key=efi_key_c1;
	valid=input_status(database->update_package_list(database,handle,&list.header),EFI_INVALID_PARAMETER)&&valid;
	list.layout.keys[5].key=efi_key_d3;
	list.layout.keys[4].modifier=0xffff;
	valid=input_status(database->update_package_list(database,handle,&list.header),EFI_INVALID_PARAMETER)&&valid;
	list.layout.keys[4].modifier=EFI_NS_KEY_DEPENDENCY_MODIFIER;
	valid=input_status(database->update_package_list(database,handle,(void*)1),EFI_INVALID_PARAMETER)&&valid;
	if(!input_status(database->set_keyboard_layout(database,&layout_guid),EFI_SUCCESS)||
		!set_toggle(EFI_TOGGLE_STATE_VALID)||!input_checkpoint(L"EFI keyboard layout ready\r\n"))return false;
	if(!layout_key(0x00e4,SCAN_NULL,0)||!layout_key(0x00c4,SCAN_NULL,EFI_LEFT_SHIFT_PRESSED)||
		!layout_key(L'@',SCAN_NULL,EFI_RIGHT_ALT_PRESSED)||
		!layout_key(0x00a7,SCAN_NULL,EFI_LEFT_SHIFT_PRESSED|EFI_RIGHT_ALT_PRESSED)||
		!layout_key(0x00e9,SCAN_NULL,0)||!layout_key(L'b',SCAN_NULL,0)||
		!layout_key(CHAR_NULL,SCAN_END,0)||!layout_key(CHAR_NULL,SCAN_UP,0)||
		!quiet_extended())return false;

	input_probe.phase=L"HII layout switching clears incomplete composition";
	list.layout.guid.data1++;
	list.layout.keys[0].unicode=L'y';
	list.layout.keys[0].shifted=L'Y';
	efi_guid next=list.layout.guid;
	if(!input_status(database->update_package_list(database,handle,&list.header),EFI_SUCCESS)||
		!input_status(database->set_keyboard_layout(database,&next),EFI_SUCCESS)||
		!input_status(database->remove_package_list(database,handle),EFI_SUCCESS)||
		!set_toggle(EFI_TOGGLE_STATE_VALID|EFI_CAPS_LOCK_ACTIVE|EFI_NUM_LOCK_ACTIVE))return false;
	efi_simple_text_input_protocol*console=input_probe.system->con_stdin;
	efi_input_key key={0};
	if(!input_status(console->reset(console,false),EFI_SUCCESS)||
		!input_checkpoint(L"EFI keyboard layout switched\r\n")||
		!layout_key(L'E',SCAN_NULL,0)||!layout_key(L'Y',SCAN_NULL,0)||
		!layout_key(L'1',SCAN_NULL,0)||!input_wait(console->wait_for_key)||
		!input_status(console->read_key_stroke(console,&key),EFI_SUCCESS)||
		!input_number(key.unicode_char,L'E',L"standard console did not receive input translated by the selected layout")||
		!quiet_extended())return false;
	return valid&&set_toggle(input_probe.saved_toggle);
}

bool input_keyboard_tests(void){
	return validation()&&physical_keys()&&physical_notify()&&physical_modifiers()&&physical_layout();
}

bool input_standard_keyboard_test(void){
	input_probe.phase=L"physical keyboard also routes into independent SystemTable stdin";
	efi_simple_text_input_protocol*input=input_probe.system->con_stdin;
	efi_input_key key={0};
	if(!input_status(input->reset(input,false),EFI_SUCCESS)||!input_status(input->read_key_stroke(input,&key),EFI_NOT_READY)||
		!input_status(input_probe.boot->check_event(input->wait_for_key),EFI_NOT_READY))return false;
	if(!input_checkpoint(L"EFI standard keyboard input ready\r\n")||!input_wait(input->wait_for_key))return false;
	if(!input_status(input->read_key_stroke(input,&key),EFI_SUCCESS)||
		!input_number(key.scan_code,SCAN_NULL,L"standard keyboard Enter unexpectedly contains a scan code")||
		!input_number(key.unicode_char,CHAR_CARRIAGE_RETURN,L"standard keyboard Enter did not become carriage return")||
		!input_status(input->read_key_stroke(input,&key),EFI_NOT_READY))return false;
	return input_event_quiet(input->wait_for_key);
}

bool input_keyboard_cleanup(void){
	bool success=true;
	efi_simple_text_input_ex_protocol*input=input_probe.extended;
	if(!input)return true;
	if(input_probe.duplicate_handle&&input_probe.duplicate_handle!=input_probe.notify_handle){
		if(!input_status(input->unregister_key_notify(input,input_probe.duplicate_handle),EFI_SUCCESS))success=false;
		else input_probe.duplicate_handle=NULL;
	}
	if(input_probe.notify_handle){
		if(!input_status(input->unregister_key_notify(input,input_probe.notify_handle),EFI_SUCCESS))success=false;
		else input_probe.notify_handle=NULL;
	}
	if(input_probe.toggle_saved){
		if(!input_status(input->set_state(input,&input_probe.saved_toggle),EFI_SUCCESS))success=false;
		else input_probe.toggle_saved=false;
	}
	return success;
}
