/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<limits.h>

typedef enum callback_slot{
	SLOT_IMMEDIATE,
	SLOT_FIFO_FIRST,
	SLOT_FIFO_SECOND,
	SLOT_PRIORITY,
	SLOT_CHAIN,
	SLOT_NESTED,
	SLOT_DEFERRED,
	SLOT_SELF_CLOSE,
	SLOT_CANCELLER,
	SLOT_CANCELLED,
	SLOT_WAIT,
	SLOT_WAIT_PLAIN,
	SLOT_WAIT_TIMEOUT,
	SLOT_GROUP_FIRST,
	SLOT_GROUP_SECOND,
	SLOT_GROUP_PLAIN,
	SLOT_MEMORY_MAP,
	SLOT_PROTOCOL,
	SLOT_RELATIVE,
	SLOT_PERIODIC,
	SLOT_COUNT,
}callback_slot;

typedef enum callback_marker{
	MARK_IMMEDIATE,
	MARK_FIRST,
	MARK_SECOND,
	MARK_PRIORITY,
	MARK_CHAIN_ENTER,
	MARK_NESTED,
	MARK_CHAIN_EXIT,
	MARK_DEFERRED,
	MARK_SELF_CLOSE,
	MARK_CANCELLER,
	MARK_CANCELLED,
	MARK_WAIT,
	MARK_GROUP_FIRST,
	MARK_GROUP_SECOND,
	MARK_PROTOCOL,
}callback_marker;

typedef enum callback_preservation_result{
	PRESERVE_SUCCESS,
	PRESERVE_TIMEOUT,
	PRESERVE_INTEGER,
	PRESERVE_VECTOR_ZERO,
	PRESERVE_VECTOR_EIGHT,
}callback_preservation_result;

typedef struct callback_context{
	callback_slot slot;
	callback_marker marker;
	efi_tpl tpl;
	volatile unsigned calls;
}callback_context;

static efi_system_table*system_table;
static efi_boot_services*boot;
static efi_event events[SLOT_COUNT];
static callback_context contexts[SLOT_COUNT];
static volatile callback_marker trace[32];
static volatile unsigned trace_count;
static const char16*phase=L"initialization";
static const char16*volatile callback_failure;
static efi_status actual_status=EFI_COMPROMISED_DATA,expected_status=EFI_SUCCESS;
static uint64_t counter_frequency;
static unsigned preserve_before,preserve_after;
static const efi_guid protocol_guid={0x239DFC5D,0x52AE,0x409E,{0xAC,0x28,0xE6,0x41,0x13,0xD7,0x91,0xBA}};
static const efi_guid event_group={0xB9B67D21,0xA1B5,0x448F,{0xB1,0x22,0x78,0x1C,0x6F,0xDD,0x4A,0x53}};
static const efi_guid memory_map_group={0x78BEE926,0x692F,0x48FD,{0x9E,0xDB,0x01,0x42,0x2E,0xF0,0xD7,0xAB}};
static efi_handle protocol_handle;
static void*protocol_registration;
static uint64_t protocol_values[2]={0x12345678,0x87654321};
static void*protocol_expected;
static void*protocol_installed;
static bool configuration_installed;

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

static void callback_error(const char16*message){
	if(!callback_failure)callback_failure=message;
}

static void record(callback_marker marker){
	if(trace_count>=sizeof(trace)/sizeof(trace[0]))callback_error(L"notification trace overflow");
	else trace[trace_count++]=marker;
}

static bool status_is(efi_status actual,efi_status expected){
	if(actual==expected)return true;
	actual_status=actual;
	expected_status=expected;
	return false;
}

static bool callback_valid(efi_event event,callback_context*context){
	if(!context||context<contexts||context>=contexts+SLOT_COUNT||(unsigned)context->slot>=SLOT_COUNT||event!=events[context->slot]){
		callback_error(L"wrong notification event or context");
		return false;
	}
	efi_tpl old=boot->raise_tpl(TPL_HIGH_LEVEL);
	boot->restore_tpl(old);
	if(old!=context->tpl){
		callback_error(L"notification executed at the wrong TPL");
		return false;
	}
	context->calls++;
	record(context->marker);
	return true;
}

static void efiapi record_notify(efi_event event,void*argument){
	(void)callback_valid(event,argument);
}

