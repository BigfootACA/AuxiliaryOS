/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_FS_FSCRYPT_H
#define _KERNEL_FS_FSCRYPT_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define FSCRYPT_CONTEXT_V1 1U
#define FSCRYPT_CONTEXT_V2 2U
#define FSCRYPT_POLICY_V1 0U
#define FSCRYPT_POLICY_V2 2U
#define FSCRYPT_CONTEXT_V1_SIZE 28U
#define FSCRYPT_CONTEXT_V2_SIZE 40U
#define FSCRYPT_POLICY_V1_SIZE 12U
#define FSCRYPT_POLICY_V2_SIZE 24U
#define FSCRYPT_KEY_DESCRIPTOR_SIZE 8U
#define FSCRYPT_KEY_IDENTIFIER_SIZE 16U
#define FSCRYPT_FILE_NONCE_SIZE 16U

#define FSCRYPT_MODE_AES_256_XTS 1U
#define FSCRYPT_MODE_AES_256_CTS 4U
#define FSCRYPT_MODE_AES_128_CBC 5U
#define FSCRYPT_MODE_AES_128_CTS 6U
#define FSCRYPT_MODE_SM4_XTS 7U
#define FSCRYPT_MODE_SM4_CTS 8U
#define FSCRYPT_MODE_ADIANTUM 9U
#define FSCRYPT_MODE_AES_256_HCTR2 10U

#define FSCRYPT_POLICY_FLAGS_PAD_MASK 0x03U
#define FSCRYPT_POLICY_FLAG_DIRECT_KEY 0x04U
#define FSCRYPT_POLICY_FLAG_IV_INO_LBLK_64 0x08U
#define FSCRYPT_POLICY_FLAG_IV_INO_LBLK_32 0x10U
#define FSCRYPT_MIN_DATA_UNIT_BITS 9U
#define FSCRYPT_IV_INO_MAX_DUN_BITS 32U

typedef struct fscrypt_policy_info{
	/* Policy v1 is zero even when the inode context version is one. */
	uint8_t version,contents_mode,filenames_mode,flags;
	uint8_t log2_data_unit_size,reserved[3];
	uint8_t key_reference[FSCRYPT_KEY_IDENTIFIER_SIZE];
	uint8_t key_reference_size;
}fscrypt_policy_info;

typedef struct fscrypt_context_info{
	fscrypt_policy_info policy;
	uint8_t nonce[FSCRYPT_FILE_NONCE_SIZE];
}fscrypt_context_info;

typedef struct fscrypt_policy_geometry{
	/* Maximum file data unit index bits for this policy's data units. */
	uint8_t block_bits,page_bits,file_dun_bits;
	bool stable_inodes,inodes_32bit,subblock_data_units,casefolded;
}fscrypt_policy_geometry;

/* Format only; modes, flags, reserved bits and key availability are not validated. */
/* Input and output must not overlap; errors leave both unchanged. */
/* The policy decoder takes the payload without an ioctl size envelope. */
/* Unknown versions return ENOTSUP; malformed sizes and arguments return EINVAL. */
extern int fscrypt_policy_decode(const void*data,size_t size,fscrypt_policy_info*policy);
extern int fscrypt_context_decode(const void*data,size_t size,fscrypt_context_info*context);
/* Unknown modes, flags and versions return ENOTSUP. Malformed v2 reserved
   bits and invalid policy or geometry fields return EINVAL. v1 has no
   data-unit-size or reserved wire fields, so those decoder fields are ignored. */
/* Policy fields and geometry only; key, cipher and decryption are separate.
   A future keyring or TEE path must zero key material with memzero_explicit()
   or kfree_sensitive() and must never log or return it. */
extern int fscrypt_policy_supported(const fscrypt_policy_info*policy,
	const fscrypt_policy_geometry*geometry);

#endif
