/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"input-contract.h"

input_probe_context input_probe={.phase=L"initialization",.notify_valid=true};
static const efi_guid path_guid=EFI_DEVICE_PATH_PROTOCOL_GUID;
static const efi_guid identity_guid=EFI_INPUT_DEVICE_PATH_GUID;
static const efi_guid basic_guid=EFI_SIMPLE_TEXT_INPUT_PROTOCOL_GUID;
static const efi_guid extended_guid=EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_GUID;
static const efi_guid relative_guid=EFI_SIMPLE_POINTER_PROTOCOL_GUID;
static const efi_guid absolute_guid=EFI_ABSOLUTE_POINTER_PROTOCOL_GUID;

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*output=destination;
	const uint8_t*input=source;
	for(size_t index=0;index<size;index++)output[index]=input[index];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*output=destination;
	for(size_t index=0;index<size;index++)output[index]=(uint8_t)value;
	return destination;
}

static void failure(uint64_t actual,uint64_t expected,const char16*message){
	if(input_probe.failed)return;
	input_probe.failed=true;
	input_probe.failure_phase=input_probe.phase;
	input_probe.failure=message;
	input_probe.actual=actual;
	input_probe.expected=expected;
}

bool input_status(efi_status actual,efi_status expected){
	if(actual==expected)return true;
	failure(actual,expected,L"unexpected service status");
	return false;
}

bool input_number(uint64_t actual,uint64_t expected,const char16*message){
	if(actual==expected)return true;
	failure(actual,expected,message);
	return false;
}

bool input_valid(bool condition,const char16*message){
	if(condition)return true;
	failure(EFI_COMPROMISED_DATA,EFI_SUCCESS,message);
	return false;
}

bool input_checkpoint(const char16*text){
	return input_status(input_probe.system->con_stdout->output_string(input_probe.system->con_stdout,(char16*)text),EFI_SUCCESS);
}

static bool guid_equal(const void*left,const efi_guid*right){
	const uint8_t*a=left,*b=(const void*)right;
	for(size_t index=0;index<sizeof(efi_guid);index++)if(a[index]!=b[index])return false;
	return true;
}

static const efi_input_device_path*input_identity(const efi_device_path_protocol*path){
	const uint8_t*bytes=(const void*)path;
	size_t offset=0;
	if(!path)return NULL;
	while(offset+sizeof(*path)<=EFI_INPUT_PROBE_PATH_MAX){
		const efi_device_path_protocol*node=(const void*)(bytes+offset);
		if(node->length<sizeof(*node)||node->length>EFI_INPUT_PROBE_PATH_MAX-offset)return NULL;
		if(node->type==END_DEVICE_PATH_TYPE)return NULL;
		if(node->type==HARDWARE_DEVICE_PATH&&node->sub_type==HW_VENDOR_DP&&node->length>=sizeof(vendor_device_path)){
			const void*guid=bytes+offset+offsetof(vendor_device_path,guid);
			if(guid_equal(guid,&identity_guid)){
				if(!input_valid(node->length==sizeof(efi_input_device_path),L"input identity is not a complete 40-byte vendor node"))return NULL;
				return (const void*)node;
			}
		}
		offset+=node->length;
	}
	return NULL;
}

static bool optional_protocol(efi_handle handle,const efi_guid*guid,void**protocol){
	*protocol=NULL;
	efi_status status=input_probe.boot->handle_proto(handle,guid,protocol);
	if(status==EFI_SUCCESS)return input_valid(*protocol!=NULL,L"successful HandleProtocol returned a null interface");
	if(status==EFI_UNSUPPORTED||status==EFI_NOT_FOUND)return true;
	return input_status(status,EFI_UNSUPPORTED);
}

