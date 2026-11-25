/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-input-test"
#include"input-test-private.h"
#include"../../../uefi/providers/hii/database-private.h"
#include"../../../uefi/execution/execution-private.h"

static bool next_character(efi_input_test_context*context,efi_input_test_runtime runtime,efi_key_data*key){
	for(unsigned attempt=0;attempt<8;attempt++){
		efi_status status=efi_input_test_read(context,runtime,EFI_INPUT_TEST_KEYBOARD,EFI_INPUT_EXTENDED_READ,key,sizeof(*key));
		if(status)return false;
		if(key->key.unicode_char||key->key.scan_code)return true;
	}
	return false;
}

static void toggle_test(efi_input_test_context*context){
	efi_key_toggle_state toggle=EFI_TOGGLE_STATE_VALID|EFI_KEY_STATE_EXPOSED|EFI_NUM_LOCK_ACTIVE;
	uintn_t address_a=context->pages[EFI_INPUT_TEST_A]+EFI_INPUT_TEST_TOGGLE_OFFSET;
	uintn_t address_b=context->pages[EFI_INPUT_TEST_B]+EFI_INPUT_TEST_TOGGLE_OFFSET;
	efi_input_test_check(
		!mm_copy_to_user(context->domains[EFI_INPUT_TEST_A]->mm,address_a,&toggle,sizeof(toggle))&&
		!mm_copy_to_user(context->domains[EFI_INPUT_TEST_B]->mm,address_b,&toggle,sizeof(toggle)),
		"prepare valid toggle states in separately owned Runtime pages"
	);
	unsigned before=__atomic_load_n(&context->led_calls,__ATOMIC_RELAXED);
	efi_input_test_check(
		efi_input_test_call(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_KEYBOARD,EFI_INPUT_EXTENDED_SET_STATE,address_b)==EFI_INVALID_PARAMETER&&
		__atomic_load_n(&context->led_calls,__ATOMIC_RELAXED)==before,
		"SetState rejects a foreign source before calling physical LED output"
	);
	efi_input_test_check(
		!efi_input_test_call(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_KEYBOARD,EFI_INPUT_EXTENDED_SET_STATE,address_a)&&
		__atomic_load_n(&context->led_calls,__ATOMIC_RELAXED)==before+3&&
		__atomic_load_n(&context->led_mask,__ATOMIC_RELAXED)==BIT(LED_NUML),
		"SetState reaches all three actual LED callbacks with the requested physical values"
	);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_KEYBOARD))return;
	efi_key_data key={0};
	efi_input_test_check(
		efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_KEYBOARD,EFI_INPUT_EXTENDED_READ,&key,sizeof(key))==EFI_NOT_READY&&
		key.state.shift==EFI_SHIFT_STATE_VALID&&(key.state.toggle&toggle)==toggle,
		"quiet InEx returns valid current modifier/toggle state without inventing a key"
	);
	toggle=0;
	(void)mm_copy_to_user(context->domains[EFI_INPUT_TEST_A]->mm,address_a,&toggle,sizeof(toggle));
	before=__atomic_load_n(&context->led_calls,__ATOMIC_RELAXED);
	efi_input_test_check(
		efi_input_test_call(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_KEYBOARD,EFI_INPUT_EXTENDED_SET_STATE,address_a)==EFI_INVALID_PARAMETER&&
		__atomic_load_n(&context->led_calls,__ATOMIC_RELAXED)==before,
		"SetState without TOGGLE_STATE_VALID rejects the request without touching hardware"
	);
}