static void efiapi allocating_notify(efi_event event,void*argument){
	if(!callback_valid(event,argument))return;
	void*memory=NULL;
	if(boot->alloc_pool(efi_bs_data,256,&memory)!=EFI_SUCCESS||!memory){
		callback_error(L"AllocatePool inside notification failed");
		return;
	}
	memset(memory,0xA5,256);
	bool content=((uint8_t*)memory)[255]==0xA5;
	if(boot->free_pool(memory)!=EFI_SUCCESS)
		callback_error(L"FreePool inside notification failed");
	if(!content)callback_error(L"notification allocation was not writable");
}

static void efiapi chain_notify(efi_event event,void*argument){
	if(!callback_valid(event,argument))return;
	if(boot->signal_event(events[SLOT_DEFERRED])!=EFI_SUCCESS)
		callback_error(L"signal equal-TPL notification failed");
	if(contexts[SLOT_DEFERRED].calls)callback_error(L"equal-TPL notification nested prematurely");
	if(boot->signal_event(events[SLOT_NESTED])!=EFI_SUCCESS)
		callback_error(L"signal higher-TPL notification failed");
	if(contexts[SLOT_NESTED].calls!=1)callback_error(L"higher-TPL notification did not nest");
	if(contexts[SLOT_DEFERRED].calls)callback_error(L"lower-TPL notification ran before callback return");
	record(MARK_CHAIN_EXIT);
}

static void efiapi self_close_notify(efi_event event,void*argument){
	callback_context*context=argument;
	if(!callback_valid(event,context))return;
	if(boot->close_event(event)!=EFI_SUCCESS)callback_error(L"notification could not close itself");
	else events[context->slot]=NULL;
}

static void efiapi cancel_notify(efi_event event,void*argument){
	if(!callback_valid(event,argument))return;
	if(boot->close_event(events[SLOT_CANCELLED])!=EFI_SUCCESS)
		callback_error(L"notification could not cancel a queued callback");
	else events[SLOT_CANCELLED]=NULL;
}

static void efiapi wait_notify(efi_event event,void*argument){
	if(!callback_valid(event,argument))return;
	if(boot->signal_event(event)!=EFI_SUCCESS)callback_error(L"wait notification could not signal itself");
}

static void efiapi protocol_notify(efi_event event,void*argument){
	if(!callback_valid(event,argument))return;
	void*interface=NULL;
	if(boot->locate_proto(&protocol_guid,protocol_registration,&interface)!=EFI_SUCCESS||interface!=protocol_expected)
		callback_error(L"protocol callback did not locate its installed interface");
	if(boot->locate_proto(&protocol_guid,protocol_registration,&interface)!=EFI_NOT_FOUND)
		callback_error(L"protocol callback registration cursor was not consumed");
}

static void efiapi group_notify(efi_event event,void*argument){
	if(!callback_valid(event,argument))return;
	if(boot->check_event(events[SLOT_GROUP_PLAIN])!=EFI_SUCCESS)
		callback_error(L"group peer was not signaled before notification dispatch");
}

static void efiapi timer_notify(efi_event event,void*argument){
	callback_context*context=argument;
	if(!context||context<contexts||context>=contexts+SLOT_COUNT||(unsigned)context->slot>=SLOT_COUNT||event!=events[context->slot])
		callback_error(L"wrong timer callback event or context");
	else context->calls++;
	/* x9/q0 and the upper half of q8 are caller-clobbered in the ordinary AAPCS64 ABI. */
	__asm__ volatile("mov x9, xzr; movi v0.16b, #0; movi v8.16b, #0":::"x9","v0","v8","memory");
}

static bool create(callback_slot slot,uint32_t type,efi_tpl tpl,efi_event_notify notify,callback_marker marker){
	contexts[slot]=(callback_context){.slot=slot,.marker=marker,.tpl=tpl};
	return status_is(boot->create_event(type,tpl,notify,&contexts[slot],&events[slot]),EFI_SUCCESS);
}

static bool close_slot(callback_slot slot){
	if(!events[slot])return true;
	if(!status_is(boot->close_event(events[slot]),EFI_SUCCESS))return false;
	events[slot]=NULL;
	return true;
}

static bool trace_is(const callback_marker*expected,unsigned count){
	if(callback_failure||trace_count!=count)return false;
	for(unsigned i=0;i<count;i++)if(trace[i]!=expected[i])return false;
	return true;
}

