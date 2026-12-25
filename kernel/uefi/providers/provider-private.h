/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_PROVIDER_PRIVATE_H
#define KERNEL_UEFI_PROVIDER_PRIVATE_H

#include"../domain/domain-private.h"
#include<kernel/core/initdata.h>
#include<limits.h>

typedef enum efi_provider_type{
	EFI_PROVIDER_FILESYSTEM,
	EFI_PROVIDER_BLOCK,
	EFI_PROVIDER_CONSOLE,
	EFI_PROVIDER_INPUT,
	EFI_PROVIDER_DISPLAY,
	EFI_PROVIDER_HII_DATABASE,
	EFI_PROVIDER_FORM_BROWSER,
	EFI_PROVIDER_RNG,
	EFI_PROVIDER_HASH2,
	EFI_PROVIDER_MEMORY_ATTRIBUTE,
	EFI_PROVIDER_FIRMWARE_VOLUME,
	EFI_PROVIDER_DECOMPRESS,
	EFI_PROVIDER_DXE,
	EFI_PROVIDER_SECURITY,
	EFI_PROVIDER_METRONOME,
	EFI_PROVIDER_TIMER,
	EFI_PROVIDER_UNICODE_COLLATION,
	EFI_PROVIDER_MP_SERVICES,
	EFI_PROVIDER_WIFI,
	EFI_PROVIDER_NETWORK,
	EFI_PROVIDER_DEVICE_PATH_UTILITIES,
	EFI_PROVIDER_DEVICE_PATH_TO_TEXT,
	EFI_PROVIDER_DEVICE_PATH_FROM_TEXT,
	EFI_PROVIDER_CPU_ARCH,
	EFI_PROVIDER_TIMESTAMP,
	EFI_PROVIDER_HASH,
	EFI_PROVIDER_RESET_NOTIFICATION,
	EFI_PROVIDER_SMBIOS,
	EFI_PROVIDER_INITRD,
	EFI_PROVIDER_DT_FIXUP,
	EFI_PROVIDER_TCG2,
	EFI_PROVIDER_BLUETOOTH_HC,
	EFI_PROVIDER_BLUETOOTH_CONFIG,
	EFI_PROVIDER_BLUETOOTH_IO,
	EFI_PROVIDER_BLUETOOTH_ATTRIBUTE,
	EFI_PROVIDER_COUNT,
}efi_provider_type;

typedef uint64_t efi_provider_dependency;
#define EFI_PROVIDER_DEPEND_BLOCK (UINT64_C(1)<<EFI_PROVIDER_BLOCK)
#define EFI_PROVIDER_DEPEND_CONSOLE (UINT64_C(1)<<EFI_PROVIDER_CONSOLE)
#define EFI_PROVIDER_DEPEND_DECOMPRESS (UINT64_C(1)<<EFI_PROVIDER_DECOMPRESS)
#define EFI_PROVIDER_DEPEND_FIRMWARE_VOLUME (UINT64_C(1)<<EFI_PROVIDER_FIRMWARE_VOLUME)
#define EFI_PROVIDER_DEPEND_SECURITY (UINT64_C(1)<<EFI_PROVIDER_SECURITY)
#define EFI_PROVIDER_DEPEND_HII_DATABASE (UINT64_C(1)<<EFI_PROVIDER_HII_DATABASE)

_Static_assert(EFI_PROVIDER_COUNT<=64,"provider dependency mask is 64-bit");

typedef enum efi_provider_refresh_kind{
	EFI_PROVIDER_REFRESH_METADATA,
	EFI_PROVIDER_REFRESH_DISCOVER,
}efi_provider_refresh_kind;

typedef enum efi_provider_device_kind{
	EFI_PROVIDER_DEVICE_BLOCK,
}efi_provider_device_kind;

typedef enum efi_provider_argument_abi{
	EFI_PROVIDER_REGISTER_ARGUMENTS=8,
	EFI_PROVIDER_ARGUMENTS_MAX=16,
	EFI_PROVIDER_STACK_ALIGNMENT=16,
	/* Zero keeps its unsupported meaning; this sentinel accepts no inputs. */
	EFI_PROVIDER_NO_ARGUMENTS=UINT_MAX,
}efi_provider_argument_abi;

struct file;
struct efi_image_record;
struct efi_execution;
typedef struct efi_provider_call efi_provider_call;
struct efi_provider_handoff_ops;

typedef struct efi_provider_continuation_ops{
	efi_status(*resume)(efi_provider_call*call,void*state,void*data,efi_status status);
	/* Called exactly once, under the provider mutex, on completion or unwind. */
	void(*release)(efi_domain*domain,void*state,void*data);
}efi_provider_continuation_ops;