static bool select_devices(void){
	input_probe.phase=L"discover real input vendor identities and protocol combinations";
	uintn_t count=0;
	if(!input_status(input_probe.boot->locate_handle_buffer(search_by_protocol,&path_guid,NULL,&count,&input_probe.handles),EFI_SUCCESS))return false;
	if(!input_valid(count&&input_probe.handles,L"device-path handle inventory is empty"))return false;
	for(uintn_t index=0;index<count;index++){
		efi_device_path_protocol*path=NULL;
		if(!input_status(input_probe.boot->handle_proto(input_probe.handles[index],&path_guid,(void**)&path),EFI_SUCCESS))return false;
		const efi_input_device_path*identity=input_identity(path);
		if(input_probe.failed)return false;
		if(!identity)continue;
		if(!input_valid(identity->endpoint!=0,L"physical input identity has no stable endpoint ID"))return false;
		efi_simple_text_input_protocol*basic=NULL;
		efi_simple_text_input_ex_protocol*extended=NULL;
		efi_simple_pointer_protocol*relative=NULL;
		efi_absolute_pointer_protocol*absolute=NULL;
		efi_handle handle=input_probe.handles[index];
		if(!optional_protocol(handle,&basic_guid,(void**)&basic)||!optional_protocol(handle,&extended_guid,(void**)&extended)||
			!optional_protocol(handle,&relative_guid,(void**)&relative)||!optional_protocol(handle,&absolute_guid,(void**)&absolute))return false;
		if(basic&&extended&&!input_probe.extended){
			if(!input_valid(basic->reset&&basic->read_key_stroke&&basic->wait_for_key&&extended->reset&&extended->read_key_stroke_ex&&
				extended->wait_for_key_ex&&extended->set_state&&extended->register_key_notify&&extended->unregister_key_notify,
				L"physical keyboard lacks complete Basic/Ex methods and events"))return false;
			input_probe.basic=basic;
			input_probe.extended=extended;
			input_probe.keyboard_id=identity->endpoint;
		}
		if(relative&&relative->mode&&relative->mode->res_x&&relative->mode->res_y&&!input_probe.relative){
			if(!input_valid(relative->reset&&relative->get_state&&relative->wait_for_input,L"relative pointer lacks methods or wait event"))return false;
			input_probe.relative=relative;
			input_probe.relative_mode=relative->mode;
			input_probe.saved_relative=*relative->mode;
			input_probe.relative_id=identity->endpoint;
		}
		if(absolute&&absolute->mode&&!input_probe.absolute){
			if(!input_valid(absolute->reset&&absolute->get_state&&absolute->wait_for_input&&absolute->mode->abs_max_x>absolute->mode->abs_min_x&&
				absolute->mode->abs_max_y>absolute->mode->abs_min_y,L"absolute pointer lacks usable actual axis ranges or methods"))return false;
			input_probe.absolute=absolute;
			input_probe.absolute_mode=absolute->mode;
			input_probe.saved_absolute=*absolute->mode;
			input_probe.absolute_id=identity->endpoint;
		}
	}
	if(!input_status(input_probe.boot->free_pool(input_probe.handles),EFI_SUCCESS))return false;
	input_probe.handles=NULL;
	return input_valid(input_probe.extended&&input_probe.relative&&input_probe.absolute,L"actual keyboard, raw mouse or tablet identity/protocol set missing");
}

static bool leap(unsigned year){
	return !(year%4)&&(year%100||!(year%400));
}

bool input_timestamp(uint64_t*microseconds){
	efi_time time={0};
	if(!input_status(input_probe.system->runtime_services->get_time(&time,NULL),EFI_SUCCESS))return false;
	bool valid=time.year>=1900&&time.year<=9999&&time.month>=1&&time.month<=12&&time.day>=1&&time.day<=31&&
		time.hour<24&&time.minute<60&&time.second<60&&time.nanosecond<1000000000;
	if(!input_valid(valid,L"GetTime returned invalid timeout clock fields"))return false;
	static const unsigned months[]={31,28,31,30,31,30,31,31,30,31,30,31};
	uint64_t days=0;
	for(unsigned year=1900;year<time.year;year++)days+=leap(year)?366:365;
	for(unsigned month=1;month<time.month;month++)days+=months[month-1]+(month==2&&leap(time.year));
	days+=time.day-1;
	*microseconds=(((days*24+time.hour)*60+time.minute)*60+time.second)*1000000+time.nanosecond/1000;
	return true;
}