static bool immediate_tests(void){
	phase=L"CreateEventEx with no group and synchronous notification allocation";
	contexts[SLOT_IMMEDIATE]=(callback_context){.slot=SLOT_IMMEDIATE,.marker=MARK_IMMEDIATE,.tpl=TPL_CALLBACK};
	efi_status status=boot->create_event_ex(
		EVT_NOTIFY_SIGNAL,TPL_CALLBACK,allocating_notify,&contexts[SLOT_IMMEDIATE],NULL,&events[SLOT_IMMEDIATE]
	);
	if(!status_is(status,EFI_SUCCESS))return false;
	if(!status_is(boot->signal_event(events[SLOT_IMMEDIATE]),EFI_SUCCESS)||contexts[SLOT_IMMEDIATE].calls!=1||callback_failure)
		return false;
	phase=L"CheckEvent and WaitForEvent reject signal notifications";
	uintn_t index=SIZE_MAX;
	if(!status_is(boot->check_event(events[SLOT_IMMEDIATE]),EFI_INVALID_PARAMETER))return false;
	if(!status_is(boot->wait_for_event(1,&events[SLOT_IMMEDIATE],&index),EFI_INVALID_PARAMETER)||index!=0)return false;
	phase=L"SignalEvent defers at TPL_HIGH_LEVEL and RestoreTPL dispatches";
	efi_tpl old=boot->raise_tpl(TPL_HIGH_LEVEL);
	efi_status first=boot->signal_event(events[SLOT_IMMEDIATE]);
	efi_status second=boot->signal_event(events[SLOT_IMMEDIATE]);
	bool deferred=contexts[SLOT_IMMEDIATE].calls==1;
	boot->restore_tpl(old);
	if(old!=TPL_APPLICATION||!status_is(first,EFI_SUCCESS)||!status_is(second,EFI_SUCCESS)||!deferred)
		return false;
	if(contexts[SLOT_IMMEDIATE].calls!=2||callback_failure)return false;
	return close_slot(SLOT_IMMEDIATE);
}

static bool priority_tests(void){
	phase=L"notification TPL priority, FIFO ordering and duplicate signal coalescing";
	if(!create(SLOT_FIFO_FIRST,EVT_NOTIFY_SIGNAL,TPL_CALLBACK,record_notify,MARK_FIRST)||
		!create(SLOT_FIFO_SECOND,EVT_NOTIFY_SIGNAL,TPL_CALLBACK,record_notify,MARK_SECOND)||
		!create(SLOT_PRIORITY,EVT_NOTIFY_SIGNAL,TPL_NOTIFY,record_notify,MARK_PRIORITY))return false;
	trace_count=0;
	efi_tpl old=boot->raise_tpl(TPL_HIGH_LEVEL);
	efi_status statuses[4];
	statuses[0]=boot->signal_event(events[SLOT_FIFO_SECOND]);
	statuses[1]=boot->signal_event(events[SLOT_FIFO_FIRST]);
	statuses[2]=boot->signal_event(events[SLOT_FIFO_SECOND]);
	statuses[3]=boot->signal_event(events[SLOT_PRIORITY]);
	bool deferred=!trace_count;
	boot->restore_tpl(old);
	for(unsigned i=0;i<sizeof(statuses)/sizeof(statuses[0]);i++)if(!status_is(statuses[i],EFI_SUCCESS))return false;
	const callback_marker expected[]={MARK_PRIORITY,MARK_SECOND,MARK_FIRST};
	if(!deferred||!trace_is(expected,sizeof(expected)/sizeof(expected[0])))return false;
	if(contexts[SLOT_PRIORITY].calls!=1||contexts[SLOT_FIFO_FIRST].calls!=1||contexts[SLOT_FIFO_SECOND].calls!=1)return false;
	return close_slot(SLOT_FIFO_FIRST)&&close_slot(SLOT_FIFO_SECOND)&&close_slot(SLOT_PRIORITY);
}