static void queue_test(efi_input_test_context*context){
	input_dev*device=context->devices[EFI_INPUT_TEST_KEYBOARD];
	input_event(device,EV_KEY,KEY_LEFTSHIFT,1);
	input_event(device,EV_KEY,KEY_A,1);
	input_event(device,EV_KEY,KEY_A,2);
	input_event(device,EV_KEY,KEY_A,0);
	input_event(device,EV_KEY,KEY_LEFTSHIFT,0);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_KEYBOARD))return;
	efi_domain*a=context->domains[EFI_INPUT_TEST_A];
	efi_input_device*va=context->views[EFI_INPUT_TEST_A][EFI_INPUT_TEST_KEYBOARD];
	efi_input_device*vb=context->views[EFI_INPUT_TEST_B][EFI_INPUT_TEST_KEYBOARD];
	uintn_t output=context->pages[EFI_INPUT_TEST_A]+EFI_INPUT_TEST_STATE_OFFSET;
	uint64_t args[8]={vb->addresses[EFI_INPUT_INTERFACE_BASIC],output};
	efi_input_test_check(
		efi_provider_invoke(a,EFI_PROVIDER_INPUT,EFI_INPUT_BASIC_READ,args)==EFI_INVALID_PARAMETER,
		"Basic input rejects another Runtime's This before consuming a queued key"
	);
	efi_input_test_check(
		efi_input_test_call(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_KEYBOARD,EFI_INPUT_BASIC_READ,context->pages[EFI_INPUT_TEST_B])==
		EFI_INVALID_PARAMETER,
		"Basic input rejects a foreign destination without consuming its next character"
	);
	efi_input_test_check(
		efi_input_test_call(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_KEYBOARD,EFI_INPUT_EXTENDED_READ,context->readonly)==EFI_INVALID_PARAMETER,
		"InEx rejects a real read-only guest destination before consuming partial or complete keys"
	);
	efi_input_test_check(
		!efi_event_check(a,va->wait_handles[EFI_INPUT_INTERFACE_BASIC])&&
		!efi_event_check(a,va->wait_handles[EFI_INPUT_INTERFACE_BASIC]),
		"repeated CheckEvent leaves a queued keyboard source ready until it is consumed"
	);
	efi_input_key basic={0};
	efi_key_data extended={0};
	efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_KEYBOARD,EFI_INPUT_BASIC_READ,&basic,sizeof(basic))&&
		basic.unicode_char==L'A'&&!basic.scan_code,
		"Basic input skips exposed Shift-only records and returns the first shifted character"
	);
	efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_KEYBOARD,EFI_INPUT_EXTENDED_READ,&extended,sizeof(extended))&&
		extended.key.unicode_char==L'A'&&(extended.state.shift&EFI_LEFT_SHIFT_PRESSED),
		"InEx shares Basic's queue and preserves the next actual hardware repeat and its modifiers"
	);
	efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_KEYBOARD,EFI_INPUT_EXTENDED_READ,&extended,sizeof(extended))&&
		!extended.key.unicode_char&&!extended.key.scan_code&&extended.state.shift==EFI_SHIFT_STATE_VALID,
		"InEx exposes the actual Shift-release record without fabricating a character"
	);
	efi_input_test_check(
		efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_KEYBOARD,EFI_INPUT_BASIC_READ,&basic,sizeof(basic))==EFI_NOT_READY&&
		efi_event_check(a,va->wait_handles[EFI_INPUT_INTERFACE_BASIC])==EFI_NOT_READY&&
		efi_event_check(a,va->wait_handles[EFI_INPUT_INTERFACE_EXTENDED])==EFI_NOT_READY,
		"draining Basic/InEx data clears both shared level readiness events"
	);
	efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_B,EFI_INPUT_TEST_KEYBOARD,EFI_INPUT_BASIC_READ,&basic,sizeof(basic))&&basic.unicode_char==L'A'&&
		!efi_input_test_read(context,EFI_INPUT_TEST_B,EFI_INPUT_TEST_KEYBOARD,EFI_INPUT_EXTENDED_READ,&extended,sizeof(extended))&&
		extended.key.unicode_char==L'A',
		"another Runtime retains both independently subscribed characters after the first Runtime drains"
	);
}

