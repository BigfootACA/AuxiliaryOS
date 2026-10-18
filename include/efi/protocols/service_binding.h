/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_SERVICE_BINDING_H
#define EFI_PROTOCOL_SERVICE_BINDING_H

#include<efi/efi_types.h>
#include<efi/efi_status.h>

typedef struct efi_service_binding_protocol efi_service_binding_protocol;
typedef efi_status(efiapi*efi_service_create_child)(efi_service_binding_protocol*protocol,efi_handle*child);
typedef efi_status(efiapi*efi_service_destroy_child)(efi_service_binding_protocol*protocol,efi_handle child);

struct efi_service_binding_protocol{
	efi_service_create_child create_child;
	efi_service_destroy_child destroy_child;
};

#endif