static bool nesting_tests(void){
	phase=L"callback service reentrancy, higher-TPL nesting and equal-TPL deferral";
	if(!create(SLOT_CHAIN,EVT_NOTIFY_SIGNAL,TPL_CALLBACK,chain_notify,MARK_CHAIN_ENTER)||
		!create(SLOT_NESTED,EVT_NOTIFY_SIGNAL,TPL_NOTIFY,record_notify,MARK_NESTED)||
		!create(SLOT_DEFERRED,EVT_NOTIFY_SIGNAL,TPL_CALLBACK,record_notify,MARK_DEFERRED))return false;
	trace_count=0;
	if(!status_is(boot->signal_event(events[SLOT_CHAIN]),EFI_SUCCESS))return false;
	const callback_marker expected[]={MARK_CHAIN_ENTER,MARK_NESTED,MARK_CHAIN_EXIT,MARK_DEFERRED};
	if(!trace_is(expected,sizeof(expected)/sizeof(expected[0])))return false;
	return close_slot(SLOT_CHAIN)&&close_slot(SLOT_NESTED)&&close_slot(SLOT_DEFERRED);
}

static bool closing_tests(void){
	phase=L"callback closes its own event";
	if(!create(SLOT_SELF_CLOSE,EVT_NOTIFY_SIGNAL,TPL_CALLBACK,self_close_notify,MARK_SELF_CLOSE))return false;
	efi_event closed=events[SLOT_SELF_CLOSE];
	if(!status_is(boot->signal_event(closed),EFI_SUCCESS)||events[SLOT_SELF_CLOSE]||contexts[SLOT_SELF_CLOSE].calls!=1||callback_failure)
		return false;
	if(!status_is(boot->signal_event(closed),EFI_INVALID_PARAMETER)||!status_is(boot->close_event(closed),EFI_INVALID_PARAMETER))
		return false;
	phase=L"higher-TPL callback closes a queued lower-TPL event";
	if(!create(SLOT_CANCELLER,EVT_NOTIFY_SIGNAL,TPL_NOTIFY,cancel_notify,MARK_CANCELLER)||
		!create(SLOT_CANCELLED,EVT_NOTIFY_SIGNAL,TPL_CALLBACK,record_notify,MARK_CANCELLED))return false;
	trace_count=0;
	efi_tpl old=boot->raise_tpl(TPL_HIGH_LEVEL);
	efi_status cancelled=boot->signal_event(events[SLOT_CANCELLED]);
	efi_status canceller=boot->signal_event(events[SLOT_CANCELLER]);
	boot->restore_tpl(old);
	const callback_marker expected[]={MARK_CANCELLER};
	if(!status_is(cancelled,EFI_SUCCESS)||!status_is(canceller,EFI_SUCCESS)||!trace_is(expected,1))return false;
	if(events[SLOT_CANCELLED]||contexts[SLOT_CANCELLED].calls)return false;
	return close_slot(SLOT_CANCELLER);
}

static bool wait_tests(void){
	phase=L"CheckEvent executes a wait notification and consumes its signal";
	if(!create(SLOT_WAIT,EVT_NOTIFY_WAIT,TPL_CALLBACK,wait_notify,MARK_WAIT)||
		!create(SLOT_WAIT_PLAIN,0,0,NULL,MARK_WAIT)||!create(SLOT_WAIT_TIMEOUT,EVT_TIMER,0,NULL,MARK_WAIT))return false;
	if(!status_is(boot->check_event(events[SLOT_WAIT]),EFI_SUCCESS)||contexts[SLOT_WAIT].calls!=1||callback_failure)return false;
	if(!status_is(boot->check_event(events[SLOT_WAIT]),EFI_SUCCESS)||contexts[SLOT_WAIT].calls!=2||callback_failure)return false;
	phase=L"WaitForEvent executes a wait callback and returns its ordered index";
	if(!status_is(boot->set_timer(events[SLOT_WAIT_TIMEOUT],timer_relative,20000000),EFI_SUCCESS))return false;
	efi_event waiting[]={events[SLOT_WAIT_PLAIN],events[SLOT_WAIT],events[SLOT_WAIT_TIMEOUT]};
	uintn_t index=SIZE_MAX;
	if(!status_is(boot->wait_for_event(3,waiting,&index),EFI_SUCCESS)||index!=1||contexts[SLOT_WAIT].calls!=3||callback_failure)
		return false;
	if(!status_is(boot->signal_event(events[SLOT_WAIT_PLAIN]),EFI_SUCCESS)||
		!status_is(boot->signal_event(events[SLOT_WAIT]),EFI_SUCCESS))return false;
	index=SIZE_MAX;
	if(!status_is(boot->wait_for_event(3,waiting,&index),EFI_SUCCESS)||index!=0||contexts[SLOT_WAIT].calls!=3)return false;
	if(!status_is(boot->check_event(events[SLOT_WAIT]),EFI_SUCCESS)||contexts[SLOT_WAIT].calls!=3)return false;
	if(!status_is(boot->set_timer(events[SLOT_WAIT_TIMEOUT],timer_cancel,0),EFI_SUCCESS))return false;
	return close_slot(SLOT_WAIT)&&close_slot(SLOT_WAIT_PLAIN)&&close_slot(SLOT_WAIT_TIMEOUT);
}