static void modifier_test(efi_input_test_context*context){
	input_dev*device=context->devices[EFI_INPUT_TEST_KEYBOARD];
	(void)efi_input_test_reset(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_KEYBOARD,EFI_INPUT_EXTENDED_RESET);
	input_event(device,EV_KEY,KEY_LEFTCTRL,1);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_KEYBOARD))return;
	efi_key_data key={0};
	efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_KEYBOARD,EFI_INPUT_EXTENDED_READ,&key,sizeof(key))&&
		!key.key.unicode_char&&!key.key.scan_code&&(key.state.shift&EFI_LEFT_CONTROL_PRESSED),
		"exposed Ctrl-only input carries the actual current shift state"
	);
	efi_input_test_check(
		efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_KEYBOARD,EFI_INPUT_EXTENDED_READ,&key,sizeof(key))==EFI_NOT_READY&&
		(key.state.shift&EFI_LEFT_CONTROL_PRESSED),
		"NOT_READY InEx still reports a physically held Ctrl modifier"
	);
	input_event(device,EV_KEY,KEY_A,1);
	input_event(device,EV_KEY,KEY_A,2);
	input_event(device,EV_KEY,KEY_A,0);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_KEYBOARD))return;
	efi_input_key basic={0};
	efi_input_test_check(
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_KEYBOARD,EFI_INPUT_BASIC_READ,&basic,sizeof(basic))&&basic.unicode_char==1&&
		!efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_KEYBOARD,EFI_INPUT_EXTENDED_READ,&key,sizeof(key))&&
		key.key.unicode_char==L'a'&&(key.state.shift&EFI_LEFT_CONTROL_PRESSED),
		"Basic produces Ctrl-A while InEx preserves the Unicode repeat and explicit Ctrl state"
	);
	input_event(device,EV_KEY,KEY_LEFTCTRL,0);
	input_event(device,EV_KEY,KBD_KEY_CAPS_LOCK,1);
	input_event(device,EV_KEY,KBD_KEY_CAPS_LOCK,0);
	input_event(device,EV_KEY,KEY_A,1);
	input_event(device,EV_KEY,KEY_A,0);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_KEYBOARD))return;
	efi_input_test_check(
		next_character(context,EFI_INPUT_TEST_A,&key)&&key.key.unicode_char==L'A'&&(key.state.toggle&EFI_CAPS_LOCK_ACTIVE),
		"actual CapsLock input changes letter case and records CAPS_LOCK_ACTIVE"
	);
	input_event(device,EV_KEY,KEY_LEFTSHIFT,1);
	input_event(device,EV_KEY,KEY_A,1);
	input_event(device,EV_KEY,KEY_A,0);
	input_event(device,EV_KEY,KEY_LEFTSHIFT,0);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_KEYBOARD))return;
	efi_input_test_check(
		next_character(context,EFI_INPUT_TEST_A,&key)&&key.key.unicode_char==L'a'&&(key.state.shift&EFI_LEFT_SHIFT_PRESSED),
		"CapsLock and an actual held Shift invert letter case together"
	);
	(void)efi_input_test_reset(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_KEYBOARD,EFI_INPUT_BASIC_RESET);
	(void)efi_input_test_reset(context,EFI_INPUT_TEST_B,EFI_INPUT_TEST_KEYBOARD,EFI_INPUT_BASIC_RESET);
}

#if defined(HAVE_cpu_context_aarch64)
static efi_status layout_call(efi_domain*domain,unsigned method,const uint64_t*args){
	efi_execution*image=zalloc(sizeof(*image));
	if(!image)return EFI_OUT_OF_RESOURCES;
	image->domain=domain;
	cpu_context cpu={0};
	memcpy(cpu.arm64.gregs,args,4*sizeof(*args));
	cpu.arm64.x9=EFI_PROVIDER_HII_DATABASE;
	cpu.arm64.x10=method;
	(void)efi_provider_service(image,NULL,&cpu);
	free(image);
	return cpu.arm64.x0;
}

