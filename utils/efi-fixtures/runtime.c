/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>

static const char16*volatile message=L"EFI runtime service probe passed\r\n";

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*output=destination;
	for(size_t i=0;i<size;i++)output[i]=(uint8_t)value;
	return destination;
}

static bool bytes_equal(const uint8_t*left,const uint8_t*right,size_t size){
	for(size_t i=0;i<size;i++)if(left[i]!=right[i])return false;
	return true;
}

static bool name_equal(const char16*left,const char16*right){
	for(size_t i=0;;i++){
		if(left[i]!=right[i])return false;
		if(!left[i])return true;
	}
}

efi_status efi_entry(efi_handle handle,efi_system_table*system){
	const char16 name[]=L"AuxiliaryOSRuntimeTest";
	const efi_guid vendor={0x0f6ec9ce,0x1c5d,0x4a1f,{0x9b,0x6b,0x31,0x75,0xa8,0x21,0x4e,0x4a}};
	const uint8_t expected[]={0x13,0x37,0x42,0x99};
	efi_runtime_services*runtime;
	efi_time time={0};
	efi_time invalid_time={.year=1899,.month=1,.day=1};
	efi_time_capabilities capabilities={0};
	uint8_t actual[sizeof(expected)]={0};
	char16 enumerated[512]={0};
	efi_guid cursor={0};
	uint32_t attributes=0,first_count=0,second_count=0;
	uintn_t size=sizeof(actual);
	uint64_t maximum=0,remaining=0,variable_max=0;
	efi_event timer_event=NULL;
	efi_event events[1]={0};
	efi_event manual=NULL;
	uintn_t event_index=~(uintn_t)0;
	if(!handle||!system||(runtime=system->runtime_services)==NULL)return EFI_LOAD_ERROR;
	if(runtime->get_time(&time,&capabilities)!=EFI_SUCCESS||time.year<1900||time.month<1||time.month>12||
		time.day<1||time.day>31||time.hour>23||time.minute>59||time.second>59)return EFI_DEVICE_ERROR;
	if(runtime->set_time(&invalid_time)!=EFI_INVALID_PARAMETER)return EFI_COMPROMISED_DATA;
	if(system->boot_services->create_event(EVT_TIMER,TPL_CALLBACK,NULL,NULL,&timer_event)!=EFI_SUCCESS||
		system->boot_services->set_timer(timer_event,timer_relative,10000)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	events[0]=timer_event;
	if(system->boot_services->wait_for_event(1,events,&event_index)!=EFI_SUCCESS||event_index!=0||
		system->boot_services->check_event(timer_event)!=EFI_NOT_READY||
		system->boot_services->signal_event(timer_event)!=EFI_SUCCESS||
		system->boot_services->check_event(timer_event)!=EFI_SUCCESS||
		system->boot_services->close_event(timer_event)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(system->boot_services->create_event(0,0,NULL,NULL,&manual)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(system->boot_services->signal_event(manual)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	events[0]=manual;
	efi_tpl saved=system->boot_services->raise_tpl(TPL_CALLBACK);
	efi_status wait_status=system->boot_services->wait_for_event(1,events,&event_index);
	system->boot_services->restore_tpl(saved);
	if(wait_status!=EFI_UNSUPPORTED||system->boot_services->wait_for_event(1,events,&event_index)!=EFI_SUCCESS||event_index)
		return EFI_COMPROMISED_DATA;
	if(system->boot_services->close_event(manual)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(system->boot_services->create_event(0,0,NULL,NULL,(void*)1)!=EFI_INVALID_PARAMETER)return EFI_COMPROMISED_DATA;
	if(system->boot_services->create_event_ex(0,0,NULL,NULL,NULL,&manual)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(system->boot_services->close_event(manual)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(runtime->set_var(name,&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(expected),(void*)expected)!=EFI_SUCCESS)
		return EFI_DEVICE_ERROR;
	if(runtime->get_var(name,&vendor,&attributes,&size,actual)!=EFI_SUCCESS||size!=sizeof(expected)||
		attributes!=EFI_VARIABLE_BOOTSERVICE_ACCESS||!bytes_equal(actual,expected,sizeof(expected)))return EFI_COMPROMISED_DATA;
	if(runtime->set_var(name,&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(expected),(void*)1)!=EFI_INVALID_PARAMETER)
		return EFI_COMPROMISED_DATA;
	size=sizeof(actual);
	if(runtime->get_var(name,&vendor,NULL,&size,actual)!=EFI_SUCCESS||!bytes_equal(actual,expected,sizeof(expected)))
		return EFI_COMPROMISED_DATA;
	if(runtime->set_var(name,&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_APPEND_WRITE,0,NULL)!=EFI_SUCCESS)
		return EFI_COMPROMISED_DATA;
	size=sizeof(char16);
	if(runtime->get_next_var_name(&size,enumerated,&cursor)!=EFI_BUFFER_TOO_SMALL||size<=sizeof(char16)||enumerated[0])
		return EFI_COMPROMISED_DATA;
	bool found=false;
	for(unsigned i=0;i<1024;i++){
		size=sizeof(enumerated);
		efi_status status=runtime->get_next_var_name(&size,enumerated,&cursor);
		if(status==EFI_NOT_FOUND)break;
		if(status!=EFI_SUCCESS||size>sizeof(enumerated))return EFI_COMPROMISED_DATA;
		if(bytes_equal((const void*)&cursor,(const void*)&vendor,sizeof(vendor))&&name_equal(enumerated,name)){
			found=true;
			break;
		}
	}
	if(!found)return EFI_NOT_FOUND;
	enumerated[0]=L'X';
	size=sizeof(char16);
	if(runtime->get_next_var_name(&size,enumerated,&cursor)!=EFI_INVALID_PARAMETER)return EFI_COMPROMISED_DATA;
	if(runtime->query_var_info(EFI_VARIABLE_BOOTSERVICE_ACCESS,&maximum,&remaining,&variable_max)!=EFI_SUCCESS||
		!maximum||remaining>=maximum||variable_max<sizeof(expected))return EFI_COMPROMISED_DATA;
	if(runtime->query_var_info(EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_NON_VOLATILE,&maximum,&remaining,&variable_max)
		!=EFI_SUCCESS||!maximum||remaining>maximum||!variable_max)return EFI_COMPROMISED_DATA;
	if(runtime->get_next_high_mono_count(&first_count)!=EFI_SUCCESS||
		runtime->get_next_high_mono_count(&second_count)!=EFI_SUCCESS||second_count!=first_count+1)return EFI_COMPROMISED_DATA;
	if(runtime->set_var(name,&vendor,0,0,NULL)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	size=sizeof(actual);
	if(runtime->get_var(name,&vendor,NULL,&size,actual)!=EFI_NOT_FOUND)return EFI_COMPROMISED_DATA;
	return system->con_stdout->output_string(system->con_stdout,(char16*)message);
}
