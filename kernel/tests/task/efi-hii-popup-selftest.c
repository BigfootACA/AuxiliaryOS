/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-hii-popup-test"
#include"../../uefi/providers/hii/form-browser-private.h"
#include"../../uefi/providers/hii/keyword-private.h"
#include"../../uefi/providers/call-private.h"
#include"../../uefi/providers/console/console-private.h"
#include"../../uefi/providers/input/input-private.h"
#include"../../uefi/providers/input/keyboard-map.h"
#include"../../uefi/domain/domain-private.h"
#include"../../../utils/efi-fixtures/config-access-contract.h"
#include<kernel/firmware/efi-protocol.h>
#include<kernel/firmware/efi-variable.h>
#include<kernel/core/cmdline.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;
#define POPUP_OOM_UNITS (128U*1024U)
#define POPUP_FLUSH_WAIT_MS 2000
#define POPUP_EXIT_WAIT_MS 2000
#define POPUP_RUN_WAIT_MS 3000
#define POPUP_HELD_WAIT_MS 1000
#define POPUP_INPUT_WAIT_MS 5000

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static bool inject_task_start_failure;

static int noop_task(void*data){
	(void)data;
	return 0;
}

static int selftest_task_start(task*worker){
	if(inject_task_start_failure)return EBUSY;
	return task_start(worker);
}

static void discard_kernel_task(task**worker,task**pin){
	if(*worker)task_free(*worker);
	if(*pin)task_put(*pin);
	*worker=NULL;
	*pin=NULL;
}

static void discard_user_task(task**child,task**pin){
	if(*child)(void)user_task_discard(*child);
	if(*pin)task_put(*pin);
	*child=NULL;
	*pin=NULL;
}

static size_t wait_events_timeout(
	efi_domain*domain,const uintn_t*handles,size_t count,uint64_t timeout_ms
){
	uintn_t timer=0;
	if(efi_event_create(domain,EVT_TIMER,0,0,0,&timer)!=EFI_SUCCESS)return count;
	if(efi_event_set_timer(domain,timer,timer_relative,timeout_ms*10000)!=EFI_SUCCESS){
		(void)efi_event_close(domain,timer);
		return count;
	}
	uintn_t waits[4]={0};
	size_t copied=count<3?count:3;
	for(size_t i=0;i<copied;i++)waits[i]=handles[i];
	waits[copied]=timer;
	size_t index=copied;
	efi_status status=efi_event_wait(domain,waits,copied+1,&index);
	(void)efi_event_close(domain,timer);
	return status==EFI_SUCCESS&&index<copied?index:count;
}

static bool guest_sync_done(efi_domain*domain,uintn_t*done){
	static const efi_guid guid=CONFIG_BROWSER_FORMSET_GUID;
	return efi_event_create(domain,0,0,0,0,done)==EFI_SUCCESS&&
		efi_variable_set(domain,L"ConfigDone",&guid,
			EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(*done),done)==EFI_SUCCESS;
}

static bool guest_sync_gate(efi_domain*domain,uintn_t gate[2]){
	static const efi_guid guid=CONFIG_BROWSER_FORMSET_GUID;
	return efi_event_create(domain,0,0,0,0,&gate[0])==EFI_SUCCESS&&
		efi_event_create(domain,0,0,0,0,&gate[1])==EFI_SUCCESS&&
		efi_variable_set(domain,L"ConfigGate",&guid,
			EFI_VARIABLE_BOOTSERVICE_ACCESS,2*sizeof(uintn_t),gate)==EFI_SUCCESS;
}

static bool guest_sync_late_gate(efi_domain*domain,uintn_t gate[3]){
	static const efi_guid guid=CONFIG_BROWSER_FORMSET_GUID;
	return efi_event_create(domain,0,0,0,0,&gate[0])==EFI_SUCCESS&&
		efi_event_create(domain,0,0,0,0,&gate[1])==EFI_SUCCESS&&
		efi_event_create(domain,0,0,0,0,&gate[2])==EFI_SUCCESS&&
		efi_variable_set(domain,L"ConfigGate",&guid,
			EFI_VARIABLE_BOOTSERVICE_ACCESS,3*sizeof(uintn_t),gate)==EFI_SUCCESS;
}

static void release_domain(void*data){
	efi_domain_unref(data);
}

static unsigned start_failure_domain_releases;

static void release_domain_counted(void*data){
	start_failure_domain_releases++;
	efi_domain_unref(data);
}

static task*start_guest(efi_domain*domain,const char*mode);
static efi_input_device*wait_keyboard(efi_domain*domain,efi_input_state**out);
static void keyboard_press(efi_input_device*device,unsigned code);

static efi_hii_list*record_add(efi_hii_database*hii,const char16*message,size_t units){
	size_t language=sizeof("en-US");
	size_t header_size=sizeof(efi_hii_string_package_hdr);
	size_t string_bytes=(units+1)*sizeof(char16);
	size_t strings_size=header_size+language+1+string_bytes+1;
	size_t total=sizeof(efi_hii_package_list_header)+strings_size+sizeof(uint32_t);
	uint8_t*bytes=calloc(1,total);
	if(!bytes)return NULL;
	efi_hii_package_list_header list={
		.guid={0x11223344,0x5566,0x7788,{0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff,0x00}},
		.length=total,
	};
	memcpy(bytes,&list,sizeof(list));
	size_t at=sizeof(list);
	efi_hii_string_package_hdr header={
		.header={.length=strings_size,.type=EFI_HII_PACKAGE_STRINGS},
		.hdr_size=header_size+language,
		.string_info_offset=header_size+language,
		.language_name=0,
	};
	memcpy(bytes+at,&header,sizeof(header));
	at+=sizeof(header);
	memcpy(bytes+at,"en-US",language);
	at+=language;
	bytes[at++]=EFI_HII_SIBT_STRING_UCS2;
	for(size_t i=0;i<units;i++){
		char16 unit=message?message[i]:L'A';
		memcpy(bytes+at,&unit,sizeof(unit));
		at+=sizeof(unit);
	}
	at+=sizeof(char16);
	bytes[at++]=EFI_HII_SIBT_END;
	uint32_t end=(uint32_t)EFI_HII_PACKAGE_END<<EFI_HII_PACKAGE_TYPE_SHIFT|sizeof(uint32_t);
	memcpy(bytes+at,&end,sizeof(end));
	at+=sizeof(end);
	if(at!=total){
		free(bytes);
		return NULL;
	}
	efi_hii_list*record=zalloc(sizeof(*record));
	if(!record){
		free(bytes);
		return NULL;
	}
	record->handle=efi_hii_handle_new();
	record->bytes=bytes;
	record->size=total;
	record->live=true;
	list_obj_add(&hii->lists,&record->node);
	return record;
}

static void record_remove(efi_hii_database*hii,efi_hii_list*record){
	if(!hii||!record)return;
	list_obj_strip(&hii->lists,&record->node);
	free(record->bytes);
	free(record);
}

typedef struct popup_call_context{
	efi_form_browser_state*browser;
	uint64_t args[6];
	uint64_t epoch;
	completion finished;
	efi_status status;
	bool done;
}popup_call_context;

static int popup_call_worker(void*data){
	popup_call_context*context=data;
	context->status=efi_hii_popup_method_epoch(
		NULL,context->browser,context->args,context->epoch
	);
	__atomic_store_n(&context->done,true,__ATOMIC_RELEASE);
	complete(&context->finished);
	return 0;
}

typedef struct popup_prestart_context{
	efi_form_browser_state*browser;
	uint64_t args[6];
	uint64_t epoch;
	efi_status status;
	completion ready;
	completion release;
	completion finished;
}popup_prestart_context;

static int popup_prestart_worker(void*data){
	popup_prestart_context*context=data;
	complete(&context->ready);
	wait_for_completion(&context->release);
	context->status=efi_hii_popup_method_epoch(
		NULL,context->browser,context->args,context->epoch
	);
	complete(&context->finished);
	return 0;
}

typedef struct popup_acquire_context{
	efi_form_browser_state*browser;
	efi_status status;
	bool done;
}popup_acquire_context;

static int popup_acquire_worker(void*data){
	popup_acquire_context*context=data;
	uint64_t sequence=0;
	context->status=efi_hii_popup_acquire(context->browser,&sequence);
	if(context->status==EFI_SUCCESS)efi_hii_popup_release(context->browser,sequence);
	__atomic_store_n(&context->done,true,__ATOMIC_RELEASE);
	return 0;
}

