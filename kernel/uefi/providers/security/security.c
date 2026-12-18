/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../provider-private.h"
#include<kernel/firmware/efi-protocol.h>
#include<kernel/firmware/efi-variable.h>
#include<efi/protocols/security_arch.h>
#include<efi/pi_firmware.h>

extern const efi_guid gEfiGlobalVariableGuid;
extern const efi_guid gEfiImageSecurityDatabaseGuid;

static bool secure_boot_enabled(efi_domain*domain){
	static const char16 name[]=L"SecureBoot";
	uint8_t value=0;
	uintn_t size=sizeof(value);
	efi_status status=efi_variable_get(domain,name,&gEfiGlobalVariableGuid,NULL,&size,&value);
	if(status==EFI_NOT_FOUND)return false;
	if(status!=EFI_SUCCESS||size!=sizeof(value))return true;
	return value!=0;
}

static bool image_security_database_present(efi_domain*domain){
	static const char16 name[]=L"db";
	uintn_t size=0;
	efi_status status=efi_variable_get(domain,name,&gEfiImageSecurityDatabaseGuid,NULL,&size,NULL);
	if(status==EFI_NOT_FOUND)return false;
	if(status==EFI_BUFFER_TOO_SMALL)return size!=0;
	if(status==EFI_SUCCESS)return size!=0;
	return true;
}

efi_status efi_security_image_policy(efi_domain*domain){
	/* This runtime has no signature verifier or platform-owned firmware volume. */
	if(secure_boot_enabled(domain)||image_security_database_present(domain))
		return EFI_SECURITY_VIOLATION;
	return EFI_SUCCESS;
}

typedef struct efi_security_state{
	uintn_t backing;
	uintn_t stubs;
	uintn_t handle;
}efi_security_state;

typedef enum efi_security_method{
	EFI_SECURITY_AUTHENTICATE,
	EFI_SECURITY_METHOD_COUNT,
}efi_security_method;

efi_status efi_security_authentication_status(uint32_t authentication){
	uint32_t status=authentication&EFI_AUTH_STATUS_ALL;
	status|=(authentication&EFI_AUTH_STATUS_LOCAL_MASK)>>EFI_AUTH_STATUS_LOCAL_SHIFT;
	if((status&EFI_AUTH_STATUS_NOT_TESTED)||
		((status&EFI_AUTH_STATUS_TEST_FAILED)&&!(status&EFI_AUTH_STATUS_PLATFORM_OVERRIDE)))
		return EFI_SECURITY_VIOLATION;
	return EFI_SUCCESS;
}

static void destroy(efi_domain*domain,void*data){
	efi_security_state*state=data;
	if(state->handle)efi_protocol_remove_handle(domain,state->handle);
	if(state->backing)(void)efi_domain_free_owned(domain,state->backing,1);
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state);
}

static int create(efi_domain*domain,void**data){
	efi_security_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	efi_status status=efi_provider_stubs_create(domain,EFI_PROVIDER_SECURITY,EFI_SECURITY_METHOD_COUNT,&state->stubs);
	if(status==EFI_SUCCESS)status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&state->backing);
	if(status!=EFI_SUCCESS)goto fail;
	efi_security_arch_protocol protocol={.file_authentication_state=(efi_security_file_authentication)state->stubs};
	if(mm_copy_to_user(domain->mm,state->backing,&protocol,sizeof(protocol))){
		status=EFI_INVALID_PARAMETER;
		goto fail;
	}
	state->handle=state->backing;
	efi_protocol_binding binding={gEfiSecurityArchProtocolGuid,state->backing};
	status=efi_protocol_install_many(domain,&state->handle,&binding,1,false,false,NULL,NULL);
	if(status!=EFI_SUCCESS)goto fail;
	*data=state;
	return 0;
fail:
	destroy(domain,state);
	return status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
}

static unsigned argument_count(unsigned method){
	return method==EFI_SECURITY_AUTHENTICATE?3:0;
}

static efi_status invoke(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	efi_security_state*state=data;
	if(method!=EFI_SECURITY_AUTHENTICATE)return EFI_UNSUPPORTED;
	if(args[0]!=state->backing||args[1]>UINT32_MAX||args[2]>UINTN_MAX)return EFI_INVALID_PARAMETER;
	if(args[2]){
		void*path=NULL;
		size_t size=0;
		efi_status status=efi_protocol_read_path(domain,args[2],&path,&size);
		free(path);
		if(status!=EFI_SUCCESS)return status;
	}
	efi_status status=efi_security_image_policy(domain);
	return status==EFI_SUCCESS?efi_security_authentication_status(args[1]):status;
}

static const efi_provider_ops security_provider={
	.vm_safe=true,
	.type=EFI_PROVIDER_SECURITY,
	.create=create,
	.destroy=destroy,
	.argument_count=argument_count,
	.invoke=invoke,
};

REGISTER_EFI_PROVIDER(security_provider);
