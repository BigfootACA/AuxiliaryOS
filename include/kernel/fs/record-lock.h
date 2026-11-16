/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_FS_RECORD_LOCK_H
#define _KERNEL_FS_RECORD_LOCK_H

#include <stdint.h>
#include <stdbool.h>
#include <kernel/ns/pid-number.h>

struct file;
struct fd_snapshot;

#define RECORD_READ 0
#define RECORD_WRITE 1
#define RECORD_UNLOCK 2

enum record_lock_operation {
	RECORD_TEST,
	RECORD_SET,
	RECORD_WAIT,
	RECORD_CLOSE,
	RECORD_RELEASE,
};

typedef struct record_request {
	int type;
	int64_t start, end;
	int32_t pid;
	uint64_t query_namespace;
	struct {
		uint64_t instance;
		uint32_t pid;
	} pid_numbers[PID_NS_MAX];
	bool ofd;
} record_request;

extern int file_record_test(struct file *file, void *process, record_request *request);
extern int file_record_set(struct fd_snapshot *snapshot, record_request *request, bool wait);
extern void file_record_close(struct file *file, void *process);
extern void file_record_release(struct file *file);

#endif
