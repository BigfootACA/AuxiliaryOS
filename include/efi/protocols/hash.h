#ifndef EFI_PROTOCOL_HASH_H
#define EFI_PROTOCOL_HASH_H

#include<efi/protocols/hash2.h>

#define EFI_HASH_SERVICE_BINDING_PROTOCOL_GUID {0x42881c98,0xa4f3,0x44b0,{0xa3,0x9d,0xdf,0xa1,0x86,0x67,0xd8,0xcd}}
#define EFI_HASH_PROTOCOL_GUID {0xc5184932,0xdba5,0x46db,{0xa5,0xba,0xcc,0x0b,0xda,0x9c,0x14,0x35}}

typedef union efi_hash_output{
	uint8_t*md5;
	uint8_t*sha1;
	uint8_t*sha224;
	uint8_t*sha256;
	uint8_t*sha384;
	uint8_t*sha512;
}efi_hash_output;

typedef struct efi_hash_protocol efi_hash_protocol;
typedef efi_status(efiapi*efi_hash_get_size)(const efi_hash_protocol*,const efi_guid*,uintn_t*);
typedef efi_status(efiapi*efi_hash_hash)(const efi_hash_protocol*,const efi_guid*,bool,const uint8_t*,uint64_t,efi_hash_output*);

struct efi_hash_protocol{
	efi_hash_get_size get_hash_size;
	efi_hash_hash hash;
};

extern const efi_guid gEfiHashServiceBindingProtocolGuid;
extern const efi_guid gEfiHashProtocolGuid;

#endif
