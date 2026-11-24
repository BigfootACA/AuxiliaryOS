/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _AUX_BACKUP_H
#define _AUX_BACKUP_H

#include<stddef.h>
#include<stdint.h>

#define AUX_BACKUP_MAGIC "AUXBACK1"
#define AUX_BACKUP_MAGIC_SIZE 8U
#define AUX_BACKUP_DIGEST_SIZE 32U
#define AUX_BACKUP_HEADER_SIZE (AUX_BACKUP_MAGIC_SIZE+sizeof(uint32_t))
#define AUX_BACKUP_ARCHIVE_MAX (48U*1024U)
#define AUX_BACKUP_APP_DATA_MAX (32U*1024U)
#define AUX_BACKUP_SETTINGS_MAX_ITEMS 128U
#define AUX_BACKUP_MIME_MAX 63U
#define AUX_BACKUP_APP_ID_MAX 95U
#define AUX_BACKUP_SIGNER_MAX 255U
#define AUX_BACKUP_OWNER_MAX UINT32_MAX
#define AUX_BACKUP_CODE_MAX INT32_MAX
#define AUX_BACKUP_BODY_DEPTH_MAX 4U

typedef enum aux_backup_kind{
	AUX_BACKUP_KIND_INVALID = 0,
	AUX_BACKUP_KIND_APP,
	AUX_BACKUP_KIND_MIME_DEFAULTS,
}aux_backup_kind;

typedef struct aux_backup_app{
	int64_t owner;
	const char*id;
	const char*signer;
	int64_t code;
	const char*package_hash;
	const uint8_t*data;
	size_t data_size;
}aux_backup_app;

typedef struct aux_backup_mime_entry{
	const char*mime;
	const char*app;
}aux_backup_mime_entry;

typedef struct aux_backup_settings{
	int64_t owner;
	aux_backup_mime_entry*entries;
	size_t count;
}aux_backup_settings;

typedef struct aux_backup{
	aux_backup_kind kind;
	union{
		aux_backup_app app;
		aux_backup_settings settings;
	}data;
}aux_backup;

/* The validators use an exact byte length and do not read past it. */
extern int aux_backup_mime_valid(const char*text,size_t length);
extern int aux_backup_app_id_valid(const char*text,size_t length);

/* Encode borrows value until it returns and allocates one archive for the caller. */
extern int aux_backup_encode(const aux_backup*value,void**archive,size_t*length);
extern int aux_backup_decode(const void*archive,size_t length,aux_backup*out);
extern void aux_backup_free(aux_backup*value);
extern void aux_backup_archive_free(void*archive,size_t length);

#endif
