/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include"../providers/provider-private.h"
#include"../providers/console/console-method.h"

efi_status efi_service_console(efi_execution*image,efi_service_id service,const uint64_t*args){
	efi_console_method method;
	switch(service){
		case EFI_SVC_TEXT_RESET:method=EFI_CONSOLE_TEXT_RESET;break;
		case EFI_SVC_TEXT_OUTPUT_STRING:method=EFI_CONSOLE_TEXT_OUTPUT;break;
		case EFI_SVC_TEXT_TEST_STRING:method=EFI_CONSOLE_TEXT_TEST;break;
		case EFI_SVC_TEXT_QUERY_MODE:method=EFI_CONSOLE_TEXT_QUERY_MODE;break;
		case EFI_SVC_TEXT_SET_MODE:method=EFI_CONSOLE_TEXT_SET_MODE;break;
		case EFI_SVC_TEXT_SET_ATTRIBUTE:method=EFI_CONSOLE_TEXT_SET_ATTRIBUTE;break;
		case EFI_SVC_TEXT_CLEAR_SCREEN:method=EFI_CONSOLE_TEXT_CLEAR;break;
		case EFI_SVC_TEXT_SET_CURSOR_POSITION:method=EFI_CONSOLE_TEXT_POSITION;break;
		case EFI_SVC_TEXT_ENABLE_CURSOR:method=EFI_CONSOLE_TEXT_CURSOR;break;
		default:return EFI_UNSUPPORTED;
	}
	return efi_provider_invoke(image->domain,EFI_PROVIDER_CONSOLE,method,args);
}
