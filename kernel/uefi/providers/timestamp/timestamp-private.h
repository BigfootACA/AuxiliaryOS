#ifndef KERNEL_UEFI_TIMESTAMP_PRIVATE_H
#define KERNEL_UEFI_TIMESTAMP_PRIVATE_H

#include"../provider-private.h"

typedef enum efi_timestamp_method{
	EFI_TIMESTAMP_GET,
	EFI_TIMESTAMP_GET_PROPERTIES,
	EFI_TIMESTAMP_METHOD_COUNT,
}efi_timestamp_method;

#endif
