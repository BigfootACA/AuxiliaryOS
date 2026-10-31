/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOLS_MP_SERVICES_H
#define EFI_PROTOCOLS_MP_SERVICES_H

#include<efi/efi_types.h>

#define EFI_MP_SERVICES_PROTOCOL_GUID \
	{0x3fdda605,0xa76e,0x4f46,{0xad,0x29,0x12,0xf4,0x53,0x1b,0x3d,0x08}}

#define CPU_V2_EXTENDED_TOPOLOGY BIT(24)
#define END_OF_CPU_LIST 0xffffffffU

#define PROCESSOR_AS_BSP_BIT BIT(0)
#define PROCESSOR_ENABLED_BIT BIT(1)
#define PROCESSOR_HEALTH_STATUS_BIT BIT(2)

typedef struct efi_cpu_physical_location{
	uint32_t package;
	uint32_t core;
	uint32_t thread;
}efi_cpu_physical_location;

typedef struct efi_cpu_physical_location2{
	uint32_t package;
	uint32_t module;
	uint32_t tile;
	uint32_t die;
	uint32_t core;
	uint32_t thread;
}efi_cpu_physical_location2;

typedef union efi_extended_processor_information{
	efi_cpu_physical_location2 location2;
	uint32_t data[6];
}efi_extended_processor_information;

typedef struct efi_processor_information{
	uint64_t processor_id;
	uint32_t status_flag;
	efi_cpu_physical_location location;
	efi_extended_processor_information extended_information;
}efi_processor_information;

typedef struct efi_mp_services_protocol efi_mp_services_protocol;
typedef void(efiapi*efi_ap_procedure)(void*argument);

typedef efi_status(efiapi*efi_mp_get_number_of_processors)(
	efi_mp_services_protocol*protocol,uintn_t*processors,uintn_t*enabled
);
typedef efi_status(efiapi*efi_mp_get_processor_info)(
	efi_mp_services_protocol*protocol,uintn_t processor,efi_processor_information*information
);
typedef efi_status(efiapi*efi_mp_startup_all_aps)(
	efi_mp_services_protocol*protocol,efi_ap_procedure procedure,uint8_t single_thread,
	efi_event wait_event,uintn_t timeout_us,void*argument,uintn_t**failed
);
typedef efi_status(efiapi*efi_mp_startup_this_ap)(
	efi_mp_services_protocol*protocol,efi_ap_procedure procedure,uintn_t processor,
	efi_event wait_event,uintn_t timeout_us,void*argument,uint8_t*finished
);
typedef efi_status(efiapi*efi_mp_switch_bsp)(
	efi_mp_services_protocol*protocol,uintn_t processor,uint8_t enable_old_bsp
);
typedef efi_status(efiapi*efi_mp_enable_disable_ap)(
	efi_mp_services_protocol*protocol,uintn_t processor,uint8_t enable,uint32_t*health
);
typedef efi_status(efiapi*efi_mp_who_am_i)(efi_mp_services_protocol*protocol,uintn_t*processor);

struct efi_mp_services_protocol{
	efi_mp_get_number_of_processors get_number_of_processors;
	efi_mp_get_processor_info get_processor_info;
	efi_mp_startup_all_aps startup_all_aps;
	efi_mp_startup_this_ap startup_this_ap;
	efi_mp_switch_bsp switch_bsp;
	efi_mp_enable_disable_ap enable_disable_ap;
	efi_mp_who_am_i who_am_i;
};

extern const efi_guid gEfiMpServiceProtocolGuid;

#endif
