/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_CPU_ARCH_H
#define EFI_PROTOCOL_CPU_ARCH_H

#include<efi/efi_types.h>
#include<efi/efi_status.h>

#define EFI_CPU_ARCH_PROTOCOL_GUID {0x26baccb1,0x6f42,0x11d4,{0xbc,0xe7,0x00,0x80,0xc7,0x3c,0x88,0x81}}

typedef enum efi_cpu_flush_type{
	efi_cpu_flush_type_write_back,
	efi_cpu_flush_type_invalidate,
	efi_cpu_flush_type_write_back_invalidate,
	efi_cpu_max_flush_type,
}efi_cpu_flush_type;

typedef enum efi_cpu_init_type{
	efi_cpu_init_type_init,
	efi_cpu_max_init_type,
}efi_cpu_init_type;

typedef struct efi_cpu_arch_protocol efi_cpu_arch_protocol;
typedef efi_status(efiapi*efi_cpu_flush_data_cache)(
	efi_cpu_arch_protocol*protocol,uint64_t start,uint64_t length,efi_cpu_flush_type type
);
typedef efi_status(efiapi*efi_cpu_enable_interrupt)(efi_cpu_arch_protocol*protocol);
typedef efi_status(efiapi*efi_cpu_disable_interrupt)(efi_cpu_arch_protocol*protocol);
typedef efi_status(efiapi*efi_cpu_get_interrupt_state)(efi_cpu_arch_protocol*protocol,bool*state);
typedef efi_status(efiapi*efi_cpu_init_fn)(efi_cpu_arch_protocol*protocol,efi_cpu_init_type type);
typedef efi_status(efiapi*efi_cpu_register_interrupt_handler)(efi_cpu_arch_protocol*protocol,int64_t type,void*handler);
typedef efi_status(efiapi*efi_cpu_get_timer_value)(
	efi_cpu_arch_protocol*protocol,uint32_t index,uint64_t*value,uint64_t*period
);
typedef efi_status(efiapi*efi_cpu_set_memory_attributes)(
	efi_cpu_arch_protocol*protocol,uint64_t base,uint64_t length,uint64_t attributes
);

/* PI Volume 2, DXE Architectural Protocols: EFI_CPU_ARCH_PROTOCOL. */
struct efi_cpu_arch_protocol{
	efi_cpu_flush_data_cache flush_data_cache;
	efi_cpu_enable_interrupt enable_interrupt;
	efi_cpu_disable_interrupt disable_interrupt;
	efi_cpu_get_interrupt_state get_interrupt_state;
	efi_cpu_init_fn init;
	efi_cpu_register_interrupt_handler register_interrupt_handler;
	efi_cpu_get_timer_value get_timer_value;
	efi_cpu_set_memory_attributes set_memory_attributes;
	uint32_t number_of_timers;
	uint32_t dma_buffer_alignment;
};

static_assert(offsetof(efi_cpu_arch_protocol,set_memory_attributes)==7*sizeof(void*),"PI CPU SetMemoryAttributes ABI");
static_assert(offsetof(efi_cpu_arch_protocol,number_of_timers)==8*sizeof(void*),"PI CPU NumberOfTimers ABI");
extern const efi_guid gEfiCpuArchProtocolGuid;

#endif