typedef struct efi_provider_ops{
	efi_provider_type type;
	bool vm_safe;
	efi_provider_dependency dependencies;
	int(*create)(efi_domain*domain,void**state);
	int(*refresh)(efi_domain*domain,void*state,efi_provider_refresh_kind kind);
	void(*destroy)(efi_domain*domain,void*state);
	void(*cancel)(efi_domain*domain,void*state);
	void(*quiesce)(efi_domain*domain,void*state);
	void(*image_remove)(efi_domain*domain,void*state,struct efi_image_record*image);
	int(*foreground)(efi_domain*domain,void*state);
	/* Fixed scalar ARM64 method arity, including This; zero means unsupported. */
	unsigned(*argument_count)(unsigned method);
	efi_status(*invoke)(efi_domain*domain,void*state,unsigned method,const uint64_t*args);
	efi_status(*invoke_result)(efi_domain*domain,void*state,unsigned method,const uint64_t*args,uintn_t*result);
	bool(*returns_value)(unsigned method);
	efi_status(*begin)(efi_provider_call*call,efi_domain*domain,void*state,unsigned method,const uint64_t*args);
	/* Pure methods bypass continuation allocation even when another method suspends. */
	bool(*needs_context)(unsigned method,const uint64_t*args);
	/* Opt-in control methods enforce their own prepared-state restrictions. */
	bool handoff_calls;
	/* Stateful providers that may invoke or wait on another processor. */
	bool concurrent_calls;
	efi_status(*image_source)(
		efi_domain*domain,void*state,const void*path,size_t size,bool read,void**data,size_t*length,uintn_t*device,size_t*matched
	);
	efi_status(*file_path)(efi_domain*domain,void*state,struct file*f,void**path,size_t*size,uintn_t*device,size_t*matched);
	efi_status(*device)(efi_domain*domain,void*state,efi_provider_device_kind kind,uint64_t id,uintn_t*handle,void**path,size_t*size);
	/* The registry ID of the disk behind a handle this provider published. */
	efi_status(*handle_disk)(efi_domain*domain,void*state,uintn_t handle,uint64_t*id);
	const struct efi_provider_handoff_ops*handoff;
}efi_provider_ops;

#define REGISTER_EFI_PROVIDER(_provider) INITDATA(efi_provider_##_provider,INITDATA_EFI_PROVIDER,&(_provider))
#define EFI_PROVIDER_STUB_SIZE 32U

extern int efi_providers_refresh(efi_domain*domain);
/* Worker-only refresh; background activity is drained instead of making domain destruction busy. */
extern int efi_providers_refresh_background(efi_domain*domain);
extern void efi_providers_clear(efi_domain*domain);
extern void efi_providers_cancel(efi_domain*domain);
extern void efi_providers_quiesce(efi_domain*domain);
extern void efi_providers_image_remove(efi_domain*domain,struct efi_image_record*image);
extern int efi_providers_foreground(efi_domain*domain);
extern efi_status efi_provider_invoke(efi_domain*domain,uint64_t type,uint64_t method,const uint64_t*args);
extern efi_status efi_provider_invoke_result(efi_domain*domain,uint64_t type,uint64_t method,const uint64_t*args,uintn_t*result);
extern efi_status efi_provider_capture_arguments(
	mm_struct*mm,unsigned count,const uint64_t*registers,uintn_t stack,uint64_t*arguments
);
extern efi_status efi_provider_invoke_guest(
	efi_domain*domain,uint64_t type,uint64_t method,const uint64_t*registers,uintn_t stack
);
extern bool efi_provider_service(struct efi_execution*image,task*owner,cpu_context*context);
extern efi_status efi_provider_call_bind(efi_provider_call*call,const efi_provider_continuation_ops*ops,void*data);
/* Complete one continuation before starting another under the same provider activity. */
extern efi_status efi_provider_call_unbind(efi_provider_call*call);
extern bool efi_provider_call_pending(const efi_provider_call*call);
extern task*efi_provider_call_owner(efi_provider_call*call);
extern efi_tpl efi_provider_call_tpl(const efi_provider_call*call);
extern struct efi_image_record*efi_provider_call_image_get(efi_provider_call*call,uintn_t function);
extern efi_status efi_provider_call_upcall(
	efi_provider_call*call,struct efi_image_record*record,uintn_t function,const uintn_t*args,unsigned count
);
extern efi_status efi_provider_stubs_create(efi_domain*domain,efi_provider_type type,unsigned methods,uintn_t*address);
extern bool efi_provider_test_fail_stubs;
extern void*efi_provider_state(efi_domain*domain,efi_provider_type type);
extern efi_status efi_provider_image_source(
	efi_domain*domain,const void*path,size_t size,bool read,void**data,size_t*length,uintn_t*device,size_t*matched
);
extern efi_status efi_provider_file_path(efi_domain*domain,struct file*f,void**path,size_t*size,uintn_t*device,size_t*matched);
extern bool efi_provider_user_range(mm_struct*mm,uintn_t address,size_t size,uint32_t permissions);
struct efi_execution;
extern int efi_console_bind_input(struct efi_execution*image);
extern void efi_console_unbind_input(struct efi_execution*image);
extern efi_status efi_provider_device(
	efi_domain*domain,efi_provider_device_kind kind,uint64_t id,uintn_t*handle,void**path,size_t*size
);
extern efi_status efi_provider_handle_disk(efi_domain*domain,uintn_t handle,uint64_t*id);
/* Apply the Security architectural protocol's file authentication policy. */
extern efi_status efi_security_image_policy(efi_domain*domain);
extern efi_status efi_security_authentication_status(uint32_t authentication);

#endif