static bool protocol_tests(void){
	phase=L"protocol installation invokes its registered notification";
	if(!create(SLOT_PROTOCOL,EVT_NOTIFY_SIGNAL,TPL_CALLBACK,protocol_notify,MARK_PROTOCOL))return false;
	if(!status_is(boot->register_proto_notify(&protocol_guid,events[SLOT_PROTOCOL],&protocol_registration),EFI_SUCCESS))return false;
	if(!protocol_registration||contexts[SLOT_PROTOCOL].calls)return false;
	protocol_expected=&protocol_values[0];
	efi_status status=boot->install_proto_interface(&protocol_handle,&protocol_guid,efi_native_interface,protocol_expected);
	if(status==EFI_SUCCESS)protocol_installed=protocol_expected;
	if(!status_is(status,EFI_SUCCESS)||contexts[SLOT_PROTOCOL].calls!=1||callback_failure)return false;
	phase=L"protocol reinstallation invokes notification with an updated registration cursor";
	protocol_expected=&protocol_values[1];
	status=boot->reinstall_proto_interface(protocol_handle,&protocol_guid,protocol_installed,protocol_expected);
	if(status==EFI_SUCCESS)protocol_installed=protocol_expected;
	if(!status_is(status,EFI_SUCCESS)||contexts[SLOT_PROTOCOL].calls!=2||callback_failure)return false;
	if(!status_is(boot->uninstall_proto_interface(protocol_handle,&protocol_guid,protocol_installed),EFI_SUCCESS))return false;
	protocol_installed=NULL;
	return close_slot(SLOT_PROTOCOL);
}

static bool group_tests(void){
	phase=L"CreateEventEx signals every custom group member before its callbacks";
	contexts[SLOT_GROUP_FIRST]=(callback_context){.slot=SLOT_GROUP_FIRST,.marker=MARK_GROUP_FIRST,.tpl=TPL_CALLBACK};
	contexts[SLOT_GROUP_SECOND]=(callback_context){.slot=SLOT_GROUP_SECOND,.marker=MARK_GROUP_SECOND,.tpl=TPL_CALLBACK};
	efi_status status=boot->create_event_ex(
		EVT_NOTIFY_SIGNAL,TPL_CALLBACK,group_notify,&contexts[SLOT_GROUP_FIRST],&event_group,&events[SLOT_GROUP_FIRST]
	);
	if(!status_is(status,EFI_SUCCESS))return false;
	status=boot->create_event_ex(
		EVT_NOTIFY_SIGNAL,TPL_CALLBACK,record_notify,&contexts[SLOT_GROUP_SECOND],&event_group,&events[SLOT_GROUP_SECOND]
	);
	if(!status_is(status,EFI_SUCCESS))return false;
	if(!status_is(boot->create_event_ex(0,0,NULL,NULL,&event_group,&events[SLOT_GROUP_PLAIN]),EFI_SUCCESS))return false;
	if(!status_is(boot->check_event(events[SLOT_GROUP_PLAIN]),EFI_NOT_READY)||
		!status_is(boot->signal_event(events[SLOT_GROUP_FIRST]),EFI_SUCCESS))return false;
	if(contexts[SLOT_GROUP_FIRST].calls!=1||contexts[SLOT_GROUP_SECOND].calls!=1||callback_failure)return false;
	if(!status_is(boot->check_event(events[SLOT_GROUP_PLAIN]),EFI_NOT_READY))return false;
	phase=L"custom group notification deferral and coalescing at TPL_HIGH_LEVEL";
	efi_tpl old=boot->raise_tpl(TPL_HIGH_LEVEL);
	efi_status first=boot->signal_event(events[SLOT_GROUP_FIRST]);
	efi_status duplicate=boot->signal_event(events[SLOT_GROUP_FIRST]);
	efi_status peer=boot->signal_event(events[SLOT_GROUP_SECOND]);
	bool deferred=contexts[SLOT_GROUP_FIRST].calls==1&&contexts[SLOT_GROUP_SECOND].calls==1;
	boot->restore_tpl(old);
	if(!status_is(first,EFI_SUCCESS)||!status_is(duplicate,EFI_SUCCESS)||!status_is(peer,EFI_SUCCESS)||!deferred)return false;
	if(contexts[SLOT_GROUP_FIRST].calls!=2||contexts[SLOT_GROUP_SECOND].calls!=2||callback_failure)return false;
	if(!status_is(boot->check_event(events[SLOT_GROUP_PLAIN]),EFI_NOT_READY))return false;
	phase=L"configuration table publication signals its matching event group";
	if(!status_is(boot->install_cfg_table(&event_group,&protocol_values[0]),EFI_SUCCESS))return false;
	configuration_installed=true;
	if(contexts[SLOT_GROUP_FIRST].calls!=3||contexts[SLOT_GROUP_SECOND].calls!=3||callback_failure)return false;
	if(!status_is(boot->install_cfg_table(&event_group,NULL),EFI_SUCCESS))return false;
	configuration_installed=false;
	if(contexts[SLOT_GROUP_FIRST].calls!=4||contexts[SLOT_GROUP_SECOND].calls!=4||callback_failure)return false;
	return close_slot(SLOT_GROUP_FIRST)&&close_slot(SLOT_GROUP_SECOND)&&close_slot(SLOT_GROUP_PLAIN);
}

