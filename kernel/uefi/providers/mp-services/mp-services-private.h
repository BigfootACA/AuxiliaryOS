/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_MP_SERVICES_PRIVATE_H
#define KERNEL_UEFI_MP_SERVICES_PRIVATE_H

#include<efi/protocols/mp_services.h>

typedef enum efi_mp_method{
	EFI_MP_GET_NUMBER_OF_PROCESSORS,
	EFI_MP_GET_PROCESSOR_INFO,
	EFI_MP_STARTUP_ALL_APS,
	EFI_MP_STARTUP_THIS_AP,
	EFI_MP_SWITCH_BSP,
	EFI_MP_ENABLE_DISABLE_AP,
	EFI_MP_WHO_AM_I,
	EFI_MP_METHOD_COUNT,
}efi_mp_method;

static_assert(sizeof(efi_processor_information)==48,"EFI_PROCESSOR_INFORMATION size");

#endif
