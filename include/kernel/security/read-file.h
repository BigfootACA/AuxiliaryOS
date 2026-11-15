/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_SECURITY_READ_FILE_H
#define _KERNEL_SECURITY_READ_FILE_H
#include <stddef.h>

/* Values follow Linux kernel_read_file_id. */
enum kernel_read_file_id{
	READING_UNKNOWN,READING_FIRMWARE,READING_MODULE,READING_KEXEC_IMAGE,
	READING_KEXEC_INITRAMFS,READING_POLICY,READING_X509_CERTIFICATE,
	READING_MODULE_COMPRESSED,READING_MAX_ID
};

enum lockdown_reason{
	LOCKDOWN_NONE,LOCKDOWN_MODULE_SIGNATURE,LOCKDOWN_DEV_MEM,
	LOCKDOWN_EFI_TEST,LOCKDOWN_KEXEC,LOCKDOWN_HIBERNATION,LOCKDOWN_PCI_ACCESS
};

struct file;
extern int security_read_file_all(struct file *file,unsigned id,void **data,size_t *size);

#endif
