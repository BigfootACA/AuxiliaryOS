/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_KEXEC_LINUX_PRIVATE_H
#define KERNEL_KEXEC_LINUX_PRIVATE_H

#include<kernel/core/kexec-linux.h>
#include<kernel/core/kexec.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/core/kernel.h>
#include<kernel/task/sync.h>
#include<linux/kexec.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<limits.h>
#include<reference/arm64-image.h>
#include<kernel/security/security.h>
#include<kernel/security/read-file.h>

#define KEXEC_LINUX_FILE_FLAGS (KEXEC_FILE_UNLOAD|KEXEC_FILE_ON_CRASH|KEXEC_FILE_NO_INITRAMFS|KEXEC_FILE_DEBUG|KEXEC_FILE_NO_CMA|KEXEC_FILE_FORCE_DTB)

struct kexec_linux_machine;
typedef struct kexec_linux_image{
	kexec_plan*plan;
	struct kexec_linux_machine*machine;
	/* What an execution was doing last, to name when it fails. */
	const char*step;
	uint64_t generation;
	uint64_t reservation_generation;
	uint64_t physical_reservation_generation;
	uintn_t flags;
	uint64_t entry;
	bool reservation_tracked;
	bool physical_reservation_tracked;
}kexec_linux_image;

typedef struct kexec_linux_layout{
	uint64_t kernel;
	uint64_t initrd;
	uint64_t dtb;
	size_t kernel_size;
	size_t initrd_size;
	size_t dtb_size;
}kexec_linux_layout;

typedef struct kexec_linux_input{
	file*fo;
	file_read_guard*guard;
	void*data;
	size_t size;
}kexec_linux_input;

extern const kexec_backend_ops kexec_linux_backend;
extern void kexec_linux_image_destroy(kexec_linux_image*image);
extern int kexec_linux_build_segments(mm_struct*mm,uintn_t entry,size_t count,uintn_t segments,kexec_linux_image**out);
extern int kexec_linux_build_file(
	mm_struct*mm,int kernel_fd,int initrd_fd,size_t commandline_length,uintn_t commandline,uintn_t flags,kexec_linux_image**out
);
extern int kexec_linux_input_open(int descriptor,unsigned id,kexec_linux_input*out);
extern void kexec_linux_input_close(kexec_linux_input*input);
extern int kexec_linux_input_read(void*input,size_t offset,void*buffer,size_t length);
extern int kexec_linux_find_layout(const arm64_image_header*header,size_t initrd,size_t dtb,kexec_linux_layout*out);

#if defined(__aarch64__)
/* Install an image-shaped state without executing or reserving memory. */
extern void kexec_linux_test_install(uint64_t generation,uintn_t flags,uint64_t entry);
extern void kexec_linux_test_clear(void);
#endif

#endif
