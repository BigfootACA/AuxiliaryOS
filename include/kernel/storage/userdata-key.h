/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_STORAGE_USERDATA_KEY_H
#define KERNEL_STORAGE_USERDATA_KEY_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/storage/block.h>

#define USERDATA_KEY_RAW_SIZE 64U
#define USERDATA_KEY_WRAPPED_SIZE 100U
#define USERDATA_KEY_DATA_UNIT_SIZE 4096U
#define USERDATA_KEY_DUN_BYTES 8U

typedef enum userdata_key_role{
	USERDATA_KEY_METADATA,
	USERDATA_KEY_SYSTEM_DE,
	USERDATA_KEY_USER_DE,
	USERDATA_KEY_USER_CE,
	USERDATA_KEY_ROLE_COUNT,
}userdata_key_role;

typedef enum userdata_key_form{
	USERDATA_KEY_RAW,
	USERDATA_KEY_WRAPPED,
}userdata_key_form;

typedef struct userdata_key_material{
	userdata_key_form form;
	size_t size;
	uint8_t bytes[USERDATA_KEY_WRAPPED_SIZE];
}userdata_key_material;

/* A provider acquires one existing container and never creates or upgrades a key. */
typedef struct userdata_key_ops{
	int(*acquire)(void*data,userdata_key_role role,userdata_key_form form,
		userdata_key_material*material);
	void(*release)(void*data,userdata_key_role role);
}userdata_key_ops;

typedef struct userdata_key_source{
	const userdata_key_ops*ops;
	void*data;
	userdata_key_material material[USERDATA_KEY_ROLE_COUNT];
	uint8_t loaded;
	bool wrapped_used;
	bool poisoned;
}userdata_key_source;

struct optical_super;
struct file;

typedef struct userdata_keys_volume_id{
	char label[FILE_NAME_MAX];
	char backing[FILE_NAME_MAX];
	sector_t backing_start,start,offset;
	uint64_t iv_offset,dun_start;
	uint32_t sector_size;
	uint8_t unique_guid[16];
	bool gpt,wrapped_key,skip;
}userdata_keys_volume_id;

typedef struct userdata_key_ice{
	blk_crypto_profile*profile;
	blk_crypto_key key;
	blk_crypto_keyslot*slot;
	bool valid;
	bool retained;
}userdata_key_ice;

extern const char*userdata_key_role_name(userdata_key_role role);
extern int userdata_key_source_init(userdata_key_source*source,
	const userdata_key_ops*ops,void*data);
/* Initialize before the first attach or detach. */
extern void userdata_key_ice_init(userdata_key_ice*ice);
/* Acquire copies one material into the source. Failures poison it permanently. */
extern int userdata_key_source_acquire(userdata_key_source*source,userdata_key_role role,
	userdata_key_form form,const userdata_key_material**material);
/* Raw material only; a wrapped key has no software fallback. */
extern int userdata_key_software_key(userdata_key_source*source,userdata_key_role role,
	const uint8_t**key,size_t*size);
/* Program a wrapped key into an existing blk-crypto profile. */
extern int userdata_key_ice_attach(userdata_key_source*source,userdata_key_role role,
	blk_crypto_profile*profile,userdata_key_ice*ice);
/* Drop the slot first, then evict. An eviction failure retains the key. */
extern int userdata_key_ice_detach(userdata_key_source*source,userdata_key_ice*ice);
/* Drop one role and wipe its material; the boot conversion stays consumed. */
extern void userdata_key_source_forget_role(userdata_key_source*source,
	userdata_key_role role);
/* Release provider state and wipe loaded material; the boot conversion stays used. */
extern void userdata_key_source_forget(userdata_key_source*source);
extern void userdata_key_source_destroy(userdata_key_source*source);

/* Bind one source to the verified P3 default-key backing identity. */
extern int userdata_keys_bind_volume(struct optical_super*super,
	const userdata_keys_volume_id*identity,userdata_key_source*source);
extern void userdata_keys_unbind_volume(struct optical_super*super);
extern int userdata_keys_check_root(struct file*root,userdata_key_source*source);
/* Add raw DE and CE master keys to this already-mounted F2FS superblock. */
extern int userdata_keys_provision_super(struct optical_super*super);

#endif
