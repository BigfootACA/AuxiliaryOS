/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_STORAGE_USERDATA_KEY_PRIVATE_H
#define KERNEL_STORAGE_USERDATA_KEY_PRIVATE_H

#include<kernel/fs/fscrypt.h>
#include<kernel/storage/userdata-key.h>

typedef struct userdata_keys_f2fs_ops{
	int(*add)(struct optical_super*super,const void*raw,size_t size,
		const uint8_t expected[FSCRYPT_KEY_IDENTIFIER_SIZE],
		uint8_t identifier[FSCRYPT_KEY_IDENTIFIER_SIZE]);
	int(*remove)(struct optical_super*super,
		const uint8_t identifier[FSCRYPT_KEY_IDENTIFIER_SIZE]);
}userdata_keys_f2fs_ops;

extern int userdata_keys_provision_super_with_ops(struct optical_super*super,
	const userdata_keys_f2fs_ops*ops);

#endif
