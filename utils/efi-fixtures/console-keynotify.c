/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"console-contract.h"

static efi_status notify(efi_key_data*key){
	if(!key)return EFI_INVALID_PARAMETER;
	console_probe.notify_key=*key;
	efi_boot_services*boot=console_probe.boot;
	efi_tpl previous=boot->raise_tpl(TPL_HIGH_LEVEL);
	console_probe.notify_tpl=previous;
	boot->restore_tpl(previous);
	console_probe.nested_status=console_probe.output->test_string(console_probe.output,L"key callback");
	uint32_t crc=0;
	if(console_probe.nested_status==EFI_SUCCESS)console_probe.nested_status=boot->calculate_crc32("123456789",9,&crc);
	console_probe.notify_crc=crc;
	void*pool=NULL;
	if(console_probe.nested_status==EFI_SUCCESS)console_probe.nested_status=boot->alloc_pool(efi_bs_data,32,&pool);
	if(console_probe.nested_status==EFI_SUCCESS)console_probe.nested_status=boot->free_pool(pool);
	console_probe.unload_status=boot->unload_image(console_probe.image);
	unsigned calls=console_probe.notify_calls+1;
	__atomic_store_n(&console_probe.notify_calls,calls,__ATOMIC_RELEASE);
	return EFI_SUCCESS;
}

static bool registration_validation(efi_simple_text_input_ex_protocol*input,efi_key_data*key){
	void*handle=NULL;
	if(!console_status(input->register_key_notify(input,NULL,notify,&handle),EFI_INVALID_PARAMETER)||
		!console_status(input->register_key_notify(input,(void*)1,notify,&handle),EFI_INVALID_PARAMETER)||
		!console_status(input->register_key_notify(input,key,NULL,&handle),EFI_INVALID_PARAMETER)||
		!console_status(input->register_key_notify(input,key,(void*)1,&handle),EFI_INVALID_PARAMETER)||
		!console_status(input->register_key_notify(input,key,notify,NULL),EFI_INVALID_PARAMETER)||
		!console_status(input->register_key_notify(input,key,notify,(void*)1),EFI_INVALID_PARAMETER)||
		!console_status(input->unregister_key_notify(input,NULL),EFI_INVALID_PARAMETER)||
		!console_status(input->unregister_key_notify(input,(void*)1),EFI_INVALID_PARAMETER))return false;
	return true;
}

bool console_keynotify_tests(void){
	console_probe.phase=L"key-notify duplicate registration and real serial callback delivery";
	efi_simple_text_input_ex_protocol*input=console_probe.input_ex;
	efi_boot_services*boot=console_probe.boot;
	efi_key_data pattern={.key={SCAN_NULL,L'b'}};
	if(!registration_validation(input,&pattern))return false;
	if(!console_status(input->register_key_notify(input,&pattern,notify,&console_probe.notify_handle),EFI_SUCCESS))return false;
	void*duplicate=NULL;
	if(!console_status(input->register_key_notify(input,&pattern,notify,&duplicate),EFI_SUCCESS)||
		!console_valid(duplicate&&duplicate==console_probe.notify_handle,L"duplicate key/function registration returned a different handle"))return false;
	if(!console_status(console_probe.output->output_string(console_probe.output,L"EFI console notify ready\r\n"),EFI_SUCCESS))return false;
	efi_event event=input->wait_for_key_ex;
	uintn_t index=UINTN_MAX;
	if(!console_status(boot->wait_for_event(1,&event,&index),EFI_SUCCESS)||!console_valid(!index,L"WaitForKeyEx returned an invalid index"))return false;
	efi_key_data key={0};
	if(!console_status(input->read_key_stroke_ex(input,&key),EFI_SUCCESS)||
		!console_valid(key.key.scan_code==SCAN_NULL&&key.key.unicode_char==L'b',L"notification key differed from the injected b"))return false;
	for(unsigned attempt=0;attempt<500&&!__atomic_load_n(&console_probe.notify_calls,__ATOMIC_ACQUIRE);attempt++)
		if(!console_status(boot->stall(1000),EFI_SUCCESS))return false;
	bool callback=console_probe.notify_calls==1&&console_probe.notify_key.key.scan_code==SCAN_NULL&&
		console_probe.notify_key.key.unicode_char==L'b'&&console_probe.notify_tpl>=TPL_APPLICATION&&console_probe.notify_tpl<=TPL_CALLBACK&&
		console_probe.nested_status==EFI_SUCCESS&&console_probe.notify_crc==0xCBF43926U&&console_probe.unload_status==EFI_ACCESS_DENIED;
	if(!console_valid(callback,L"key callback count, copied key, TPL, nested service or image pin differs"))return false;
	console_probe.phase=L"unregister removes duplicated key notification and invalidates its handle";
	void*registered=console_probe.notify_handle;
	if(!console_status(input->unregister_key_notify(input,registered),EFI_SUCCESS))return false;
	console_probe.notify_handle=NULL;
	if(!console_status(input->unregister_key_notify(input,registered),EFI_INVALID_PARAMETER)||
		!console_status(input->reset(input,false),EFI_SUCCESS)||
		!console_status(input->read_key_stroke_ex(input,&key),EFI_NOT_READY)||
		!console_status(boot->check_event(input->wait_for_key_ex),EFI_NOT_READY))return false;
	console_probe.phase=L"Reset discards a host-injected pending key without requiring it to be read";
	if(!console_status(console_probe.output->output_string(console_probe.output,L"EFI console reset ready\r\n"),EFI_SUCCESS))return false;
	event=input->wait_for_key_ex;
	index=UINTN_MAX;
	if(!console_status(boot->wait_for_event(1,&event,&index),EFI_SUCCESS)||!console_valid(!index,L"pending key did not wake WaitForKeyEx"))return false;
	if(!console_status(input->reset(input,true),EFI_SUCCESS)||!console_status(input->read_key_stroke_ex(input,&key),EFI_NOT_READY)||
		!console_status(boot->check_event(input->wait_for_key_ex),EFI_NOT_READY))return false;
	efi_input_key basic={0};
	if(!console_status(console_probe.input->read_key_stroke(console_probe.input,&basic),EFI_NOT_READY)||
		!console_status(boot->check_event(console_probe.input->wait_for_key),EFI_NOT_READY))return false;
	return true;
}
