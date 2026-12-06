/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_STORAGE_USERDATA_KEY_PRIVATE_H
#define KERNEL_STORAGE_USERDATA_KEY_PRIVATE_H

#include<kernel/fs/fscrypt.h>
#include<kernel/storage/device-mapper.h>
#include<kernel/storage/userdata-key.h>

/* Must match P3 dm_default_key_state; Provision rechecks live geometry. */
typedef struct userdata_keys_dm_state{
	char name[FILE_NAME_MAX],backing[FILE_NAME_MAX];
	sector_t start,length,offset,backing_start;
	dm_default_key_params params;
	bool detached;
	uint64_t handle;
}userdata_keys_dm_state;

typedef struct userdata_keys_f2fs_ops{
	int(*add)(struct optical_super*super,const void*raw,size_t size,
		const uint8_t expected[FSCRYPT_KEY_IDENTIFIER_SIZE],
		uint8_t identifier[FSCRYPT_KEY_IDENTIFIER_SIZE]);
	int(*remove)(struct optical_super*super,
		const uint8_t identifier[FSCRYPT_KEY_IDENTIFIER_SIZE]);
	size_t(*states)(userdata_keys_dm_state*states,size_t count);
	gendisk*(*get_backing)(const char*name);
	void(*put_backing)(gendisk*disk);
}userdata_keys_f2fs_ops;

extern int userdata_keys_provision_super_with_ops(struct optical_super*super,
	const userdata_keys_f2fs_ops*ops);

#endif
