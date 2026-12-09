/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_PROVIDER_CPU_ARCH_PRIVATE_H
#define KERNEL_UEFI_PROVIDER_CPU_ARCH_PRIVATE_H

#include"../provider-private.h"
#include<efi/protocols/cpu_arch.h>
#include<kernel/firmware/efi-memory-attribute.h>
#include<kernel/firmware/efi-protocol.h>

/* In EFI_CPU_ARCH_PROTOCOL order. */
typedef enum efi_cpu_arch_method{
	EFI_CPU_ARCH_FLUSH_DATA_CACHE,
	EFI_CPU_ARCH_ENABLE_INTERRUPT,
	EFI_CPU_ARCH_DISABLE_INTERRUPT,
	EFI_CPU_ARCH_GET_INTERRUPT_STATE,
	EFI_CPU_ARCH_INIT,
	EFI_CPU_ARCH_REGISTER_INTERRUPT_HANDLER,
	EFI_CPU_ARCH_GET_TIMER_VALUE,
	EFI_CPU_ARCH_SET_MEMORY_ATTRIBUTES,
	EFI_CPU_ARCH_METHOD_COUNT,
}efi_cpu_arch_method;

typedef struct efi_cpu_arch_state{
	uintn_t backing;
	uintn_t stubs;
	uintn_t handle;
}efi_cpu_arch_state;

#endif
