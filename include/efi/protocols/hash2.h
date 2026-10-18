/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_HASH2_H
#define EFI_PROTOCOL_HASH2_H

#include<efi/efi_types.h>
#include<efi/efi_status.h>
#include<efi/protocols/service_binding.h>

#define EFI_HASH2_SERVICE_BINDING_PROTOCOL_GUID {0xda836f8d,0x217f,0x4ca0,{0x99,0xc2,0x1c,0xa4,0xe1,0x60,0x77,0xea}}
#define EFI_HASH2_PROTOCOL_GUID {0x55b1d734,0xc5e1,0x49db,{0x96,0x47,0xb1,0x6a,0xfb,0xe,0x30,0x5b}}
#define EFI_HASH_ALGORITHM_MD5_GUID {0x0af7c79c,0x65b5,0x4319,{0xb0,0xae,0x44,0xec,0x48,0x4e,0x4a,0xd7}}
#define EFI_HASH_ALGORITHM_SHA1_GUID {0x2ae9d80f,0x3fb2,0x4095,{0xb7,0xb1,0xe9,0x31,0x57,0xb9,0x46,0xb6}}
#define EFI_HASH_ALGORITHM_SHA224_GUID {0x8df01a06,0x9bd5,0x4bf7,{0xb0,0x21,0xdb,0x4f,0xd9,0xcc,0xf4,0x5b}}
#define EFI_HASH_ALGORITHM_SHA256_GUID {0x51aa59de,0xfdf2,0x4ea3,{0xbc,0x63,0x87,0x5f,0xb7,0x84,0x2e,0xe9}}
#define EFI_HASH_ALGORITHM_SHA384_GUID {0xefa96432,0xde33,0x4dd2,{0xae,0xe6,0x32,0x8c,0x33,0xdf,0x77,0x7a}}
#define EFI_HASH_ALGORITHM_SHA512_GUID {0xcaa4381e,0x750c,0x4770,{0xb8,0x70,0x7a,0x23,0xb4,0xe4,0x21,0x30}}

typedef union efi_hash2_output{
	uint8_t md5[16];
	uint8_t sha1[20];
	uint8_t sha224[28];
	uint8_t sha256[32];
	uint8_t sha384[48];
	uint8_t sha512[64];
}efi_hash2_output;

typedef struct efi_hash2_protocol efi_hash2_protocol;
typedef efi_status(efiapi*efi_hash2_get_size)(const efi_hash2_protocol*protocol,const efi_guid*algorithm,uintn_t*size);
typedef efi_status(efiapi*efi_hash2_hash)(
	const efi_hash2_protocol*protocol,const efi_guid*algorithm,const uint8_t*data,uintn_t size,efi_hash2_output*hash
);
typedef efi_status(efiapi*efi_hash2_init)(const efi_hash2_protocol*protocol,const efi_guid*algorithm);
typedef efi_status(efiapi*efi_hash2_update)(const efi_hash2_protocol*protocol,const uint8_t*data,uintn_t size);
typedef efi_status(efiapi*efi_hash2_final)(const efi_hash2_protocol*protocol,efi_hash2_output*hash);

struct efi_hash2_protocol{
	efi_hash2_get_size get_hash_size;
	efi_hash2_hash hash;
	efi_hash2_init hash_init;
	efi_hash2_update hash_update;
	efi_hash2_final hash_final;
};

extern const efi_guid gEfiHash2ServiceBindingProtocolGuid;
extern const efi_guid gEfiHash2ProtocolGuid;
extern const efi_guid gEfiHashAlgorithmMD5Guid;
extern const efi_guid gEfiHashAlgorithmSha1Guid;
extern const efi_guid gEfiHashAlgorithmSha224Guid;
extern const efi_guid gEfiHashAlgorithmSha256Guid;
extern const efi_guid gEfiHashAlgorithmSha384Guid;
extern const efi_guid gEfiHashAlgorithmSha512Guid;

#endif
