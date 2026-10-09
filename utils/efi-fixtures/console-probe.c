/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"console-contract.h"

console_probe_context console_probe={
	.signature=EFI_CONSOLE_PROBE_SIGNATURE,
	.phase=L"initialization",
	.failure=L"unexpected service status",
	.actual=EFI_COMPROMISED_DATA,
	.expected=EFI_SUCCESS,
};
static const efi_guid input_guid=EFI_SIMPLE_TEXT_INPUT_PROTOCOL_GUID;
static const efi_guid input_ex_guid=EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_GUID;
static const efi_guid output_guid=EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_GUID;

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*output=destination;
	const uint8_t*input=source;
	for(size_t i=0;i<size;i++)output[i]=input[i];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*output=destination;
	for(size_t i=0;i<size;i++)output[i]=(uint8_t)value;
	return destination;
}

bool console_status(efi_status actual,efi_status expected){
	if(actual==expected)return true;
	console_probe.actual=actual;
	console_probe.expected=expected;
	console_probe.failure=L"unexpected service status";
	return false;
}

bool console_valid(bool condition,const char16*message){
	if(condition)return true;
	console_probe.actual=EFI_COMPROMISED_DATA;
	console_probe.expected=EFI_SUCCESS;
	console_probe.failure=message;
	return false;
}

static bool protocols(void){
	console_probe.phase=L"SystemTable console handles expose real input, extended input and output protocols";
	efi_system_table*system=console_probe.system;
	efi_boot_services*boot=console_probe.boot;
	bool connected=system->con_stdin&&system->con_stdout&&system->con_stderr&&system->con_stdin_handle&&
		system->con_stdout_handle&&system->con_stderr_handle;
	if(!console_valid(connected,L"SystemTable has missing console devices"))return false;
	if(!console_status(boot->handle_proto(system->con_stdin_handle,&input_guid,(void**)&console_probe.input),EFI_SUCCESS)||
		!console_status(boot->handle_proto(system->con_stdin_handle,&input_ex_guid,(void**)&console_probe.input_ex),EFI_SUCCESS)||
		!console_status(boot->handle_proto(system->con_stdout_handle,&output_guid,(void**)&console_probe.output),EFI_SUCCESS))return false;
	efi_simple_text_output_protocol*error=NULL;
	if(!console_status(boot->handle_proto(system->con_stderr_handle,&output_guid,(void**)&error),EFI_SUCCESS))return false;
	bool linked=console_probe.input==system->con_stdin&&console_probe.output==system->con_stdout&&error==system->con_stderr;
	if(!console_valid(linked,L"SystemTable console pointers and installed interfaces differ"))return false;
	efi_simple_text_input_ex_protocol*extended=console_probe.input_ex;
	bool methods=extended&&extended->reset&&extended->read_key_stroke_ex&&extended->wait_for_key_ex&&
		extended->set_state&&extended->register_key_notify&&extended->unregister_key_notify;
	return console_valid(methods&&console_probe.input->wait_for_key,L"console input or extended-input methods/events are missing");
}

static bool input_validation(void){
	console_probe.phase=L"input Reset empties queues and ReadKeyStroke validates This and output buffers";
	efi_simple_text_input_protocol*input=console_probe.input;
	efi_simple_text_input_ex_protocol*extended=console_probe.input_ex;
	efi_input_key key={0};
	efi_key_data data={0};
	if(!console_status(input->reset(input,false),EFI_SUCCESS)||!console_status(extended->reset(extended,true),EFI_SUCCESS)||
		!console_status(input->read_key_stroke(input,&key),EFI_NOT_READY)||
		!console_status(extended->read_key_stroke_ex(extended,&data),EFI_NOT_READY))return false;
	if(!console_status(input->read_key_stroke(NULL,&key),EFI_INVALID_PARAMETER)||
		!console_status(input->read_key_stroke((void*)1,&key),EFI_INVALID_PARAMETER)||
		!console_status(input->read_key_stroke((void*)console_probe.output,&key),EFI_INVALID_PARAMETER)||
		!console_status(input->read_key_stroke(input,NULL),EFI_INVALID_PARAMETER)||
		!console_status(input->read_key_stroke(input,(void*)1),EFI_INVALID_PARAMETER)||
		!console_status(extended->read_key_stroke_ex(extended,NULL),EFI_INVALID_PARAMETER)||
		!console_status(extended->read_key_stroke_ex(extended,(void*)1),EFI_INVALID_PARAMETER)||
		!console_status(extended->set_state(extended,NULL),EFI_INVALID_PARAMETER))return false;
	if(!console_status(console_probe.boot->check_event(input->wait_for_key),EFI_NOT_READY)||
		!console_status(console_probe.boot->check_event(extended->wait_for_key_ex),EFI_NOT_READY))return false;
	return true;
}

