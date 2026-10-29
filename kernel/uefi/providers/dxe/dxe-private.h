/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_PROVIDER_DXE_PRIVATE_H
#define KERNEL_UEFI_PROVIDER_DXE_PRIVATE_H

#include"../provider-private.h"
#include"../../execution/execution-private.h"
#include"../../dxe/firmware-private.h"
#include"../../dxe/gcd-private.h"
#include<kernel/firmware/efi-volume.h>
#include<kernel/firmware/efi-memory-attribute.h>
#include<efi/dxe_services.h>
#include<efi/protocols/firmware_volume2.h>

#define EFI_DXE_SLOT(field) ((offsetof(efi_dxe_services,field)-sizeof(efi_table_header))/sizeof(uintn_t))
typedef enum efi_dxe_method{
	EFI_DXE_ADD_MEMORY=EFI_DXE_SLOT(add_mem_space),
	EFI_DXE_ALLOCATE_MEMORY=EFI_DXE_SLOT(alloc_mem_space),
	EFI_DXE_FREE_MEMORY=EFI_DXE_SLOT(free_mem_space),
	EFI_DXE_REMOVE_MEMORY=EFI_DXE_SLOT(remove_mem_space),
	EFI_DXE_GET_MEMORY_DESCRIPTOR=EFI_DXE_SLOT(get_mem_space_desc),
	EFI_DXE_SET_MEMORY_ATTRIBUTES=EFI_DXE_SLOT(set_mem_space_attrs),
	EFI_DXE_GET_MEMORY_MAP=EFI_DXE_SLOT(get_mem_space_map),
	EFI_DXE_ADD_IO=EFI_DXE_SLOT(add_io_space),
	EFI_DXE_ALLOCATE_IO=EFI_DXE_SLOT(alloc_io_space),
	EFI_DXE_FREE_IO=EFI_DXE_SLOT(free_io_space),
	EFI_DXE_REMOVE_IO=EFI_DXE_SLOT(remove_io_space),
	EFI_DXE_GET_IO_DESCRIPTOR=EFI_DXE_SLOT(get_io_space_desc),
	EFI_DXE_GET_IO_MAP=EFI_DXE_SLOT(get_io_space_map),
	EFI_DXE_DISPATCH=EFI_DXE_SLOT(dispatch),
	EFI_DXE_SCHEDULE=EFI_DXE_SLOT(schedule),
	EFI_DXE_TRUST=EFI_DXE_SLOT(trust),
	EFI_DXE_PROCESS_FV=EFI_DXE_SLOT(proc_fv),
	EFI_DXE_SET_MEMORY_CAPABILITIES=EFI_DXE_SLOT(set_mem_space_caps),
	EFI_DXE_METHOD_COUNT=(sizeof(efi_dxe_services)-sizeof(efi_table_header))/sizeof(uintn_t),
}efi_dxe_method;
#undef EFI_DXE_SLOT

#define EFI_DXE_DRIVER_LIMIT 512U
#define EFI_DXE_VOLUME_LIMIT 64U
#define EFI_DXE_KEY_LIMIT 1024U
#define EFI_DXE_SCAN_LIMIT 4096U

typedef enum efi_dxe_driver_state{
	EFI_DXE_DISCOVERED,
	EFI_DXE_WAITING,
	EFI_DXE_QUEUED,
	EFI_DXE_UNTRUSTED,
	EFI_DXE_STARTED,
	EFI_DXE_UNLOADED,
	EFI_DXE_FAILED,
}efi_dxe_driver_state;

typedef struct efi_dxe_state efi_dxe_state;
typedef struct efi_dxe_service efi_dxe_service;

struct efi_dxe_service{
	unsigned method;
	unsigned arguments;
	bool needs_core;
	efi_status(*invoke)(const efi_dxe_service*service,efi_dxe_state*state,const uint64_t*args);
	efi_status(*begin)(
		efi_provider_call*call,const efi_dxe_service*service,efi_dxe_state*state,const uint64_t*args
	);
};

#define REGISTER_EFI_DXE_SERVICE(_name,_method,_arguments,_needs_core,_invoke,_begin)\
	static const efi_dxe_service _efi_dxe_service_##_name={\
		.method=EFI_DXE_##_method,\
		.arguments=_arguments,\
		.needs_core=_needs_core,\
		.invoke=_invoke,\
		.begin=_begin,\
	};\
	INITDATA(efi_dxe_service_##_name,INITDATA_EFI_DXE_SERVICE,&_efi_dxe_service_##_name)

typedef struct efi_dxe_driver{
	list node;
	struct efi_dxe_driver*queued;
	uintn_t volume;
	uintn_t image_handle;
	efi_protocol_view source;
	efi_guid name;
	uint8_t file_type;
	efi_dxe_dependency dependency;
	bool no_dependency;
	bool requested;
	bool trusted;
	bool visiting;
	bool ordered;
	bool ready;
	unsigned priority;
	uint32_t authentication;
	efi_dxe_driver_state state;
	efi_image_record*image;
	efi_status result;
}efi_dxe_driver;

struct efi_dxe_state{
	efi_domain*domain;
	uintn_t backing;
	uintn_t stubs;
	efi_image_record*core;
	bool initializing;
	bool dispatching;
	bool maps_ready;
	bool scan_complete;
	uint64_t scan_sequence;
	efi_gcd_map memory;
	efi_gcd_map io;
	list*drivers;
	size_t driver_count;
	efi_dxe_driver*queue;
};

extern efi_status efi_dxe_invoke(efi_domain*domain,void*data,unsigned method,const uint64_t*args);
extern efi_status efi_dxe_begin(efi_provider_call*call,efi_domain*domain,void*data,unsigned method,const uint64_t*args);
extern efi_status efi_dxe_core_begin(efi_provider_call*call,efi_dxe_state*state,unsigned method,const uint64_t*args);
extern efi_status efi_dxe_dispatch_begin(efi_provider_call*call,efi_dxe_state*state);
extern efi_status efi_dxe_gcd(efi_dxe_state*state,efi_dxe_method method,const uint64_t*args);
extern void efi_dxe_dispatch_clear(efi_dxe_state*state);
extern void efi_dxe_image_remove(efi_dxe_state*state,efi_image_record*image);
extern efi_status efi_dxe_request(efi_dxe_state*state,efi_dxe_method method,const uint64_t*args);
extern unsigned efi_dxe_argument_count(unsigned method);
extern efi_status efi_dxe_queue_ready(efi_dxe_state*state);
extern bool efi_dxe_volume_unchanged(efi_dxe_state*state,const efi_protocol_view*view);
extern const efi_dxe_service*efi_dxe_service_get(unsigned method);
extern size_t efi_dxe_service_count(void);

#endif
