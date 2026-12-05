/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef DROPBOX_H
#define DROPBOX_H

#include<stddef.h>
#include<stdbool.h>
#include<stdint.h>

#ifdef CONFIG_SELFTEST
#define DROPBOX_DIRECTORY "/var/log/dropbox"
#define DROPBOX_TOMBSTONE_DIRECTORY "/var/log/tombstone"
#else
#define DROPBOX_DIRECTORY "/data/auxiliaryos/dropbox"
#define DROPBOX_TOMBSTONE_DIRECTORY "/data/auxiliaryos/tombstone"
#endif
#define DROPBOX_SERVICE_PATH "/system/dropbox"
#define DROPBOX_KERNEL_PATH "/kernel/dropbox"
#define DROPBOX_EVENT_CHANNEL "Events"
#define DROPBOX_READY_CHANNEL "Ready"
#define DROPBOX_STORAGE_METHOD "StorageReady"
#define DROPBOX_STORAGE_RELEASE_METHOD "StorageRelease"
#define DROPBOX_SUBMIT_CREDENTIAL "kernel"
#define DROPBOX_MAX_REPORTS 64
#define DROPBOX_NAME_MAX 256
#define DROPBOX_LINE_MAX 512
#define DROPBOX_PATH_MAX 4096

typedef enum dropbox_type{
	DROPBOX_TYPE_BUGREPORT,
	DROPBOX_TYPE_TOMBSTONE,
	DROPBOX_TYPE_ANR,
	DROPBOX_TYPE_COUNT
}dropbox_type;

typedef struct dropbox_record{
	uint64_t sequence;
	uint64_t size;
	uint32_t uid;
	dropbox_type type;
	bool kernel;
	char name[DROPBOX_NAME_MAX];
}dropbox_record;

int dropbox_submit_file(const char*type,const char*path);

#endif
