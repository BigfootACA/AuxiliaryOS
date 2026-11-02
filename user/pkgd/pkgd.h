/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_PKGD_H
#define AUXILIARYOS_PKGD_H
#include<pkgd/manifest.h>
#include<stdint.h>
#include<stdbool.h>
#include<sys/types.h>

#define PKGD_PATH "/system/pkgd"
#define PKGD_STORE "/var/lib/auxiliaryos/packages"
#define PKGD_INDEX PKGD_STORE "/index.json"
#define PKGD_DATA "/var/lib/auxiliaryos/app-data"
#define PKGD_MAX 128
#define PKGD_APPS_PATH "/system/apps"
#define PKGD_ARCHIVE_MAX (32U*1024U*1024U)
#define PKGD_ENTRY_MAX (8U*1024U*1024U)
#define PKGD_EXPANDED_MAX (64U*1024U*1024U)
#define PKGD_ENTRY_COUNT_MAX 4096U
#define PKGD_MANIFEST_MAX (1024U*1024U)

#ifdef PKGD_TEST
enum pkgd_fault{
	PKGD_FAULT_STAGE_WRITE,
	PKGD_FAULT_STAGE_FSYNC,
	PKGD_FAULT_STAGE_RENAME,
	PKGD_FAULT_STAGE_MOUNT,
	PKGD_FAULT_INDEX_WRITE,
	PKGD_FAULT_INDEX_FSYNC_FILE,
	PKGD_FAULT_INDEX_RENAME,
	PKGD_FAULT_INDEX_FSYNC_DIR,
	PKGD_FAULT_OLD_RENAME,
	PKGD_FAULT_OLD_REMOVE,
	PKGD_FAULT_REMOVE_UNMOUNT,
	PKGD_FAULT_REMOVE_RENAME,
	PKGD_FAULT_REMOVE_TRASH,
	PKGD_FAULT_RECOVER_NEW_UNMOUNT,
	PKGD_FAULT_RECOVER_NEW_REMOVE,
	PKGD_FAULT_RECOVER_NEW_MOUNT,
	PKGD_FAULT_RECOVER_OLD_UNMOUNT,
	PKGD_FAULT_RECOVER_OLD_REMOVE,
	PKGD_FAULT_RECOVER_OLD_RENAME,
	PKGD_FAULT_RECOVER_OLD_MOUNT,
	PKGD_FAULT_RECOVER_STAGE_REMOVE,
	PKGD_FAULT_RECOVER_TRASH_REMOVE,
	PKGD_FAULT_RECOVER_INDEX,
	PKGD_FAULT_RECOVER_FINISH,
};

extern void pkgd_test_fault(unsigned mask);
extern const char*pkgd_test_stage(void);
extern int pkgd_test_install(int fd);
extern int pkgd_test_remove(const char*id);
extern int pkgd_test_entry(const char*id,int64_t*code,char hash[65]);
extern int pkgd_test_recover(void);
extern int pkgd_test_namespaces_settle(int bus);
extern int pkgd_test_namespaces_pending(void);
extern int pkgd_test_namespaces_error(void);
extern int pkgd_test_pending(void);
#endif

extern int pkgd_archive_validate(const void*data,size_t length,pkgd_manifest*manifest,char hash[65]);
extern int pkgd_read_archive(const char*path,pkgd_manifest*manifest,char hash[65]);
extern int pkgd_service(volatile int*stop);
#endif
