/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_LOG_PERSIST_PRIVATE_H
#define _KERNEL_LOG_PERSIST_PRIVATE_H

#include<kernel/ipc/ipcbus.h>

enum klog_persist_property{
	KLOG_PROP_ENABLED,
	KLOG_PROP_FILENAME,
	KLOG_PROP_WRITTEN,
	KLOG_PROP_DROPPED,
	KLOG_PROP_LAST_ERROR,
	KLOG_PROP_QUOTA,
	KLOG_PROP_KEEP,
	KLOG_PROP_DIRECTORY,
};

extern int klog_persist_property_read(ipcbus_writer*w,unsigned id);
extern int klog_persist_detach_sync(void);
extern int klog_persist_resume(void);

#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
#include<kernel/fs/filesystem.h>

typedef struct klog_test_status{
	bool active,unavailable,bound;
	uint64_t dropped;
	int error;
	char filename[FILE_PATH_MAX];
}klog_test_status;

extern size_t klog_persist_test_partitions(uint64_t*id);
extern void klog_persist_test_status(klog_test_status*out);
extern void klog_persist_test_probe(void);
extern void klog_persist_test_flush(void);
extern void klog_persist_test_cancel_periodic(void);
extern void klog_persist_test_panic_worker(void);
extern void klog_persist_test_worker_hook(void(*hook)(void*),void*data);
extern bool klog_persist_test_stopping(void);
extern bool klog_persist_test_probe_pending(void);
extern void klog_persist_test_suspend(void);
extern void klog_persist_test_resume(void);
#endif

#endif
