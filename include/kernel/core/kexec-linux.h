/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_CORE_KEXEC_LINUX_H
#define KERNEL_CORE_KEXEC_LINUX_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

struct mm_struct;

typedef struct kexec_linux_status{
	bool loaded;
	bool crash_loaded;
	uint64_t generation;
	const char*arch;
	bool entry_valid;
	uint64_t entry;
}kexec_linux_status;

typedef void(*kexec_linux_observer)(void*context);

/* Input buffers are snapshotted. A failed replacement keeps the old image.
 * Loading retains no task, fd, user address or device/scheduler reservation. */
extern int kexec_linux_load(struct mm_struct*mm,uintn_t entry,size_t count,uintn_t segments,uintn_t flags);
extern int kexec_linux_file_load(struct mm_struct*mm,int kernel_fd,int initrd_fd,size_t commandline_length,uintn_t commandline,uintn_t flags);
extern int kexec_linux_unload(void);
extern bool kexec_linux_loaded(void);
extern bool kexec_linux_crash_loaded(void);
/* A coherent image identity for queries and notifications. */
extern void kexec_linux_status_get(kexec_linux_status*status);
extern void kexec_linux_set_observer(kexec_linux_observer callback,void*context);
/* Uses the invoking task as the coordinator. Returns only on reversible error. */
extern int kexec_linux_execute(void);

#endif