static void efiapi memory_map_notify(efi_event event,void*argument){
	callback_context*context=argument;
	if(context!=&contexts[SLOT_MEMORY_MAP]||event!=events[SLOT_MEMORY_MAP])callback_error(L"wrong memory map notification context");
	else context->calls++;
}

static bool memory_map_tests(void){
	phase=L"allocation and free signal the memory map change group";
	contexts[SLOT_MEMORY_MAP]=(callback_context){.slot=SLOT_MEMORY_MAP,.tpl=TPL_CALLBACK};
	efi_status status=boot->create_event_ex(
		EVT_NOTIFY_SIGNAL,TPL_CALLBACK,memory_map_notify,&contexts[SLOT_MEMORY_MAP],&memory_map_group,&events[SLOT_MEMORY_MAP]
	);
	if(!status_is(status,EFI_SUCCESS))return false;
	unsigned before=contexts[SLOT_MEMORY_MAP].calls;
	void*allocation=NULL;
	if(!status_is(boot->alloc_pool(efi_bs_data,256,&allocation),EFI_SUCCESS))return false;
	bool notified=contexts[SLOT_MEMORY_MAP].calls>before;
	before=contexts[SLOT_MEMORY_MAP].calls;
	if(!status_is(boot->free_pool(allocation),EFI_SUCCESS))return false;
	if(!notified||contexts[SLOT_MEMORY_MAP].calls<=before||callback_failure)return false;
	return close_slot(SLOT_MEMORY_MAP);
}

static uint64_t counter_read(void){
	uint64_t value;
	__asm__ volatile("isb; mrs %0, cntvct_el0":"=r"(value)::"memory");
	return value;
}

static bool await_calls(callback_context*context,unsigned minimum){
	uint64_t start=counter_read();
	uint64_t limit=counter_frequency*2;
	while(context->calls<minimum){
		if(counter_read()-start>=limit)return false;
		__asm__ volatile("yield":::"memory");
	}
	return !callback_failure;
}

