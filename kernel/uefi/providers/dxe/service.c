/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"dxe-private.h"

const efi_dxe_service*efi_dxe_service_get(unsigned method){
	if(method>=EFI_DXE_METHOD_COUNT)return NULL;
	FOREACH_INITDATA(INITDATA_EFI_DXE_SERVICE,item){
		const efi_dxe_service*service=item.data->value;
		if(service&&service->method==method)return service;
	}
	return NULL;
}

size_t efi_dxe_service_count(void){
	size_t count=0;
	FOREACH_INITDATA(INITDATA_EFI_DXE_SERVICE,item){
		const efi_dxe_service*service=item.data->value;
		if(service&&service->method<EFI_DXE_METHOD_COUNT)count++;
	}
	return count;
}

unsigned efi_dxe_argument_count(unsigned method){
	const efi_dxe_service*service=efi_dxe_service_get(method);
	return service?service->arguments:0;
}

/*
 * Status ownership is uniform across providers: invalid guest addresses or
 * scalar ranges are EFI_INVALID_PARAMETER, stale handles and GUIDs are
 * EFI_NOT_FOUND/EFI_NO_MEDIA, quota is EFI_OUT_OF_RESOURCES, and a backend's
 * specific failure is preserved.
 */
efi_status efi_dxe_invoke(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	(void)domain;
	efi_dxe_state*state=data;
	const efi_dxe_service*service=efi_dxe_service_get(method);
	if(!service||!service->invoke)return EFI_UNSUPPORTED;
	return service->invoke(service,state,args);
}

efi_status efi_dxe_begin(efi_provider_call*call,efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	(void)domain;
	efi_dxe_state*state=data;
	const efi_dxe_service*service=efi_dxe_service_get(method);
	if(!service)return EFI_UNSUPPORTED;
	if(service->needs_core&&!state->core)return efi_dxe_core_begin(call,state,method,args);
	if(service->begin)return service->begin(call,service,state,args);
	if(service->invoke)return service->invoke(service,state,args);
	return EFI_UNSUPPORTED;
}