void efi_input_test_layout(efi_input_test_context*context){
	if(!efi_input_test_reset(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_KEYBOARD,EFI_INPUT_EXTENDED_RESET)||
		!efi_input_test_reset(context,EFI_INPUT_TEST_B,EFI_INPUT_TEST_KEYBOARD,EFI_INPUT_EXTENDED_RESET))return;
	efi_domain*domain=context->domains[EFI_INPUT_TEST_A];
	efi_hii_database*database=efi_provider_state(domain,EFI_PROVIDER_HII_DATABASE);
	if(!efi_input_test_check(database!=NULL,"locate HII Database in the first input Runtime"))return;
	static const efi_guid guid={0xc22f36a4,0x4ca0,0x4460,{0x85,0xdc,0x72,0x43,0x32,0x05,0x81,0x9a}};
	struct{
		efi_hii_package_list_header header;
		efi_hii_keyboard_package_hdr package;
		struct{
			uint16_t length;
			efi_guid guid;
			uint32_t offset;
			uint8_t count;
			efi_key_descriptor key;
			uint16_t descriptions;
		}cdecl_attr_packed layout;
		efi_hii_package_header end;
	}cdecl_attr_packed data={
		.header={.guid=guid,.length=sizeof(data)},
		.package={{.length=sizeof(data.package)+sizeof(data.layout),.type=EFI_HII_PACKAGE_KEYBOARD_LAYOUT},1},
		.layout={sizeof(data.layout),guid,offsetof(typeof(data.layout),descriptions),1,{.key=efi_key_c1,.unicode=0x03b1},0},
		.end={.type=EFI_HII_PACKAGE_END,.length=sizeof(data.end)},
	};
	uintn_t bytes=context->pages[EFI_INPUT_TEST_A]+256;
	uintn_t guid_addr=context->pages[EFI_INPUT_TEST_A]+512;
	uintn_t result=guid_addr+sizeof(guid),handle=0;
	uint64_t args[8]={database->interface,bytes,0,result};
	if(!efi_input_test_check(!mm_copy_to_user(domain->mm,bytes,&data,sizeof(data))&&
		!mm_copy_to_user(domain->mm,guid_addr,&guid,sizeof(guid))&&
		!layout_call(domain,EFI_HII_NEW_LIST,args)&&
		!mm_copy_from_user(domain->mm,&handle,result,sizeof(handle)),
		"install a layout from guest memory in only one Runtime"))return;
	args[1]=guid_addr;
	efi_input_test_check(!layout_call(domain,EFI_HII_SET_LAYOUT,args),
		"select the private HII keyboard layout");
	args[1]=handle;
	efi_input_test_check(!layout_call(domain,EFI_HII_REMOVE_LIST,args),
		"remove the source list while retaining the selected layout");
	input_dev*device=context->devices[EFI_INPUT_TEST_KEYBOARD];
	input_event(device,EV_KEY,KEY_A,1);
	input_event(device,EV_KEY,KEY_A,0);
	if(!efi_input_test_sync(context,EFI_INPUT_TEST_KEYBOARD))return;
	efi_key_data key={0};
	efi_input_test_check(next_character(context,EFI_INPUT_TEST_A,&key)&&key.key.unicode_char==0x03b1,
		"physical input uses the selected layout even after its source list is removed");
	efi_input_test_check(next_character(context,EFI_INPUT_TEST_B,&key)&&(key.key.unicode_char==L'a'||key.key.unicode_char==L'A'),
		"another Runtime translates the same Linux input event using its default layout");
}
#else
void efi_input_test_layout(efi_input_test_context*context){
	(void)context;
}
#endif

void efi_input_test_keyboard(efi_input_test_context*context){
	efi_input_key key={0};
	efi_input_test_check(
		efi_input_test_read(context,EFI_INPUT_TEST_A,EFI_INPUT_TEST_KEYBOARD,EFI_INPUT_BASIC_READ,&key,sizeof(key))==EFI_NOT_READY,
		"new physical keyboard is quiet until actual input arrives"
	);
	toggle_test(context);
	queue_test(context);
	modifier_test(context);
}
