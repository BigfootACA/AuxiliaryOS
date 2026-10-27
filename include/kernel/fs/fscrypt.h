/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_FS_FSCRYPT_H
#define _KERNEL_FS_FSCRYPT_H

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

/* Format only; modes, flags, reserved bits and key availability are not validated. */
/* Input and output must not overlap; errors leave both unchanged. */
/* The policy decoder takes the payload without an ioctl size envelope. */
extern int fscrypt_policy_decode(const void*data,size_t size,fscrypt_policy_info*policy);
extern int fscrypt_context_decode(const void*data,size_t size,fscrypt_context_info*context);

#endif