static bool await_preserved(callback_context*context,unsigned additional){
	unsigned result;
	uint64_t iterations=UINT64_C(512)*1024*1024;
	preserve_before=context->calls;
	/* No call or trapped counter read occurs here: timer IRQs must interrupt the guest. */
	__asm__ volatile(
		"mov x10, %[iterations]\n"
		"movz x9, #0xace0\n"
		"movk x9, #0x2468, lsl #16\n"
		"movk x9, #0x9bdf, lsl #32\n"
		"movk x9, #0x1357, lsl #48\n"
		"movi v0.16b, #0xa5\n"
		"movi v8.16b, #0x5a\n"
		"ldr w15, [%[calls]]\n"
		"add w15, w15, %w[additional]\n"
		"1: ldr w11, [%[calls]]\n"
		"cmp w11, w15\n"
		"b.hs 2f\n"
		"subs x10, x10, #1\n"
		"b.eq 3f\n"
		"yield\n"
		"b 1b\n"
		"2: movz x13, #0xace0\n"
		"movk x13, #0x2468, lsl #16\n"
		"movk x13, #0x9bdf, lsl #32\n"
		"movk x13, #0x1357, lsl #48\n"
		"cmp x9, x13\n"
		"b.ne 5f\n"
		"movi v1.16b, #0xa5\n"
		"cmeq v1.16b, v0.16b, v1.16b\n"
		"uminv b1, v1.16b\n"
		"umov w14, v1.b[0]\n"
		"cmp w14, #255\n"
		"b.ne 6f\n"
		"movi v1.16b, #0x5a\n"
		"cmeq v1.16b, v8.16b, v1.16b\n"
		"uminv b1, v1.16b\n"
		"umov w14, v1.b[0]\n"
		"cmp w14, #255\n"
		"b.ne 7f\n"
		"mov %w[result], #%c[success]\n"
		"b 4f\n"
		"3: mov %w[result], #%c[timeout]\n"
		"b 4f\n"
		"5: mov %w[result], #%c[integer]\n"
		"b 4f\n"
		"6: mov %w[result], #%c[vector_zero]\n"
		"b 4f\n"
		"7: mov %w[result], #%c[vector_eight]\n"
		"4:\n"
		:[result]"=&r"(result)
		:[calls]"r"(&context->calls),[additional]"r"(additional),[iterations]"r"(iterations),
		[success]"i"(PRESERVE_SUCCESS),[timeout]"i"(PRESERVE_TIMEOUT),[integer]"i"(PRESERVE_INTEGER),
		[vector_zero]"i"(PRESERVE_VECTOR_ZERO),[vector_eight]"i"(PRESERVE_VECTOR_EIGHT)
		:"x9","x10","x11","x12","x13","x14","x15","v0","v1","v8","cc","memory"
	);
	preserve_after=context->calls;
	switch((callback_preservation_result)result){
		case PRESERVE_SUCCESS:break;
		case PRESERVE_TIMEOUT:callback_error(L"pure guest IRQ wait exceeded its iteration limit");break;
		case PRESERVE_INTEGER:callback_error(L"asynchronous callback corrupted the guest integer register");break;
		case PRESERVE_VECTOR_ZERO:callback_error(L"asynchronous callback corrupted the guest q0 register");break;
		case PRESERVE_VECTOR_EIGHT:callback_error(L"asynchronous callback corrupted the guest q8 register");break;
	}
	return result==PRESERVE_SUCCESS&&!callback_failure;
}

static void guest_delay(unsigned milliseconds){
	uint64_t start=counter_read();
	uint64_t limit=counter_frequency/1000*milliseconds;
	while(counter_read()-start<limit)__asm__ volatile("yield":::"memory");
}

static bool timer_tests(void){
	phase=L"relative callback timer advances while guest executes no EFI services";
	__asm__ volatile("mrs %0, cntfrq_el0":"=r"(counter_frequency));
	if(counter_frequency<1000||counter_frequency>UINT64_MAX/2)return false;
	if(!create(SLOT_RELATIVE,EVT_TIMER|EVT_NOTIFY_SIGNAL,TPL_CALLBACK,timer_notify,MARK_WAIT))return false;
	if(!status_is(boot->set_timer(events[SLOT_RELATIVE],timer_relative,200000),EFI_SUCCESS)||
		!await_calls(&contexts[SLOT_RELATIVE],1))return false;
	guest_delay(50);
	if(contexts[SLOT_RELATIVE].calls!=1||callback_failure)return false;
	if(!status_is(boot->set_timer(events[SLOT_RELATIVE],timer_cancel,0),EFI_SUCCESS)||!close_slot(SLOT_RELATIVE))return false;
	phase=L"periodic callback timer advances without service polling";
	if(!create(SLOT_PERIODIC,EVT_TIMER|EVT_NOTIFY_SIGNAL,TPL_CALLBACK,timer_notify,MARK_WAIT))return false;
	if(!status_is(boot->set_timer(events[SLOT_PERIODIC],timer_periodic,200000),EFI_SUCCESS)||
		!await_calls(&contexts[SLOT_PERIODIC],3))return false;
	phase=L"asynchronous callback preserves guest integer and complete SIMD registers";
	if(!await_preserved(&contexts[SLOT_PERIODIC],2))return false;
	phase=L"timer cancel and CloseEvent stop asynchronous callbacks";
	if(!status_is(boot->set_timer(events[SLOT_PERIODIC],timer_cancel,0),EFI_SUCCESS))return false;
	unsigned stopped=contexts[SLOT_PERIODIC].calls;
	guest_delay(50);
	if(contexts[SLOT_PERIODIC].calls!=stopped||callback_failure)return false;
	if(!status_is(boot->set_timer(events[SLOT_PERIODIC],timer_periodic,200000),EFI_SUCCESS)||
		!await_calls(&contexts[SLOT_PERIODIC],stopped+1)||!close_slot(SLOT_PERIODIC))return false;
	stopped=contexts[SLOT_PERIODIC].calls;
	guest_delay(50);
	return contexts[SLOT_PERIODIC].calls==stopped&&!callback_failure;
}

