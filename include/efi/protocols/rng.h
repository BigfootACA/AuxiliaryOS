/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_RNG_H
#define EFI_PROTOCOL_RNG_H

#include<efi/efi_types.h>
#include<efi/efi_status.h>

#define EFI_RNG_PROTOCOL_GUID {0x3152bca5,0xeade,0x433d,{0x86,0x2e,0xc0,0x1c,0xdc,0x29,0x1f,0x44}}
#define EFI_RNG_ALGORITHM_RAW {0xe43176d7,0xb6e8,0x4827,{0xb7,0x84,0x7f,0xfd,0xc4,0xb6,0x85,0x61}}

typedef efi_guid efi_rng_algorithm;
typedef struct efi_rng_protocol efi_rng_protocol;
typedef efi_status(efiapi*efi_rng_get_info)(efi_rng_protocol*protocol,uintn_t*size,efi_rng_algorithm*algorithms);
typedef efi_status(efiapi*efi_rng_get_rng)(efi_rng_protocol*protocol,efi_rng_algorithm*algorithm,uintn_t length,uint8_t*value);

struct efi_rng_protocol{
	efi_rng_get_info get_info;
	efi_rng_get_rng get_rng;
};

extern const efi_guid gEfiRngProtocolGuid;
extern const efi_guid gEfiRngAlgorithmRaw;

#endif
