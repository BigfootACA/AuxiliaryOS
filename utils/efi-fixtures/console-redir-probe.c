/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/protocols/simple_text_input.h>
#include<efi/protocols/simple_text_input_ex.h>
#include<efi/protocols/simple_text_output.h>

const efi_guid gEfiSimpleTextInputExProtocolGuid=
	EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_GUID;

#define REDIR_APP_LINE_CAPACITY 33U
#define REDIR_APP_STALL_US 20000U
#define REDIR_APP_POLLS 3500U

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

static efi_system_table*system;

static bool say(const char16*text){
	return system->con_stdout->output_string(system->con_stdout,(char16*)text)==EFI_SUCCESS;
}

static efi_status fail(const char16*phase){
	(void)say(L"REDIR-APP FAIL ");
	(void)say(phase);
	(void)say(L"\r\n");
	return EFI_COMPROMISED_DATA;
}

/*
 * Collect the redirected keystrokes until the injected carriage return.
 * Scan-only keys end the line: the fixture injects printable ASCII only.
 */
static bool collect(char16*line,unsigned*length){
	unsigned polls=0,got=0;
	*length=0;
	while(got<REDIR_APP_LINE_CAPACITY-1){
		efi_input_key key={0};
		efi_status status=system->con_stdin->read_key_stroke(
			system->con_stdin,&key);
		if(status==EFI_NOT_READY){
			if(++polls>=REDIR_APP_POLLS)return false;
			(void)system->boot_services->stall(REDIR_APP_STALL_US);
			continue;
		}
		if(status!=EFI_SUCCESS)return false;
		polls=0;
		if(key.unicode_char==CHAR_CARRIAGE_RETURN)break;
		if(key.scan_code||key.unicode_char<0x20)return false;
		line[got++]=key.unicode_char;
	}
	*length=got;
	return got!=0;
}

static bool extended_not_ready(void){
	efi_simple_text_input_ex_protocol*input=NULL;
	efi_status status=system->boot_services->locate_proto(
		&gEfiSimpleTextInputExProtocolGuid,NULL,(void**)&input);
	if(status!=EFI_SUCCESS||!input||!input->read_key_stroke_ex)return false;
	efi_key_data key={.key={.scan_code=0x5a,.unicode_char=L'X'}};
	return input->read_key_stroke_ex(input,&key)==EFI_NOT_READY&&
		key.key.scan_code==0x5a&&key.key.unicode_char==L'X';
}

efi_status efi_entry(efi_handle image,efi_system_table*table){
	(void)image;
	if(!table||!table->boot_services||!table->con_stdin||!table->con_stdout||!table->con_stderr)
		return EFI_LOAD_ERROR;
	system=table;
	if(!say(L"REDIR-APP READY\r\n"))return EFI_DEVICE_ERROR;
	if(!extended_not_ready())return fail(L"extended input not-ready");
	char16 line[REDIR_APP_LINE_CAPACITY];
	unsigned length=0;
	if(!collect(line,&length))return fail(L"redirected input");
	line[length]=0;
	if(!say(L"REDIR-APP ECHO ")||!say(line)||!say(L"\r\n"))return EFI_DEVICE_ERROR;
	if(system->con_stderr->output_string(system->con_stderr,(char16*)L"REDIR-APP STDERR\r\n")!=EFI_SUCCESS)
		return fail(L"redirected stderr");
	if(!say(L"REDIR-APP PASS\r\n"))return EFI_DEVICE_ERROR;
	return EFI_SUCCESS;
}