bool input_wait(efi_event event){
	uint64_t before=0,after=0;
	if(!input_timestamp(&before))return false;
	if(!input_status(input_probe.boot->create_event(EVT_TIMER,TPL_APPLICATION,NULL,NULL,&input_probe.timer),EFI_SUCCESS))return false;
	if(!input_status(input_probe.boot->set_timer(input_probe.timer,timer_relative,(uint64_t)EFI_INPUT_PROBE_TIMEOUT_US*10),EFI_SUCCESS))return false;
	efi_event events[]={event,input_probe.timer};
	uintn_t selected=UINTN_MAX;
	efi_status waited=input_probe.boot->wait_for_event(ARRAY_SIZE(events),events,&selected);
	efi_status closed=input_probe.boot->close_event(input_probe.timer);
	if(closed==EFI_SUCCESS)input_probe.timer=NULL;
	if(!input_status(waited,EFI_SUCCESS)||!input_status(closed,EFI_SUCCESS))return false;
	if(!input_valid(selected<ARRAY_SIZE(events),L"WaitForEvent selected an invalid array index"))return false;
	if(selected)return input_status(EFI_TIMEOUT,EFI_SUCCESS);
	if(!input_timestamp(&after))return false;
	if(!input_valid(after>=before&&after-before<=EFI_INPUT_PROBE_TIMEOUT_US+2000000U,L"input WaitForEvent exceeded its bounded RTC/timer guard"))
		return false;
	return input_status(input_probe.boot->check_event(event),EFI_SUCCESS)&&input_status(input_probe.boot->check_event(event),EFI_SUCCESS);
}

bool input_event_quiet(efi_event event){
	uint64_t before=0,now=0;
	if(!input_timestamp(&before))return false;
	for(unsigned attempt=0;attempt<500;attempt++){
		if(!input_status(input_probe.boot->check_event(event),EFI_NOT_READY)||!input_timestamp(&now))return false;
		if(!input_valid(now>=before,L"input timeout clock moved backwards"))return false;
		if(now-before>=EFI_INPUT_PROBE_QUIET_US)return true;
		if(!input_status(input_probe.boot->stall(1000),EFI_SUCCESS))return false;
	}
	return input_valid(false,L"RTC/Stall quiet-input timeout guard did not progress");
}

static void output_hex(uint64_t value){
	static const char16 digits[]=L"0123456789abcdef";
	char16 text[19]={L'0',L'x'};
	for(unsigned index=0;index<16;index++)text[index+2]=digits[(value>>(60-index*4))&15];
	(void)input_probe.system->con_stdout->output_string(input_probe.system->con_stdout,text);
}

static bool cleanup(void){
	bool success=true;
	input_probe.phase=L"restore native input probe resources and writable public pointers";
	if(input_probe.relative){
		input_probe.relative->mode=input_probe.relative_mode;
		*input_probe.relative_mode=input_probe.saved_relative;
	}
	if(input_probe.absolute){
		input_probe.absolute->mode=input_probe.absolute_mode;
		*input_probe.absolute_mode=input_probe.saved_absolute;
	}
	if(!input_keyboard_cleanup())success=false;
	if(input_probe.timer){
		if(!input_status(input_probe.boot->close_event(input_probe.timer),EFI_SUCCESS))success=false;
		else input_probe.timer=NULL;
	}
	if(input_probe.handles){
		if(!input_status(input_probe.boot->free_pool(input_probe.handles),EFI_SUCCESS))success=false;
		else input_probe.handles=NULL;
	}
	return success;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	(void)image;
	if(!system||!system->boot_services||!system->runtime_services||!system->runtime_services->get_time||!system->con_stdout||!system->con_stdin)
		return EFI_LOAD_ERROR;
	input_probe.system=system;
	input_probe.boot=system->boot_services;
	if(!select_devices()||!input_keyboard_tests()||!input_pointer_tests()||!input_standard_keyboard_test())goto failed;
	if(!cleanup())goto failed;
	return system->con_stdout->output_string(system->con_stdout,L"EFI physical input service probe passed\r\n");
failed:
	(void)cleanup();
	(void)system->con_stdout->output_string(system->con_stdout,L"EFI physical input probe failed: ");
	(void)system->con_stdout->output_string(system->con_stdout,(char16*)input_probe.failure_phase);
	(void)system->con_stdout->output_string(system->con_stdout,L"; ");
	(void)system->con_stdout->output_string(system->con_stdout,(char16*)input_probe.failure);
	(void)system->con_stdout->output_string(system->con_stdout,L"; actual ");
	output_hex(input_probe.actual);
	(void)system->con_stdout->output_string(system->con_stdout,L" expected ");
	output_hex(input_probe.expected);
	(void)system->con_stdout->output_string(system->con_stdout,L"\r\n");
	return EFI_COMPROMISED_DATA;
}
