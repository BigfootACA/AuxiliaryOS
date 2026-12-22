/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-exec"
#include"execution-private.h"
#include"../providers/provider-private.h"
#include"../providers/reset-notification/reset-notification-private.h"
#include"service-trace.h"
#include"service-delay.h"
#if defined(HAVE_cpu_context_aarch64)
#include"boot-exit-private.h"
#endif

static bool dispatch_service(
	exec_binding*binding,task*owner,cpu_context*context,efi_service_trace_call*trace
){
#if defined(HAVE_cpu_context_aarch64)
	efi_execution*image=container_of(binding,efi_execution,binding);
	cpu_context_aarch64*cpu=&context->arm64;
	efi_status status=EFI_UNSUPPORTED;
	efi_service_id service;
	bool live;
	if((cpu->esr&0xFFFF)!=EFI_SVC_IMMEDIATE){
		cpu->x0=(uint64_t)-ENOSYS;
		return true;
	}
	if(cpu->x8>=EFI_SVC_COUNT){
		cpu->x0=EFI_UNSUPPORTED;
		return true;
	}
	service=(efi_service_id)cpu->x8;
	mutex_lock_uninterruptible(&image->domain->lock);
	live=image->domain->state==EFI_DOMAIN_LIVE;
	mutex_unlock(&image->domain->lock);
	if(!live)task_exit_signal(SIGKILL);
	/* Hardware notification handlers cannot discover, allocate or wait for
	 * device refresh. Internal dispatcher waits also skip that work. */
	if(image->tpl<TPL_HIGH_LEVEL&&!image->boot_exit&&image->domain->runtime_phase==EFI_DOMAIN_BOOT_SERVICES&&image->kind!=EFI_EXECUTION_AP&&
		service!=EFI_SVC_CALLBACK_RETURN&&service!=EFI_SVC_IMAGE_CALL_RETURN&&
		service!=EFI_SVC_DISPATCH_EVENTS&&service!=EFI_SVC_AP_WAIT)
		(void)efi_providers_refresh(image->domain);
	if(service==EFI_SVC_CALLBACK_RETURN){
		if(!efi_execution_callback_return(image,owner,context))cpu->x0=EFI_INVALID_PARAMETER;
		return true;
	}
	if(service==EFI_SVC_DISPATCH_EVENTS)return efi_dispatcher_service(image,owner,context);
	if(service==EFI_SVC_AP_WAIT)return efi_mp_ap_service(image,owner,context);
	switch(service){
		case EFI_SVC_EXIT_BOOT_SERVICES:
			return efi_service_boot_exit(image,owner,context);
		case EFI_SVC_REINSTALL_PROTOCOL_INTERFACE:case EFI_SVC_UNINSTALL_PROTOCOL_INTERFACE:
		case EFI_SVC_UNINSTALL_MULTIPLE_PROTOCOL_INTERFACES:
			return efi_service_protocol_mutation(image,owner,service,context);
		case EFI_SVC_CONNECT_CONTROLLER:case EFI_SVC_DISCONNECT_CONTROLLER:case EFI_SVC_OPEN_PROTOCOL:
			return efi_controller_service(image,owner,service,context);
		case EFI_SVC_RETURN:case EFI_SVC_EXIT:
		case EFI_SVC_START_IMAGE:case EFI_SVC_UNLOAD_IMAGE:case EFI_SVC_IMAGE_CALL_RETURN:
			return efi_service_image(image,owner,service,context);
		default:break;
	}
	switch(service){
		case EFI_SVC_PROVIDER_METHOD:
			return efi_provider_service(image,owner,context);
		case EFI_SVC_LOAD_IMAGE:
			return efi_service_image_load(image,owner,context);
		case EFI_SVC_RAISE_TPL:
			status=image->tpl;
			if(cpu->x0>=image->tpl&&cpu->x0<=TPL_HIGH_LEVEL)efi_execution_tpl(image,cpu->x0);
			break;
		case EFI_SVC_RESTORE_TPL:
			if(cpu->x0>=TPL_APPLICATION&&cpu->x0<=image->tpl)efi_execution_tpl(image,cpu->x0);
			status=EFI_SUCCESS;
			break;
		case EFI_SVC_ALLOCATE_PAGES:
		case EFI_SVC_FREE_PAGES:
		case EFI_SVC_ALLOCATE_POOL:
		case EFI_SVC_FREE_POOL:
		case EFI_SVC_CALCULATE_CRC32:
		case EFI_SVC_COPY_MEM:
		case EFI_SVC_SET_MEM:
			status=efi_service_memory(image,service,cpu->gregs,trace);
			if(status==EFI_SUCCESS)switch(service){
				case EFI_SVC_ALLOCATE_PAGES:case EFI_SVC_FREE_PAGES:
				case EFI_SVC_ALLOCATE_POOL:case EFI_SVC_FREE_POOL:
					efi_events_signal_group(image->domain,&gEfiEventMemoryMapChangeGuid);
					break;
				default:break;
			}
			break;
		case EFI_SVC_GET_MEMORY_MAP:
			status=efi_service_memory_map(image,cpu->gregs);
			break;
		case EFI_SVC_GET_NEXT_MONOTONIC_COUNT:{
			uint64_t value;
			if(!cpu->x0||!efi_guest_memory_range(image->domain->mm,cpu->x0,sizeof(value),VM_WRITE))
				status=EFI_INVALID_PARAMETER;
			else if((status=efi_domain_monotonic_init(image->domain))==EFI_SUCCESS&&
				(status=efi_domain_monotonic_next(image->domain,&value))==EFI_SUCCESS&&
				mm_copy_to_user(image->domain->mm,cpu->x0,&value,sizeof(value)))status=EFI_INVALID_PARAMETER;
			break;
		}
		case EFI_SVC_SET_WATCHDOG_TIMER:
			status=efi_service_watchdog(image,cpu->gregs);
			break;
		case EFI_SVC_INSTALL_PROTOCOL_INTERFACE:
		case EFI_SVC_REINSTALL_PROTOCOL_INTERFACE:
		case EFI_SVC_UNINSTALL_PROTOCOL_INTERFACE:
		case EFI_SVC_HANDLE_PROTOCOL:
		case EFI_SVC_REGISTER_PROTOCOL_NOTIFY:
		case EFI_SVC_LOCATE_HANDLE:
		case EFI_SVC_LOCATE_DEVICE_PATH:
		case EFI_SVC_OPEN_PROTOCOL:
		case EFI_SVC_CLOSE_PROTOCOL:
		case EFI_SVC_OPEN_PROTOCOL_INFORMATION:
		case EFI_SVC_PROTOCOLS_PER_HANDLE:
		case EFI_SVC_LOCATE_HANDLE_BUFFER:
		case EFI_SVC_LOCATE_PROTOCOL:
			status=efi_service_protocol(image,service,cpu->gregs);
			break;
		case EFI_SVC_INSTALL_MULTIPLE_PROTOCOL_INTERFACES:
		case EFI_SVC_UNINSTALL_MULTIPLE_PROTOCOL_INTERFACES:
			status=efi_service_protocol_multiple(image,service,context);
			break;
		case EFI_SVC_RESET_SYSTEM:
			efi_domain_record_reset(image->domain,image->domain->mm,cpu->gregs);
			if(image->domain->handoff==EFI_HANDOFF_VM){
				efi_execution_abort(image,cpu->elr,"ResetSystem");
				task_exit(0);
			}
			return efi_reset_notification_begin(image, owner, context, cpu->gregs);
		case EFI_SVC_CREATE_EVENT:
		case EFI_SVC_SET_TIMER:
		case EFI_SVC_WAIT_FOR_EVENT:
		case EFI_SVC_SIGNAL_EVENT:
		case EFI_SVC_CLOSE_EVENT:
		case EFI_SVC_CHECK_EVENT:
		case EFI_SVC_CREATE_EVENT_EX:
			status=efi_service_event(image,service,cpu->gregs);
			break;
		case EFI_SVC_GET_TIME:
		case EFI_SVC_SET_TIME:
		case EFI_SVC_GET_WAKEUP_TIME:
		case EFI_SVC_SET_WAKEUP_TIME:
		case EFI_SVC_SET_VIRTUAL_ADDRESS_MAP:
		case EFI_SVC_CONVERT_POINTER:
		case EFI_SVC_GET_VARIABLE:
		case EFI_SVC_GET_NEXT_VARIABLE_NAME:
		case EFI_SVC_SET_VARIABLE:
		case EFI_SVC_GET_NEXT_HIGH_MONOTONIC_COUNT:
		case EFI_SVC_UPDATE_CAPSULE:
		case EFI_SVC_QUERY_CAPSULE_CAPABILITIES:
		case EFI_SVC_QUERY_VARIABLE_INFO:
			status=efi_service_runtime(image,service,cpu->gregs);
			break;
		case EFI_SVC_INSTALL_CONFIGURATION_TABLE:
			status=efi_service_configuration(image,cpu->gregs);
			break;
		case EFI_SVC_TEXT_RESET:
		case EFI_SVC_TEXT_OUTPUT_STRING:
		case EFI_SVC_TEXT_TEST_STRING:
		case EFI_SVC_TEXT_QUERY_MODE:
		case EFI_SVC_TEXT_SET_MODE:
		case EFI_SVC_TEXT_SET_ATTRIBUTE:
		case EFI_SVC_TEXT_CLEAR_SCREEN:
		case EFI_SVC_TEXT_SET_CURSOR_POSITION:
		case EFI_SVC_TEXT_ENABLE_CURSOR:
			status=efi_service_console(image,service,cpu->gregs);
			break;
		case EFI_SVC_STALL:
			status=efi_service_delay_begin(image,owner,cpu->x0);
			break;
		default:break;
	}
	cpu->x0=status;
	return true;
#else
	(void)trace;
	(void)binding;
	(void)owner;
	(void)context;
	return false;
#endif
}

bool efi_execution_syscall(exec_binding*binding,task*owner,cpu_context*context){
	efi_execution*image=container_of(binding,efi_execution,binding);
	efi_service_trace_call call=efi_service_trace_enter(image,owner,context);
	bool handled=dispatch_service(binding,owner,context,&call);
	if(handled)image->service_resume=true;
	efi_service_trace_return(call,image,owner,context);
	return handled;
}