static bool cleanup(void){
	bool success=true;
	if(configuration_installed){
		if(boot->install_cfg_table(&event_group,NULL)!=EFI_SUCCESS)success=false;
		else configuration_installed=false;
	}
	if(protocol_installed){
		if(boot->uninstall_proto_interface(protocol_handle,&protocol_guid,protocol_installed)!=EFI_SUCCESS)success=false;
		else protocol_installed=NULL;
	}
	for(unsigned i=0;i<SLOT_COUNT;i++){
		if(!events[i])continue;
		if(boot->close_event(events[i])!=EFI_SUCCESS)success=false;
		else events[i]=NULL;
	}
	return success;
}

static void output_hex(efi_status value){
	char16 text[19]={L'0',L'x'};
	for(unsigned i=0;i<16;i++){
		unsigned digit=(value>>(60-i*4))&15;
		text[i+2]=digit<10?L'0'+digit:L'a'+digit-10;
	}
	(void)system_table->con_stdout->output_string(system_table->con_stdout,text);
}

#ifdef EFI_CALLBACK_FAULT
static void efiapi fault_notify(efi_event event,void*context){
	(void)event;
	(void)context;
	__asm__ volatile("mov x9, #1; ldr xzr, [x9]":::"x9","memory");
}
#endif

efi_status efi_entry(efi_handle handle,efi_system_table*system){
	if(!handle||!system||!system->boot_services||!system->con_stdout)return EFI_LOAD_ERROR;
	system_table=system;
	boot=system->boot_services;
#ifdef EFI_CALLBACK_FAULT
	efi_event event=NULL;
	efi_status status=boot->create_event(EVT_NOTIFY_SIGNAL,TPL_CALLBACK,fault_notify,NULL,&event);
	if(status!=EFI_SUCCESS)return status;
	(void)boot->signal_event(event);
	(void)boot->close_event(event);
	return EFI_COMPROMISED_DATA;
#else
	if(
		immediate_tests()&&priority_tests()&&nesting_tests()&&closing_tests()&&wait_tests()&&group_tests()&&
		memory_map_tests()&&protocol_tests()&&timer_tests()
	){
		phase=L"final event cleanup";
		if(cleanup()&&!callback_failure)
			return system->con_stdout->output_string(system->con_stdout,L"EFI callback service probe passed\r\n");
	}
	bool cleaned=cleanup();
	(void)system->con_stdout->output_string(system->con_stdout,L"EFI callback service probe failed: ");
	(void)system->con_stdout->output_string(system->con_stdout,(char16*)phase);
	if(callback_failure){
		(void)system->con_stdout->output_string(system->con_stdout,L"; ");
		(void)system->con_stdout->output_string(system->con_stdout,(char16*)callback_failure);
	}
	(void)system->con_stdout->output_string(system->con_stdout,L"; actual=");
	output_hex(actual_status);
	(void)system->con_stdout->output_string(system->con_stdout,L" expected=");
	output_hex(expected_status);
	if(preserve_before||preserve_after){
		(void)system->con_stdout->output_string(system->con_stdout,L"; timer calls before/after=");
		output_hex((efi_status)preserve_before);
		(void)system->con_stdout->output_string(system->con_stdout,L"/");
		output_hex((efi_status)preserve_after);
	}
	if(!cleaned)(void)system->con_stdout->output_string(system->con_stdout,L"; cleanup failed");
	(void)system->con_stdout->output_string(system->con_stdout,L"\r\n");
	return EFI_COMPROMISED_DATA;
#endif
}