static void string_lock_flow(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create an HII popup provider-lock Runtime"))return;
	efi_hii_list*record=NULL;
	efi_provider_instance*instance=NULL;
	popup_call_context*context=NULL;
	efi_form_browser_state*browser=NULL;
	task*worker=NULL;
	task*pin=NULL;
	efi_hii_database*hii=NULL;
	bool started=false,joined=false;
	int code=-1;
	if(!check(!efi_execution_tables_create(domain),"publish HII protocols for the provider-lock test"))goto done;
	browser=efi_provider_state(domain,EFI_PROVIDER_FORM_BROWSER);
	hii=efi_provider_state(domain,EFI_PROVIDER_HII_DATABASE);
	if(!check(browser&&hii,"locate HII providers for the provider-lock test"))goto done;
	record=record_add(hii,L"Locked Message",sizeof(L"Locked Message")/sizeof(char16)-1);
	if(!check(record!=NULL,"build an HII string package for the provider-lock test"))goto done;
	instance=efi_provider_call_get(
		domain,EFI_PROVIDER_HII_DATABASE,EFI_PROVIDER_CALL_CONTEXT
	);
	if(!check(instance!=NULL,"hold the HII database provider call"))goto done;
	context=zalloc(sizeof(*context));
	if(!check(context!=NULL,"allocate the popup provider-lock worker context"))goto done;
	context->browser=browser;
	context->args[0]=browser->popup_interface;
	context->args[1]=EFI_HII_POPUP_STYLE_INFO;
	context->args[2]=EFI_HII_POPUP_TYPE_OK;
	context->args[3]=record->handle;
	context->args[4]=1;
	context->epoch=efi_hii_popup_epoch(browser);
	completion_init(&context->finished,"popup-lock-done");
	completion_reinit(&browser->popup_string_read);
	worker=task_create_kernel_ex(
		"popup-lock",popup_call_worker,context,TASK_PRIORITY_DEFAULT,false
	);
	if(!check(worker!=NULL,"start a popup string-read worker"))goto done;
	pin=task_get(worker);
	if(!check(!selftest_task_start(worker),"run the popup string-read worker")){
		discard_kernel_task(&worker,&pin);
		goto done;
	}
	started=true;
	int read=wait_for_completion_timeout(&browser->popup_string_read,POPUP_FLUSH_WAIT_MS);
	check(read==0&&!__atomic_load_n(&context->done,__ATOMIC_ACQUIRE),
		"holding the HII provider instance blocks the popup string read");
	if(instance)efi_provider_call_put(domain,instance),instance=NULL;
	bool completed=wait_for_completion_timeout(&context->finished,POPUP_EXIT_WAIT_MS)==0;
	if(!completed&&browser){
		efi_hii_browser_clear(browser);
		completed=wait_for_completion_timeout(&context->finished,POPUP_EXIT_WAIT_MS)==0;
	}
	if(started)joined=!task_join(worker,&code);
	check(completed&&joined&&!code&&context->done,
		"the popup string read resumes after the HII call is released");
done:
	if(instance)efi_provider_call_put(domain,instance);
	if(started&&!joined&&pin){
		if(browser)efi_hii_browser_clear(browser);
		if(context)(void)wait_for_completion_timeout(&context->finished,POPUP_EXIT_WAIT_MS);
		joined=!task_join(worker,&code);
	}
	if(pin)task_put(pin);
	record_remove(hii,record);
	free(context);
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static void drawing_flow(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create an HII popup drawing Runtime"))return;
	efi_hii_list*record=NULL;
	efi_hii_database*hii=NULL;
	if(!check(!efi_execution_tables_create(domain),"publish HII protocols for drawing errors"))goto done;
	efi_form_browser_state*browser=efi_provider_state(domain,EFI_PROVIDER_FORM_BROWSER);
	hii=efi_provider_state(domain,EFI_PROVIDER_HII_DATABASE);
	efi_console_state*console=efi_provider_state(domain,EFI_PROVIDER_CONSOLE);
	if(!check(browser&&hii&&console&&console->standard_output,
		"locate HII and console providers for drawing errors"))goto done;
	record=record_add(hii,L"Draw Message",sizeof(L"Draw Message")/sizeof(char16)-1);
	if(!check(record!=NULL,"build an HII string package for drawing errors"))goto done;
	uint64_t args[]={
		browser->popup_interface,EFI_HII_POPUP_STYLE_INFO,EFI_HII_POPUP_TYPE_OK,
		record->handle,1,0,
	};
	efi_console_device*output=console->standard_output;
	console->standard_output=NULL;
	check(efi_hii_popup_method(NULL,browser,args)==EFI_DEVICE_ERROR,
		"a popup without console output returns EFI_DEVICE_ERROR");
	console->standard_output=output;
	__atomic_store_n(&output->present,false,__ATOMIC_RELEASE);
	check(efi_hii_popup_method(NULL,browser,args)==EFI_DEVICE_ERROR,
		"a popup draw failure returns EFI_DEVICE_ERROR");
	__atomic_store_n(&output->present,true,__ATOMIC_RELEASE);
	char16 bad_message[]={'A','B',0x0001,'C','D'};
	efi_hii_list*bad=record_add(hii,bad_message,ARRAY_SIZE(bad_message));
	if(check(bad!=NULL,"build a partially failing popup string package")){
		uintn_t selection_page=0;
		if(check(!efi_domain_allocate_owned(
			domain,efi_bs_data,1,VM_READ|VM_WRITE,&selection_page
		),"allocate a selection page for a partial draw")){
			*(efi_hii_popup_selection*)mm_phys_to_virt(selection_page)=0x5a;
			uint64_t position[]={0,6,4};
			uint64_t hidden[]={0,0};
			check(efi_console_text(output,EFI_CONSOLE_TEXT_POSITION,position)==EFI_SUCCESS&&
				efi_console_text(output,EFI_CONSOLE_TEXT_CURSOR,hidden)==EFI_SUCCESS,
				"prepare a nonzero hidden cursor before a partial draw");
			uint64_t bad_args[]={
				browser->popup_interface,EFI_HII_POPUP_STYLE_INFO,EFI_HII_POPUP_TYPE_YES_NO,
				bad->handle,1,selection_page,
			};
			check(efi_hii_popup_method(NULL,browser,bad_args)==EFI_DEVICE_ERROR,
				"a mid-draw console error returns EFI_DEVICE_ERROR");
			mutex_lock_uninterruptible(&output->text_lock);
			bool restored=output->text_mode.cursor_col==6&&output->text_mode.cursor_row==4&&
				!output->text_mode.cursor_visible;
			mutex_unlock(&output->text_lock);
			check(restored,"a partial popup draw restores cursor position and visibility");
			check(*(efi_hii_popup_selection*)mm_phys_to_virt(selection_page)==0x5a,
				"a failed popup draw leaves UserSelection unchanged");
			bool active=false;
			mutex_lock_uninterruptible(&browser->lock);
			active=browser->popup_active;
			mutex_unlock(&browser->lock);
			check(!active,"a failed popup draw releases popup ownership");
		}
		record_remove(hii,bad);
	}
done:
	record_remove(hii,record);
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static void oom_flow(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create an HII popup OOM Runtime"))return;
	efi_hii_list*record=NULL;
	efi_hii_database*hii=NULL;
	if(!check(!efi_execution_tables_create(domain),"publish HII protocols for OOM"))goto done;
	efi_form_browser_state*browser=efi_provider_state(domain,EFI_PROVIDER_FORM_BROWSER);
	hii=efi_provider_state(domain,EFI_PROVIDER_HII_DATABASE);
	if(!check(browser&&hii,"locate HII providers for OOM"))goto done;
	record=record_add(hii,NULL,POPUP_OOM_UNITS);
	if(!check(record!=NULL,"build an oversized HII string package"))goto done;
	uint64_t args[]={
		browser->popup_interface,EFI_HII_POPUP_STYLE_INFO,EFI_HII_POPUP_TYPE_OK,
		record->handle,1,0,
	};
	check(efi_hii_popup_method(NULL,browser,args)==EFI_OUT_OF_RESOURCES,
		"the popup passes through EFI_OUT_OF_RESOURCES from string decoding");
done:
	record_remove(hii,record);
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static void string_cap_flow(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create an HII popup string-cap Runtime"))return;
	efi_hii_database*hii=NULL;
	efi_console_state*console=NULL;
	efi_console_device*output=NULL;
	char16*text=malloc(4096*sizeof(*text));
	if(!check(!efi_execution_tables_create(domain),"publish HII protocols for string caps"))goto done;
	efi_form_browser_state*browser=efi_provider_state(domain,EFI_PROVIDER_FORM_BROWSER);
	hii=efi_provider_state(domain,EFI_PROVIDER_HII_DATABASE);
	console=efi_provider_state(domain,EFI_PROVIDER_CONSOLE);
	if(!check(browser&&hii&&console&&console->standard_output&&text!=NULL,
		"locate HII, console and buffers for string caps"))goto done;
	for(size_t i=0;i<4096;i++)text[i]=L'A';
	output=console->standard_output;
	console->standard_output=NULL;
	for(size_t characters=4095;characters<=4096;characters++){
		efi_hii_list*record=record_add(hii,text,characters);
		if(!check(record!=NULL,"build a boundary-length HII string package"))continue;
		uint64_t args[]={
			browser->popup_interface,EFI_HII_POPUP_STYLE_INFO,EFI_HII_POPUP_TYPE_OK,
			record->handle,1,0,
		};
		efi_status status=efi_hii_popup_method(NULL,browser,args);
		if(characters==4095)check(status==EFI_DEVICE_ERROR,
			"a HII string of 4096 units including terminator reaches console drawing");
		else check(status==EFI_DEVICE_ERROR,
			"a HII string of 4097 units including terminator reaches console drawing");
		record_remove(hii,record);
	}
done:
	if(console&&output)console->standard_output=output;
	free(text);
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static void display_only_flow(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create an HII display-only popup Runtime"))return;
	efi_hii_database*hii=NULL;
	if(!check(!efi_execution_tables_create(domain),"publish HII protocols for display-only popup"))goto done;
	efi_form_browser_state*browser=efi_provider_state(domain,EFI_PROVIDER_FORM_BROWSER);
	hii=efi_provider_state(domain,EFI_PROVIDER_HII_DATABASE);
	efi_input_state*input=NULL;
	efi_input_device*device=wait_keyboard(domain,&input);
	if(!check(browser&&hii&&device,
		"locate HII and keyboard providers for display-only popup"))goto done;
	efi_hii_list*record=record_add(
		hii,L"Display Message",sizeof(L"Display Message")/sizeof(char16)-1
	);
	if(!check(record!=NULL,"build an HII string package for display-only popup"))goto done;
	efi_input_keyboard_flush(input);
	mutex_lock_uninterruptible(&device->lock);
	keyboard_press(device,KEY_A);
	mutex_unlock(&device->lock);
	uint64_t args[]={
		browser->popup_interface,EFI_HII_POPUP_STYLE_INFO,EFI_HII_POPUP_TYPE_OK,
		record->handle,1,0,
	};
	check(efi_hii_popup_method(NULL,browser,args)==EFI_SUCCESS,
		"a display-only popup succeeds with NULL UserSelection");
	efi_key_data key={0};
	check(efi_input_keyboard_pop(input,&key)==EFI_SUCCESS&&key.key.unicode_char==L'a',
		"a display-only popup preserves queued physical keys");
	record_remove(hii,record);
done:
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static efi_input_device*find_keyboard(efi_input_state*input){
	efi_input_device*found=NULL;
	mutex_lock_uninterruptible(&input->devices_lock);
	for(list*l=list_first(input->devices);l;l=list_next(l)){
		container_val(device,l,efi_input_device,node);
		if(__atomic_load_n(&device->keyboard,__ATOMIC_ACQUIRE)&&
			__atomic_load_n(&device->present,__ATOMIC_ACQUIRE)){
			found=device;
			break;
		}
	}
	mutex_unlock(&input->devices_lock);
	return found;
}

static efi_input_device*wait_keyboard(efi_domain*domain,efi_input_state**out){
	efi_input_state*input=efi_provider_state(domain,EFI_PROVIDER_INPUT);
	if(!input)return NULL;
	if(out)*out=input;
	efi_input_device*device=find_keyboard(input);
	if(device)return device;
	(void)wait_for_completion_timeout(&input->test_keyboard_ready,POPUP_INPUT_WAIT_MS);
	return find_keyboard(input);
}

static void keyboard_press(efi_input_device*device,unsigned code){
	input_event_data event={
		.sequence=device->reset_sequence[EFI_INPUT_INTERFACE_BASIC],
		.type=EV_KEY,.code=(uint16_t)code,.value=1,
	};
	efi_input_keyboard_event(device,&event);
}

static void popup_overflow_flow(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create a popup overflow Runtime"))return;
	efi_hii_list*record=NULL;
	efi_hii_database*hii=NULL;
	efi_form_browser_state*browser=NULL;
	popup_call_context*context=NULL;
	task*worker=NULL;
	task*pin=NULL;
	uintn_t selection=0;
	bool started=false,completed=false,joined=false;
	int code=-1;
	if(!check(!efi_execution_tables_create(domain),"publish HII protocols for popup overflow"))goto done;
	browser=efi_provider_state(domain,EFI_PROVIDER_FORM_BROWSER);
	hii=efi_provider_state(domain,EFI_PROVIDER_HII_DATABASE);
	if(!check(browser&&hii,"locate HII providers for popup overflow"))goto done;
	record=record_add(hii,L"Overflow Message",sizeof(L"Overflow Message")/sizeof(char16)-1);
	if(!check(record!=NULL,"build an HII string package for popup overflow"))goto done;
	if(!check(!efi_domain_allocate_owned(
		domain,efi_bs_data,1,VM_READ|VM_WRITE,&selection
	),"allocate a selection output page for popup overflow"))goto done;
	context=zalloc(sizeof(*context));
	if(!check(context!=NULL,"allocate the popup overflow worker context"))goto done;
	context->browser=browser;
	context->args[0]=browser->popup_interface;
	context->args[1]=EFI_HII_POPUP_STYLE_INFO;
	context->args[2]=EFI_HII_POPUP_TYPE_YES_NO;
	context->args[3]=record->handle;
	context->args[4]=1;
	context->args[5]=selection;
	context->epoch=efi_hii_popup_epoch(browser);
	completion_init(&context->finished,"popup-overflow-done");
	completion_reinit(&browser->popup_flush);
	worker=task_create_kernel_ex(
		"popup-overflow",popup_call_worker,context,TASK_PRIORITY_DEFAULT,false
	);
	if(!check(worker!=NULL,"start a popup overflow worker"))goto done;
	pin=task_get(worker);
	if(!check(!selftest_task_start(worker),"run the popup overflow worker")){
		discard_kernel_task(&worker,&pin);
		goto done;
	}
	started=true;
	efi_input_state*input=NULL;
	efi_input_device*device=wait_keyboard(domain,&input);
	if(!check(device!=NULL,"locate a keyboard for popup overflow"))goto stop;
	int flush=wait_for_completion_timeout(&browser->popup_flush,POPUP_FLUSH_WAIT_MS);
	if(!check(flush==0,"the popup overflow worker flushes input before waiting"))goto stop;
	efi_input_keyboard_flush(input);
	mutex_lock_uninterruptible(&device->lock);
	for(unsigned i=0;i<140;i++)keyboard_press(device,KEY_A);
	keyboard_press(device,KBD_KEY_Y);
	mutex_unlock(&device->lock);
	completed=wait_for_completion_timeout(&context->finished,POPUP_RUN_WAIT_MS)==0;
stop:
	if(!completed&&browser){
		efi_hii_browser_clear(browser);
		completed=wait_for_completion_timeout(&context->finished,POPUP_EXIT_WAIT_MS)==0;
	}
	if(started)joined=!task_join(worker,&code);
	check(completed&&joined&&!code&&context&&context->status==EFI_SUCCESS&&
		*(efi_hii_popup_selection*)mm_phys_to_virt(selection)==EFI_HII_POPUP_SELECTION_YES,
		"the popup survives a keyboard queue overflow and accepts y");
done:
	if(started&&!joined&&pin){
		if(browser)efi_hii_browser_clear(browser);
		if(context)(void)wait_for_completion_timeout(&context->finished,POPUP_EXIT_WAIT_MS);
		joined=!task_join(worker,&code);
	}
	if(pin)task_put(pin);
	record_remove(hii,record);
	free(context);
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static void browser_overflow_flow(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create an HII SendForm overflow Runtime"))return;
	efi_form_browser_state*browser=NULL;
	task*child=NULL;
	task*pin=NULL;
	uintn_t done=0;
	bool started=false,joined=false;
	int code=-1;
	if(!check(!efi_execution_tables_create(domain),"publish HII protocols for SendForm overflow"))goto done;
	browser=efi_provider_state(domain,EFI_PROVIDER_FORM_BROWSER);
	if(!check(browser!=NULL,"locate the FormBrowser state for SendForm overflow"))goto done;
	if(!check(guest_sync_done(domain,&done),"prepare SendForm overflow completion"))goto done;
	completion_reinit(&browser->browser_ready);
	child=start_guest(domain,"R");
	if(!check(child!=NULL,"load the SendForm overflow guest fixture"))goto done;
	pin=task_get(child);
	if(!check(!selftest_task_start(child),"start the SendForm overflow guest fixture")){
		discard_user_task(&child,&pin);
		goto done;
	}
	started=true;
	bool ready=wait_for_completion_timeout(&browser->browser_ready,POPUP_RUN_WAIT_MS)==0;
	check(ready,"the SendForm overflow guest reaches an interactive form");
	if(ready){
		efi_input_state*input=NULL;
		efi_input_device*device=wait_keyboard(domain,&input);
		if(check(device!=NULL,"locate a keyboard for SendForm overflow")){
			efi_input_keyboard_flush(input);
			mutex_lock_uninterruptible(&device->lock);
			for(unsigned i=0;i<140;i++)keyboard_press(device,KEY_A);
			keyboard_press(device,KBD_KEY_Y);
			keyboard_press(device,KBD_KEY_F10);
			mutex_unlock(&device->lock);
		}
	}
	bool completed=false;
	if(ready)completed=wait_events_timeout(domain,&done,1,POPUP_RUN_WAIT_MS)==0;
	else if(browser)efi_hii_browser_test_abort(browser);
	if(!completed){
		if(browser)efi_hii_browser_test_abort(browser);
		completed=wait_events_timeout(domain,&done,1,POPUP_EXIT_WAIT_MS)==0;
	}
	if(started)joined=!task_join(child,&code);
	check(ready&&completed&&joined&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
		"SendForm survives a keyboard queue overflow and submits with F10");
done:
	if(started&&!joined&&pin){
		if(browser)efi_hii_browser_test_abort(browser);
		(void)wait_events_timeout(domain,&done,1,POPUP_EXIT_WAIT_MS);
		joined=!task_join(child,&code);
	}
	if(pin)task_put(pin);
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static bool popup_worker_failure_attempt(
	efi_form_browser_state*browser,efi_input_state*input,uint64_t*args,uintn_t selection_page,
	int worker_error,efi_status expected,const char*description
){
	*(efi_hii_popup_selection*)mm_phys_to_virt(selection_page)=0x5a;
	popup_call_context context={
		.browser=browser,
		.args={
			args[0],args[1],args[2],args[3],args[4],selection_page,
		},
	};
	context.epoch=efi_hii_popup_epoch(browser);
	completion_init(&context.finished,"popup-worker-done");
	task*worker=task_create_kernel_ex(
		"popup-worker",popup_call_worker,&context,TASK_PRIORITY_DEFAULT,false
	);
	if(!worker)return check(false,description);
	task*pin=task_get(worker);
	efi_input_test_worker_start_error(input,worker,worker_error);
	if(selftest_task_start(worker)){
		efi_input_test_worker_start_error(input,NULL,0);
		discard_kernel_task(&worker,&pin);
		return check(false,description);
	}
	bool natural=wait_for_completion_timeout(&context.finished,1000)==0;
	if(!natural){
		efi_hii_browser_clear(browser);
		(void)wait_for_completion_timeout(&context.finished,POPUP_EXIT_WAIT_MS);
	}
	int code=-1;
	bool joined=!task_join(worker,&code);
	bool active=false;
	mutex_lock_uninterruptible(&browser->lock);
	active=browser->popup_active;
	mutex_unlock(&browser->lock);
	bool unchanged=*(efi_hii_popup_selection*)mm_phys_to_virt(selection_page)==0x5a;
	task_put(pin);
	return check(joined&&!code&&natural&&context.status==expected&&unchanged&&!active,description);
}

static void popup_worker_flow(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create a popup worker-start Runtime"))return;
	efi_hii_list*record=NULL;
	efi_hii_database*hii=NULL;
	efi_form_browser_state*browser=NULL;
	efi_input_state*input=NULL;
	popup_call_context*context=NULL;
	task*worker=NULL;
	task*pin=NULL;
	uintn_t selection=0;
	bool started=false,completed=false,joined=false;
	int code=-1;
	if(!check(!efi_execution_tables_create(domain),"publish HII protocols for popup worker startup"))goto done;
	browser=efi_provider_state(domain,EFI_PROVIDER_FORM_BROWSER);
	hii=efi_provider_state(domain,EFI_PROVIDER_HII_DATABASE);
	efi_input_device*device=wait_keyboard(domain,&input);
	if(!check(browser&&hii&&device,"locate HII and keyboard providers for popup worker startup"))goto done;
	record=record_add(hii,L"Worker Message",sizeof(L"Worker Message")/sizeof(char16)-1);
	if(!check(record!=NULL,"build an HII string package for popup worker startup"))goto done;
	if(!check(!efi_domain_allocate_owned(
		domain,efi_bs_data,1,VM_READ|VM_WRITE,&selection
	),"allocate a selection page for popup worker startup"))goto done;
	uint64_t args[]={
		browser->popup_interface,EFI_HII_POPUP_STYLE_INFO,EFI_HII_POPUP_TYPE_YES_NO,
		record->handle,1,0,
	};
	popup_worker_failure_attempt(browser,input,args,selection,ENOMEM,EFI_OUT_OF_RESOURCES,
		"popup maps input worker allocation failure to EFI_OUT_OF_RESOURCES");
	popup_worker_failure_attempt(browser,input,args,selection,ECANCELED,EFI_ABORTED,
		"popup maps input worker shutdown failure to EFI_ABORTED");
	efi_input_test_worker_start_error(input,NULL,0);
	*(efi_hii_popup_selection*)mm_phys_to_virt(selection)=0xff;
	context=zalloc(sizeof(*context));
	if(!check(context!=NULL,"allocate the popup retry context"))goto done;
	context->browser=browser;
	context->args[0]=browser->popup_interface;
	context->args[1]=EFI_HII_POPUP_STYLE_INFO;
	context->args[2]=EFI_HII_POPUP_TYPE_YES_NO;
	context->args[3]=record->handle;
	context->args[4]=1;
	context->args[5]=selection;
	context->epoch=efi_hii_popup_epoch(browser);
	completion_init(&context->finished,"popup-retry-done");
	completion_reinit(&browser->popup_flush);
	worker=task_create_kernel_ex(
		"popup-retry",popup_call_worker,context,TASK_PRIORITY_DEFAULT,false
	);
	if(!check(worker!=NULL,"start the popup worker retry"))goto done;
	pin=task_get(worker);
	if(!check(!selftest_task_start(worker),"run the popup worker retry")){
		discard_kernel_task(&worker,&pin);
		goto done;
	}
	started=true;
	int flush=wait_for_completion_timeout(&browser->popup_flush,POPUP_FLUSH_WAIT_MS);
	check(flush==0,"the popup flushes keyboard input before waiting");
	if(!flush){
		mutex_lock_uninterruptible(&device->lock);
		keyboard_press(device,KBD_KEY_Y);
		mutex_unlock(&device->lock);
	}
	completed=wait_for_completion_timeout(&context->finished,POPUP_RUN_WAIT_MS)==0;
	if(!completed&&browser){
		efi_hii_browser_clear(browser);
		completed=wait_for_completion_timeout(&context->finished,POPUP_EXIT_WAIT_MS)==0;
	}
	if(started)joined=!task_join(worker,&code);
	check(completed&&joined&&!code&&context->status==EFI_SUCCESS&&
		*(efi_hii_popup_selection*)mm_phys_to_virt(selection)==EFI_HII_POPUP_SELECTION_YES,
		"a popup succeeds after a failed input worker start is retried");
done:
	if(started&&!joined&&pin){
		if(browser)efi_hii_browser_clear(browser);
		if(context)(void)wait_for_completion_timeout(&context->finished,POPUP_EXIT_WAIT_MS);
		joined=!task_join(worker,&code);
	}
	efi_input_test_worker_start_error(input,NULL,0);
	if(pin)task_put(pin);
	record_remove(hii,record);
	free(context);
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static void popup_held_flow(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create a held popup cancellation Runtime"))return;
	efi_hii_list*record=NULL;
	efi_provider_instance*instance=NULL;
	efi_form_browser_state*browser=NULL;
	efi_hii_database*hii=NULL;
	popup_call_context*context=NULL;
	task*worker=NULL;
	task*pin=NULL;
	uintn_t selection=0;
	bool started=false,joined=false;
	int code=-1;
	if(!check(!efi_execution_tables_create(domain),"publish HII protocols for held popup cancellation"))goto done;
	browser=efi_provider_state(domain,EFI_PROVIDER_FORM_BROWSER);
	hii=efi_provider_state(domain,EFI_PROVIDER_HII_DATABASE);
	if(!check(browser&&hii,"locate HII providers for held popup cancellation"))goto done;
	record=record_add(hii,L"Held Message",sizeof(L"Held Message")/sizeof(char16)-1);
	if(!check(record!=NULL,"build an HII string package for held popup cancellation"))goto done;
	if(!check(!efi_domain_allocate_owned(
		domain,efi_bs_data,1,VM_READ|VM_WRITE,&selection
	),"allocate a selection page for held popup cancellation"))goto done;
	*(efi_hii_popup_selection*)mm_phys_to_virt(selection)=0x5a;
	instance=efi_provider_call_get(
		domain,EFI_PROVIDER_HII_DATABASE,EFI_PROVIDER_CALL_CONTEXT
	);
	if(!check(instance!=NULL,"hold the HII database provider call for popup cancellation"))goto done;
	context=zalloc(sizeof(*context));
	if(!check(context!=NULL,"allocate the held popup worker context"))goto done;
	context->browser=browser;
	context->args[0]=browser->popup_interface;
	context->args[1]=EFI_HII_POPUP_STYLE_INFO;
	context->args[2]=EFI_HII_POPUP_TYPE_YES_NO;
	context->args[3]=record->handle;
	context->args[4]=1;
	context->args[5]=selection;
	context->epoch=efi_hii_popup_epoch(browser);
	completion_init(&context->finished,"popup-held-done");
	completion_reinit(&browser->popup_string_read);
	worker=task_create_kernel_ex(
		"popup-held",popup_call_worker,context,TASK_PRIORITY_DEFAULT,false
	);
	if(!check(worker!=NULL,"start a held popup worker"))goto done;
	pin=task_get(worker);
	if(!check(!selftest_task_start(worker),"run the held popup worker")){
		discard_kernel_task(&worker,&pin);
		goto done;
	}
	started=true;
	int read=wait_for_completion_timeout(&browser->popup_string_read,POPUP_FLUSH_WAIT_MS);
	bool active=false;
	mutex_lock_uninterruptible(&browser->lock);
	active=browser->popup_active;
	mutex_unlock(&browser->lock);
	bool ready=check(read==0&&!__atomic_load_n(&context->done,__ATOMIC_ACQUIRE)&&!active,
		"the held popup worker blocks before acquiring popup ownership");
	if(ready)efi_hii_browser_clear(browser);
	if(instance)efi_provider_call_put(domain,instance),instance=NULL;
	bool completed=false;
	if(ready){
		completed=wait_for_completion_timeout(&context->finished,POPUP_HELD_WAIT_MS)==0;
		check(completed,"a late popup worker exits after cancellation without another clear");
	}
	if(!completed&&browser){
		efi_hii_browser_clear(browser);
		completed=wait_for_completion_timeout(&context->finished,POPUP_EXIT_WAIT_MS)==0;
	}
	if(started)joined=!task_join(worker,&code);
	check(completed&&joined&&!code&&context->status==EFI_ABORTED&&
		*(efi_hii_popup_selection*)mm_phys_to_virt(selection)==0x5a,
		"cancelling a held popup returns EFI_ABORTED and preserves UserSelection");
done:
	if(instance)efi_provider_call_put(domain,instance);
	if(started&&!joined&&pin){
		if(browser)efi_hii_browser_clear(browser);
		if(context)(void)wait_for_completion_timeout(&context->finished,POPUP_EXIT_WAIT_MS);
		joined=!task_join(worker,&code);
	}
	if(pin)task_put(pin);
	record_remove(hii,record);
	free(context);
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static void popup_prestart_flow(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create a pre-start popup cancellation Runtime"))return;
	efi_hii_list*record=NULL;
	efi_form_browser_state*browser=NULL;
	efi_hii_database*hii=NULL;
	popup_prestart_context*context=NULL;
	task*worker=NULL;
	task*pin=NULL;
	uintn_t selection=0;
	bool started=false,joined=false;
	int code=-1;
	if(!check(!efi_execution_tables_create(domain),"publish HII protocols for pre-start popup cancellation"))goto done;
	browser=efi_provider_state(domain,EFI_PROVIDER_FORM_BROWSER);
	hii=efi_provider_state(domain,EFI_PROVIDER_HII_DATABASE);
	if(!check(browser&&hii,"locate HII providers for pre-start popup cancellation"))goto done;
	record=record_add(hii,L"Prestart Message",sizeof(L"Prestart Message")/sizeof(char16)-1);
	if(!check(record!=NULL,"build an HII string package for pre-start popup cancellation"))goto done;
	if(!check(!efi_domain_allocate_owned(
		domain,efi_bs_data,1,VM_READ|VM_WRITE,&selection
	),"allocate a selection page for pre-start popup cancellation"))goto done;
	*(efi_hii_popup_selection*)mm_phys_to_virt(selection)=0x5a;
	context=zalloc(sizeof(*context));
	if(!check(context!=NULL,"allocate the pre-start popup worker context"))goto done;
	completion_init(&context->ready,"popup-prestart-ready");
	completion_init(&context->release,"popup-prestart-release");
	completion_init(&context->finished,"popup-prestart-finished");
	context->browser=browser;
	context->args[0]=browser->popup_interface;
	context->args[1]=EFI_HII_POPUP_STYLE_INFO;
	context->args[2]=EFI_HII_POPUP_TYPE_YES_NO;
	context->args[3]=record->handle;
	context->args[4]=1;
	context->args[5]=selection;
	context->epoch=efi_hii_popup_epoch(browser);
	completion_reinit(&browser->popup_flush);
	worker=task_create_kernel_ex(
		"popup-prestart",popup_prestart_worker,context,TASK_PRIORITY_DEFAULT,false
	);
	if(!check(worker!=NULL,"start a pre-start popup worker"))goto done;
	pin=task_get(worker);
	if(!check(!selftest_task_start(worker),"run the pre-start popup worker")){
		discard_kernel_task(&worker,&pin);
		goto done;
	}
	started=true;
	int ready=wait_for_completion_timeout(&context->ready,POPUP_FLUSH_WAIT_MS);
	bool at_gate=check(ready==0,"the pre-start popup worker reaches its entry gate");
	if(at_gate)efi_hii_browser_clear(browser);
	complete(&context->release);
	bool completed=false;
	if(at_gate){
		completed=wait_for_completion_timeout(&context->finished,POPUP_HELD_WAIT_MS)==0;
		check(completed,"a pre-start popup worker exits after cancellation");
	}
	if(!completed&&browser){
		(void)wait_for_completion_timeout(&browser->popup_flush,POPUP_HELD_WAIT_MS);
		efi_hii_browser_clear(browser);
		completed=wait_for_completion_timeout(&context->finished,POPUP_EXIT_WAIT_MS)==0;
	}
	if(started)joined=!task_join(worker,&code);
	check(completed&&joined&&!code&&context->status==EFI_ABORTED&&
		*(efi_hii_popup_selection*)mm_phys_to_virt(selection)==0x5a,
		"pre-start cancellation returns EFI_ABORTED and preserves UserSelection");
done:
	if(started&&!joined&&pin){
		if(browser)efi_hii_browser_clear(browser);
		if(context)(void)wait_for_completion_timeout(&context->finished,POPUP_EXIT_WAIT_MS);
		joined=!task_join(worker,&code);
	}
	if(pin)task_put(pin);
	record_remove(hii,record);
	free(context);
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static void tpl_flow(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create an HII TPL guest Runtime"))return;
	efi_form_browser_state*browser=NULL;
	task*child=NULL;
	task*pin=NULL;
	efi_input_state*input=NULL;
	uintn_t done=0;
	bool started=false,joined=false;
	int code=-1;
	if(!check(!efi_execution_tables_create(domain),"publish HII protocols for TPL rejection"))goto done;
	browser=efi_provider_state(domain,EFI_PROVIDER_FORM_BROWSER);
	efi_input_device*device=wait_keyboard(domain,&input);
	if(!check(browser&&device,"locate HII and keyboard providers for TPL rejection"))goto done;
	if(!check(guest_sync_done(domain,&done),"prepare TPL guest completion"))goto done;
	efi_input_keyboard_flush(input);
	mutex_lock_uninterruptible(&device->lock);
	keyboard_press(device,KEY_A);
	mutex_unlock(&device->lock);
	child=start_guest(domain,"T");
	if(!check(child!=NULL,"load the TPL guest fixture"))goto done;
	pin=task_get(child);
	if(!check(!selftest_task_start(child),"start the TPL guest fixture")){
		discard_user_task(&child,&pin);
		goto done;
	}
	started=true;
	bool completed=wait_events_timeout(domain,&done,1,POPUP_RUN_WAIT_MS)==0;
	bool blocked=false;
	mutex_lock_uninterruptible(&browser->lock);
	blocked=browser->popup_active;
	mutex_unlock(&browser->lock);
	if(!completed)efi_hii_browser_test_abort(browser);
	if(!completed)completed=wait_events_timeout(domain,&done,1,POPUP_EXIT_WAIT_MS)==0;
	if(started)joined=!task_join(child,&code);
	check(!blocked&&completed&&joined&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
		"raised TPL rejects the popup without blocking");
	efi_key_data key={0};
	check(efi_input_keyboard_pop(input,&key)==EFI_SUCCESS&&key.key.unicode_char==L'a',
		"a high-TPL rejected popup does not consume queued input");
done:
	if(started&&!joined&&pin){
		efi_hii_browser_test_abort(browser);
		(void)wait_events_timeout(domain,&done,1,POPUP_EXIT_WAIT_MS);
		joined=!task_join(child,&code);
	}
	if(pin)task_put(pin);
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static void browser_worker_retry_flow(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create a SendForm worker-retry Runtime"))return;
	efi_form_browser_state*browser=NULL;
	task*child=NULL;
	task*pin=NULL;
	efi_input_state*input=NULL;
	uintn_t events[2]={0},done=0;
	static const efi_guid guid=CONFIG_BROWSER_FORMSET_GUID;
	bool started=false,joined=false;
	int code=-1;
	if(!check(!efi_execution_tables_create(domain),"publish HII protocols for SendForm worker retry"))goto done;
	browser=efi_provider_state(domain,EFI_PROVIDER_FORM_BROWSER);
	efi_input_device*device=wait_keyboard(domain,&input);
	if(!check(browser&&device,"locate HII and keyboard providers for SendForm worker retry"))goto done;
	if(!check(efi_event_create(domain,0,0,0,0,&events[0])==EFI_SUCCESS&&
		efi_event_create(domain,0,0,0,0,&events[1])==EFI_SUCCESS&&
		guest_sync_done(domain,&done)&&
		efi_variable_set(domain,L"ConfigSync",&guid,
			EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(events),events)==EFI_SUCCESS,
		"prepare SendForm worker-retry synchronization"))goto done;
	efi_hii_browser_test_handshake(browser,events[1]);
	child=start_guest(domain,"S");
	if(!check(child!=NULL,"load the SendForm worker-retry guest fixture"))goto done;
	pin=task_get(child);
	if(!check(!selftest_task_start(child),"start the SendForm worker-retry guest fixture")){
		discard_user_task(&child,&pin);
		goto done;
	}
	started=true;
	uintn_t waits[2]={events[0],done};
	size_t ready=wait_events_timeout(domain,waits,2,5000);
	bool signaled=ready==0;
	bool completed=ready==1;
	check(signaled,"SendForm retry guest reaches its synchronization point");
	if(signaled){
		efi_input_keyboard_flush(input);
		efi_input_test_worker_start_error(input,child,ENOMEM);
		check(efi_event_signal(domain,events[1])==EFI_SUCCESS,"release the SendForm retry guest");
		mutex_lock_uninterruptible(&device->lock);
		keyboard_press(device,KBD_KEY_F10);
		mutex_unlock(&device->lock);
	}else{
		efi_hii_browser_test_abort(browser);
		(void)efi_event_signal(domain,events[1]);
	}
	if(!completed)completed=wait_events_timeout(domain,&done,1,POPUP_RUN_WAIT_MS)==0;
	if(!completed){
		efi_hii_browser_test_abort(browser);
		(void)efi_event_signal(domain,events[1]);
		completed=wait_events_timeout(domain,&done,1,POPUP_EXIT_WAIT_MS)==0;
	}
	if(started)joined=!task_join(child,&code);
	check(signaled&&completed&&joined&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
		"SendForm retries after input worker startup failure and submits with F10");
done:
	if(started&&!joined&&pin){
		efi_hii_browser_test_abort(browser);
		(void)efi_event_signal(domain,events[1]);
		(void)wait_events_timeout(domain,&done,1,POPUP_EXIT_WAIT_MS);
		joined=!task_join(child,&code);
	}
	efi_input_test_worker_start_error(input,NULL,0);
	if(pin)task_put(pin);
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static void runtime(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create an HII popup Runtime"))return;
	if(!check(!efi_execution_tables_create(domain),"publish HII popup and keyword protocols"))goto done;
	efi_form_browser_state*browser=efi_provider_state(domain,EFI_PROVIDER_FORM_BROWSER);
	efi_hii_database*hii=efi_provider_state(domain,EFI_PROVIDER_HII_DATABASE);
	if(!check(browser&&hii&&browser->popup_interface&&hii->keyword_interface,
		"locate both new protocol instances"))goto done;
	uintn_t popup=0,keyword=0;
	check(efi_protocol_lookup(domain,browser->handle,&gEfiHiiPopupProtocolGuid,&popup)==EFI_SUCCESS&&
		popup==browser->popup_interface,"the popup GUID resolves to its protocol instance");
	check(efi_protocol_lookup(domain,hii->handle,&gEfiConfigKeywordHandlerProtocolGuid,&keyword)==EFI_SUCCESS&&
		keyword==hii->keyword_interface,"the keyword GUID resolves to its protocol instance");

	efi_hii_browser_session*session=zalloc(sizeof(*session));
	if(!check(session!=NULL,"allocate a browser session lock fixture"))goto done;
	session->refs=2;
	session->active=true;
	session->owner=task_current();
	mutex_init(&session->lock,"efi-popup-test");
	session->wake=(wait_queue)wait_queue_initiator("efi-popup-test-wake");
	mutex_lock_uninterruptible(&browser->lock);
	browser->session=session;
	mutex_unlock(&browser->lock);
	uint64_t sequence=0;
	check(efi_hii_popup_acquire(browser,&sequence)==EFI_OUT_OF_RESOURCES,
		"an active form session rejects popup input ownership");
	mutex_lock_uninterruptible(&session->lock);
	session->callback_action=EFI_BROWSER_ACTION_CHANGED;
	mutex_unlock(&session->lock);
	check(efi_hii_popup_acquire(browser,&sequence)==EFI_OUT_OF_RESOURCES,
		"a callback without a question does not allow popup ownership");
	mutex_lock_uninterruptible(&session->lock);
	session->callback_action=EFI_BROWSER_ACTION_CHANGING;
	session->callback_question=(efi_hii_ifr_question*)session;
	mutex_unlock(&session->lock);
	popup_acquire_context other={.browser=browser};
	task*probe=task_create_kernel_ex(
		"popup-owner",popup_acquire_worker,&other,TASK_PRIORITY_DEFAULT,false
	);
	if(check(probe!=NULL,"start a second task for popup ownership")){
		task*pin=task_get(probe);
		if(!check(!selftest_task_start(probe),"run the second popup ownership task")){
			discard_kernel_task(&probe,&pin);
		}else{
			int code=-1;
			bool joined=!task_join(probe,&code);
			check(joined&&!code&&other.done&&other.status==EFI_OUT_OF_RESOURCES,
				"a second task cannot acquire a callback owner's popup");
			task_put(pin);
		}
	}
	check(efi_hii_popup_acquire(browser,&sequence)==EFI_SUCCESS,
		"a CHANGING form callback may own the shared console");
	uint64_t nested=0;
	check(efi_hii_popup_acquire(browser,&nested)==EFI_OUT_OF_RESOURCES,
		"a second popup cannot steal an active popup");
	efi_hii_popup_release(browser,sequence);
	mutex_lock_uninterruptible(&browser->lock);
	browser->session=NULL;
	mutex_unlock(&browser->lock);
	free(session);

	uint64_t popup_args[]={browser->popup_interface,0,0,0,0,0};
	uint64_t keyword_args[]={hii->keyword_interface,0,0,0};
	check(efi_hii_popup_method(NULL,browser,popup_args)==EFI_INVALID_PARAMETER,
		"missing popup arguments are rejected before Console access");
	check(efi_hii_keyword_method(NULL,hii,EFI_HII_KEYWORD_SET,keyword_args)==EFI_INVALID_PARAMETER,
		"missing keyword arguments are rejected");
	check(efi_domain_runtime_phase_enter(domain,EFI_DOMAIN_BOOT_SERVICES,EFI_DOMAIN_EXITING)&&
		efi_domain_runtime_phase_enter(domain,EFI_DOMAIN_EXITING,EFI_DOMAIN_RUNTIME),
		"advance the Runtime through ExitBootServices");
	check(efi_hii_popup_method(NULL,browser,popup_args)==EFI_NOT_READY,
		"popup service is unavailable after ExitBootServices");
	check(efi_hii_keyword_method(NULL,hii,EFI_HII_KEYWORD_SET,keyword_args)==EFI_NOT_READY,
		"keyword service is unavailable after ExitBootServices");
	efi_domain_runtime_phase_restore(domain,EFI_DOMAIN_BOOT_SERVICES);
done:
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static task*start_guest(efi_domain*domain,const char*mode){
	char*argv[]={"/efi/config-browser-probe.efi",(char*)mode,NULL};
	return user_task_create_format_args(
		"efi-hii-popup",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release_domain
	);
}

static void frozen_flow(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create an HII frozen-variable guest Runtime"))return;
	efi_form_browser_state*browser=NULL;
	uintn_t events[2]={0},done=0;
	static const efi_guid guid=CONFIG_BROWSER_FORMSET_GUID;
	task*child=NULL;
	task*pin=NULL;
	bool started=false,joined=false,frozen=false;
	int code=-1;
	if(!check(!efi_execution_tables_create(domain),"publish HII protocols for frozen variables"))goto done;
	browser=efi_provider_state(domain,EFI_PROVIDER_FORM_BROWSER);
	if(!check(browser&&
		efi_event_create(domain,0,0,0,0,&events[0])==EFI_SUCCESS&&
		efi_event_create(domain,0,0,0,0,&events[1])==EFI_SUCCESS&&
		guest_sync_done(domain,&done)&&
		efi_variable_set(domain,L"KeywordFreezeSync",&guid,
			EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(events),events)==EFI_SUCCESS,
		"prepare frozen-variable synchronization"))goto done;
	efi_hii_browser_test_handshake(browser,events[1]);
	child=start_guest(domain,"Y");
	if(!check(child!=NULL,"load the frozen-variable guest fixture"))goto done;
	pin=task_get(child);
	if(!check(!selftest_task_start(child),"start the frozen-variable guest fixture")){
		discard_user_task(&child,&pin);
		goto done;
	}
	started=true;
	uintn_t waits[2]={events[0],done};
	size_t ready=wait_events_timeout(domain,waits,2,5000);
	bool signaled=ready==0;
	bool completed=ready==1;
	check(signaled,"the frozen-variable guest reaches its synchronization point");
	if(signaled){
		efi_variables_freeze(domain);
		frozen=true;
		check(efi_event_signal(domain,events[1])==EFI_SUCCESS,
			"release the frozen-variable guest");
	}else{
		efi_hii_browser_test_abort(browser);
		(void)efi_event_signal(domain,events[1]);
	}
	if(!completed)completed=wait_events_timeout(domain,&done,1,POPUP_RUN_WAIT_MS)==0;
	if(!completed){
		efi_hii_browser_test_abort(browser);
		(void)efi_event_signal(domain,events[1]);
		completed=wait_events_timeout(domain,&done,1,POPUP_EXIT_WAIT_MS)==0;
	}
	if(started)joined=!task_join(child,&code);
	check(signaled&&completed&&joined&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
		"frozen variables reject writes with access denied and remain unchanged");
done:
	if(started&&!joined&&pin){
		efi_hii_browser_test_abort(browser);
		(void)efi_event_signal(domain,events[1]);
		(void)wait_events_timeout(domain,&done,1,POPUP_EXIT_WAIT_MS);
		joined=!task_join(child,&code);
	}
	if(frozen)efi_variables_thaw(domain);
	if(pin)task_put(pin);
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static unsigned long long idle_transitions(task*pin){
	uint64_t last=__atomic_load_n(&pin->switches,__ATOMIC_RELAXED);
	unsigned stable=0;
	for(unsigned i=0;i<40;i++){
		task_msleep(50);
		uint64_t now=__atomic_load_n(&pin->switches,__ATOMIC_RELAXED);
		if(now==last)stable++;
		else stable=0;
		last=now;
		if(stable>=4)break;
	}
	uint64_t before=__atomic_load_n(&pin->switches,__ATOMIC_RELAXED);
	task_msleep(300);
	uint64_t after=__atomic_load_n(&pin->switches,__ATOMIC_RELAXED);
	return after-before;
}

static void popup_idle_flow(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create an HII popup idle guest Runtime"))return;
	efi_form_browser_state*browser=NULL;
	task*child=NULL;
	task*pin=NULL;
	uintn_t done=0;
	bool started=false,joined=false;
	int code=-1;
	if(!check(!efi_execution_tables_create(domain),"publish HII protocols for popup idle"))goto done;
	browser=efi_provider_state(domain,EFI_PROVIDER_FORM_BROWSER);
	if(!check(browser!=NULL,"locate the FormBrowser state for popup idle"))goto done;
	if(!check(guest_sync_done(domain,&done),"prepare the popup idle completion"))goto done;
	completion_reinit(&browser->popup_flush);
	child=start_guest(domain,"W");
	if(!check(child!=NULL,"load the popup idle guest fixture"))goto done;
	pin=task_get(child);
	if(!check(!selftest_task_start(child),"start the popup idle guest fixture")){
		discard_user_task(&child,&pin);
		goto done;
	}
	started=true;
	bool active=wait_for_completion_timeout(&browser->popup_flush,POPUP_RUN_WAIT_MS)==0;
	check(active,"the popup idle guest opens and blocks in a popup");
	if(active){
		unsigned long long transitions=idle_transitions(pin);
		log_info("EFI HII popup idle context switches: %llu",transitions);
		check(transitions<=4,"an open popup waits without polling");
	}
	efi_hii_browser_test_abort(browser);
	bool completed=wait_events_timeout(domain,&done,1,POPUP_EXIT_WAIT_MS)==0;
	if(!completed){
		efi_hii_browser_clear(browser);
		completed=wait_events_timeout(domain,&done,1,POPUP_EXIT_WAIT_MS)==0;
	}
	if(started)joined=!task_join(child,&code);
	check(completed&&joined&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
		"the popup idle guest aborts cleanly and unloads its fixture");
done:
	if(started&&!joined&&pin){
		efi_hii_browser_test_abort(browser);
		(void)wait_events_timeout(domain,&done,1,POPUP_EXIT_WAIT_MS);
		efi_hii_browser_clear(browser);
		joined=!task_join(child,&code);
	}
	if(pin)task_put(pin);
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static void browser_idle_flow(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create an HII form browser idle guest Runtime"))return;
	efi_form_browser_state*browser=NULL;
	task*child=NULL;
	task*pin=NULL;
	uintn_t done=0;
	bool started=false,joined=false;
	int code=-1;
	if(!check(!efi_execution_tables_create(domain),"publish HII protocols for form browser idle"))goto done;
	browser=efi_provider_state(domain,EFI_PROVIDER_FORM_BROWSER);
	if(!check(browser!=NULL,"locate the FormBrowser state for form browser idle"))goto done;
	if(!check(guest_sync_done(domain,&done),"prepare the form browser idle completion"))goto done;
	completion_reinit(&browser->browser_ready);
	child=start_guest(domain,"Z");
	if(!check(child!=NULL,"load the form browser idle guest fixture"))goto done;
	pin=task_get(child);
	if(!check(!selftest_task_start(child),"start the form browser idle guest fixture")){
		discard_user_task(&child,&pin);
		goto done;
	}
	started=true;
	bool ready=wait_for_completion_timeout(&browser->browser_ready,POPUP_RUN_WAIT_MS)==0;
	check(ready,"the form browser idle guest reaches an interactive form");
	if(ready){
		unsigned long long transitions=idle_transitions(pin);
		log_info("EFI HII form browser idle context switches: %llu",transitions);
		check(transitions<=4,"an idle form browser waits without polling");
	}
	efi_hii_browser_test_abort(browser);
	bool completed=wait_events_timeout(domain,&done,1,POPUP_EXIT_WAIT_MS)==0;
	if(!completed){
		efi_hii_browser_clear(browser);
		completed=wait_events_timeout(domain,&done,1,POPUP_EXIT_WAIT_MS)==0;
	}
	if(started)joined=!task_join(child,&code);
	check(completed&&joined&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
		"the form browser idle guest aborts cleanly and unloads its fixture");
done:
	if(started&&!joined&&pin){
		efi_hii_browser_test_abort(browser);
		(void)wait_events_timeout(domain,&done,1,POPUP_EXIT_WAIT_MS);
		efi_hii_browser_clear(browser);
		joined=!task_join(child,&code);
	}
	if(pin)task_put(pin);
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static void guest_handshake_timeout_flow(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create a held handshake Runtime"))return;
	efi_form_browser_state*browser=NULL;
	task*child=NULL;
	task*pin=NULL;
	uintn_t sync[2]={0},gate[2]={0},done=0;
	static const efi_guid guid=CONFIG_BROWSER_FORMSET_GUID;
	bool started=false,joined=false;
	int code=-1;
	if(!check(!efi_execution_tables_create(domain),"publish HII protocols for held handshake"))goto done;
	browser=efi_provider_state(domain,EFI_PROVIDER_FORM_BROWSER);
	if(!check(browser&&
		efi_event_create(domain,0,0,0,0,&sync[0])==EFI_SUCCESS&&
		efi_event_create(domain,0,0,0,0,&sync[1])==EFI_SUCCESS&&
		guest_sync_gate(domain,gate)&&guest_sync_done(domain,&done)&&
		efi_variable_set(domain,L"ConfigSync",&guid,
			EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(sync),sync)==EFI_SUCCESS,
		"prepare held handshake synchronization"))goto done;
	efi_hii_browser_test_handshake(browser,sync[1]);
	child=start_guest(domain,"D");
	if(!check(child!=NULL,"load the held handshake guest fixture"))goto done;
	pin=task_get(child);
	if(!check(!selftest_task_start(child),"start the held handshake guest fixture")){
		discard_user_task(&child,&pin);
		goto done;
	}
	started=true;
	bool at_gate=wait_events_timeout(domain,gate,1,POPUP_FLUSH_WAIT_MS)==0;
	check(at_gate,"the guest waits before signalling the handshake");
	bool signaled=efi_event_check(domain,sync[0])==EFI_SUCCESS;
	check(!signaled,"the guest holds its handshake until after the last check");
	efi_hii_browser_test_abort(browser);
	check(efi_event_signal(domain,gate[1])==EFI_SUCCESS,
		"release the guest after the last check");
	bool completed=wait_events_timeout(domain,&done,1,POPUP_EXIT_WAIT_MS)==0;
	check(completed,"the late-signalling guest exits after timeout teardown");
	if(!completed){
		(void)efi_event_signal(domain,sync[1]);
		efi_hii_browser_clear(browser);
		(void)efi_event_signal(domain,gate[1]);
		completed=wait_events_timeout(domain,&done,1,POPUP_EXIT_WAIT_MS)==0;
	}
	if(started)joined=!task_join(child,&code);
	check(completed&&joined&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
		"the late-signalling guest joins cleanly after timeout teardown");
done:
	if(started&&!joined&&pin){
		(void)efi_event_signal(domain,gate[1]);
		(void)efi_event_signal(domain,sync[1]);
		efi_hii_browser_test_abort(browser);
		(void)wait_events_timeout(domain,&done,1,POPUP_EXIT_WAIT_MS);
		joined=!task_join(child,&code);
	}
	if(pin)task_put(pin);
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static void guest_idle_hold_flow(const char*mode,bool late){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create a held idle guest Runtime"))return;
	efi_form_browser_state*browser=NULL;
	task*child=NULL;
	task*pin=NULL;
	uintn_t gate[3]={0},done=0;
	bool started=false,joined=false;
	int code=-1;
	if(!check(!efi_execution_tables_create(domain),"publish HII protocols for held idle guest"))goto done;
	browser=efi_provider_state(domain,EFI_PROVIDER_FORM_BROWSER);
	if(!check(browser&&(late?guest_sync_late_gate(domain,gate):guest_sync_gate(domain,gate))&&
		guest_sync_done(domain,&done),
		"prepare held idle guest synchronization"))goto done;
	if(mode[0]=='W')completion_reinit(&browser->popup_flush);
	else completion_reinit(&browser->browser_ready);
	child=start_guest(domain,mode);
	if(!check(child!=NULL,"load the held idle guest fixture"))goto done;
	pin=task_get(child);
	if(!check(!selftest_task_start(child),"start the held idle guest fixture")){
		discard_user_task(&child,&pin);
		goto done;
	}
	started=true;
	bool at_gate=wait_events_timeout(domain,gate,1,POPUP_FLUSH_WAIT_MS)==0;
	if(late)check(!at_gate,"the late idle guest has not signalled the first gate");
	else check(at_gate,"the held idle guest stops before its interactive call");
	bool ready=false;
	if(mode[0]=='W')ready=wait_for_completion_timeout(&browser->popup_flush,POPUP_HELD_WAIT_MS)==0;
	else ready=wait_for_completion_timeout(&browser->browser_ready,POPUP_HELD_WAIT_MS)==0;
	check(!ready,"the held idle guest misses the readiness deadline");
	efi_hii_browser_test_abort(browser);
	check(efi_event_signal(domain,gate[1])==EFI_SUCCESS,
		"release the held idle guest gate");
	if(late)check(efi_event_signal(domain,gate[2])==EFI_SUCCESS,
		"release the late idle guest");
	bool completed=wait_events_timeout(domain,&done,1,POPUP_EXIT_WAIT_MS)==0;
	check(completed,late?"the late idle guest exits without keyboard input after timeout abort":
		"the held idle guest exits without keyboard input after timeout abort");
	if(!completed){
		(void)efi_event_signal(domain,gate[1]);
		if(late)(void)efi_event_signal(domain,gate[2]);
		efi_hii_browser_clear(browser);
		completed=wait_events_timeout(domain,&done,1,POPUP_EXIT_WAIT_MS)==0;
	}
	if(started)joined=!task_join(child,&code);
	check(completed&&joined&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
		late?"the late idle guest joins cleanly after timeout abort":
		"the held idle guest joins cleanly after timeout abort");
done:
	if(started&&!joined&&pin){
		(void)efi_event_signal(domain,gate[1]);
		if(late)(void)efi_event_signal(domain,gate[2]);
		efi_hii_browser_test_abort(browser);
		(void)wait_events_timeout(domain,&done,1,POPUP_EXIT_WAIT_MS);
		efi_hii_browser_clear(browser);
		joined=!task_join(child,&code);
	}
	if(pin)task_put(pin);
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static void start_failure_flow(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create a start-failure Runtime"))return;
	task*worker=NULL,*worker_pin=NULL,*observer=NULL;
	task*child=NULL,*child_pin=NULL,*guest_observer=NULL;
	if(!check(!efi_execution_tables_create(domain),"publish HII protocols for start failure"))goto done;
	worker=task_create_kernel_ex(
		"popup-start-fail",noop_task,NULL,TASK_PRIORITY_DEFAULT,false
	);
	if(check(worker!=NULL,"create a kernel worker for forced start failure")){
		worker_pin=task_get(worker);
		observer=task_get(worker);
		inject_task_start_failure=true;
		bool failed=selftest_task_start(worker)!=0;
		inject_task_start_failure=false;
		check(failed,"forced kernel task start failure is reported");
		if(failed){
			discard_kernel_task(&worker,&worker_pin);
			check(observer&&
				__atomic_load_n(&observer->state,__ATOMIC_ACQUIRE)==TASK_DEAD&&
				__atomic_load_n(&observer->refs,__ATOMIC_ACQUIRE)==1,
				"failed kernel start releases task and pin references");
		}else{
			int code=-1;
			bool joined=!task_join(worker,&code);
			check(joined,"unexpected kernel start exits for cleanup");
			worker=NULL;
		}
		if(worker){task_free(worker);worker=NULL;}
		if(observer){task_put(observer);observer=NULL;}
		if(worker_pin){task_put(worker_pin);worker_pin=NULL;}
	}
	start_failure_domain_releases=0;
	char*argv[]={"/efi/config-browser-probe.efi",(char*)"M",NULL};
	child=user_task_create_format_args(
		"efi-hii-popup",argv[0],argv,NULL,"efi-arm64",
		efi_domain_ref(domain),release_domain_counted
	);
	if(check(child!=NULL,"create a guest for forced start failure")){
		child_pin=task_get(child);
		guest_observer=task_get(child);
		inject_task_start_failure=true;
		bool failed=selftest_task_start(child)!=0;
		inject_task_start_failure=false;
		check(failed,"forced guest task start failure is reported");
		if(failed){
			discard_user_task(&child,&child_pin);
			check(guest_observer&&
				__atomic_load_n(&guest_observer->state,__ATOMIC_ACQUIRE)==TASK_DEAD&&
				__atomic_load_n(&guest_observer->refs,__ATOMIC_ACQUIRE)==1&&
				start_failure_domain_releases==1,
				"failed guest start releases task and domain references");
		}else{
			int code=-1;
			bool joined=!task_join(child,&code);
			check(joined,"unexpected guest start exits for cleanup");
			child=NULL;
		}
		if(child){user_task_discard(child);child=NULL;}
		if(guest_observer){task_put(guest_observer);guest_observer=NULL;}
		if(child_pin){task_put(child_pin);child_pin=NULL;}
	}
done:
	inject_task_start_failure=false;
	if(observer)task_put(observer);
	if(worker)task_free(worker);
	if(worker_pin)task_put(worker_pin);
	if(child)user_task_discard(child);
	if(guest_observer)task_put(guest_observer);
	if(child_pin)task_put(child_pin);
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static void guest(const char*mode){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create an HII protocol guest Runtime"))return;
	if(!check(!efi_execution_tables_create(domain),"publish HII protocols for the guest"))goto done;
	efi_hii_database*hii=efi_provider_state(domain,EFI_PROVIDER_HII_DATABASE);
	char*argv[]={"/efi/config-browser-probe.efi",(char*)mode,NULL};
	task*child=user_task_create_format_args(
		"efi-hii-popup",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release_domain
	);
	if(!check(child!=NULL,"load the HII keyword guest fixture"))goto done;
	task*pin=task_get(child);
	if(!check(!selftest_task_start(child),"start the keyword guest fixture")){
		discard_user_task(&child,&pin);
		goto done;
	}
	int code=-1;
	bool joined=!task_join(child,&code);
	check(joined&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
		"guest ConfigKeyword and popup protocol flow succeeds");
	check(hii&&!efi_hii_keyword_element_count(hii),
		"keyword element accounting returns to zero");
	task_put(pin);
done:
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static int hii_popup_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/config-browser-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	char flow[16]={0};
	bool all=!cmdline_get_value(flow,sizeof(flow),"hii_popup_flow");
#define SELECT_FLOW(name) (all||!strcmp(flow,name))
	if(SELECT_FLOW("runtime"))runtime();
	if(SELECT_FLOW("lock"))string_lock_flow();
	if(SELECT_FLOW("draw"))drawing_flow();
	if(SELECT_FLOW("oom"))oom_flow();
	if(SELECT_FLOW("cap"))string_cap_flow();
	if(SELECT_FLOW("display"))display_only_flow();
	if(SELECT_FLOW("guests")){
		guest("M");
		guest("Q");
		guest("U");
		guest("X");
		guest("V");
		frozen_flow();
	}
	if(SELECT_FLOW("idle")){
		popup_idle_flow();
		browser_idle_flow();
	}
	if(SELECT_FLOW("overflow")){
		popup_overflow_flow();
		browser_overflow_flow();
	}
	if(SELECT_FLOW("popupworker"))popup_worker_flow();
	if(SELECT_FLOW("held"))popup_held_flow();
	if(SELECT_FLOW("prestart"))popup_prestart_flow();
	if(SELECT_FLOW("tpl"))tpl_flow();
	if(SELECT_FLOW("formworker"))browser_worker_retry_flow();
	if(SELECT_FLOW("handshake"))guest_handshake_timeout_flow();
	if(SELECT_FLOW("idleheld")){
		guest_idle_hold_flow("W",false);
		guest_idle_hold_flow("Z",false);
	}
	if(SELECT_FLOW("latew"))guest_idle_hold_flow("W",true);
	if(SELECT_FLOW("latez"))guest_idle_hold_flow("Z",true);
	if(SELECT_FLOW("startfailure"))start_failure_flow();
#undef SELECT_FLOW
	char qmp[8];
	if(all&&cmdline_get_value(qmp,sizeof(qmp),"hii_popup_qmp")){
		guest("P");
		guest("C");
	}
	log_info("EFI HII popup self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	efi_hii_popup,"efi-hii-popup","HII popup and configuration keyword protocols",
	hii_popup_selftest,SELFTEST_ALLOW_ENODEV|SELFTEST_EXPLICIT
);