static bool injected_input(void){
	console_probe.phase=L"real serial bytes decode immediately into Basic/Ex shared keystrokes";
	static const efi_input_key expected[CONSOLE_KEY_COUNT]={
		[CONSOLE_KEY_ASCII]={SCAN_NULL,L'a'},
		[CONSOLE_KEY_SCAN]={SCAN_UP,CHAR_NULL},
		[CONSOLE_KEY_TAB]={SCAN_NULL,CHAR_TAB},
		[CONSOLE_KEY_UTF8]={SCAN_NULL,L'\u00E9'},
		[CONSOLE_KEY_RETURN]={SCAN_NULL,CHAR_CARRIAGE_RETURN},
	};
	efi_simple_text_input_protocol*input=console_probe.input;
	efi_simple_text_input_ex_protocol*extended=console_probe.input_ex;
	if(!console_status(console_probe.output->output_string(console_probe.output,L"EFI console input ready\r\n"),EFI_SUCCESS))return false;
	for(console_input_slot slot=CONSOLE_KEY_ASCII;slot<CONSOLE_KEY_COUNT;slot++){
		efi_event events[]={input->wait_for_key,extended->wait_for_key_ex};
		uintn_t index=UINTN_MAX;
		if(!console_status(console_probe.boot->wait_for_event(2,events,&index),EFI_SUCCESS)||
			!console_valid(index<2,L"WaitForKey returned an invalid event index"))return false;
		efi_input_key key={0};
		if(slot==CONSOLE_KEY_SCAN||slot==CONSOLE_KEY_UTF8){
			efi_key_data data={0};
			if(!console_status(extended->read_key_stroke_ex(extended,&data),EFI_SUCCESS))return false;
			key=data.key;
		}else{
			if(slot==CONSOLE_KEY_ASCII&&!console_status(input->read_key_stroke(input,(void*)1),EFI_INVALID_PARAMETER))return false;
			if(!console_status(input->read_key_stroke(input,&key),EFI_SUCCESS))return false;
		}
		bool matches=key.scan_code==expected[slot].scan_code&&key.unicode_char==expected[slot].unicode_char;
		if(!console_valid(matches,L"serial key decoding, UTF8 state or shared Basic/Ex input queue differs"))return false;
		if(slot==CONSOLE_KEY_ASCII){
			efi_status status=console_probe.output->output_string(console_probe.output,L"EFI console first key received\r\n");
			if(!console_status(status,EFI_SUCCESS))return false;
		}
	}
	efi_input_key key={0};
	efi_key_data data={0};
	if(!console_status(input->read_key_stroke(input,&key),EFI_NOT_READY)||
		!console_status(extended->read_key_stroke_ex(extended,&data),EFI_NOT_READY)||
		!console_status(console_probe.boot->check_event(input->wait_for_key),EFI_NOT_READY)||
		!console_status(console_probe.boot->check_event(extended->wait_for_key_ex),EFI_NOT_READY))return false;
	return true;
}

static void output_hex(uint64_t value){
	static const char16 digits[]=L"0123456789abcdef";
	char16 text[19]={L'0',L'x'};
	for(unsigned i=0;i<16;i++)text[2+i]=digits[(value>>(60-i*4))&15];
	(void)console_probe.output->output_string(console_probe.output,text);
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_LOAD_ERROR;
	console_probe.system=system;
	console_probe.boot=system->boot_services;
	console_probe.image=image;
	console_probe.output=system->con_stdout;
	if(!protocols()||!input_validation()||!console_output_tests()||!injected_input()||!console_keynotify_tests())goto failed;
	return console_probe.output->output_string(console_probe.output,L"EFI console service probe passed\r\n");
failed:
	(void)console_probe.output->output_string(console_probe.output,L"EFI console probe failed: ");
	(void)console_probe.output->output_string(console_probe.output,(char16*)console_probe.phase);
	(void)console_probe.output->output_string(console_probe.output,L"; ");
	(void)console_probe.output->output_string(console_probe.output,(char16*)console_probe.failure);
	(void)console_probe.output->output_string(console_probe.output,L"; actual ");
	output_hex(console_probe.actual);
	(void)console_probe.output->output_string(console_probe.output,L" expected ");
	output_hex(console_probe.expected);
	(void)console_probe.output->output_string(console_probe.output,L"\r\n");
	if(console_probe.notify_handle)(void)console_probe.input_ex->unregister_key_notify(console_probe.input_ex,console_probe.notify_handle);
	return EFI_COMPROMISED_DATA;
}
