/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_BOOT_LINUX_H
#define AUXILIARYOS_USER_BOOT_LINUX_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define LINUX_BOOT_PATH_MAX 512U
#define LINUX_BOOT_CMDLINE_MAX 1024U
#define LINUX_BOOT_ERROR_MAX 160U

/*
 * What a direct boot loads. The device tree is the running one: the kernel's
 * file loader takes it from the live tree and cannot replace it.
 */
typedef struct linux_boot_config{
	char kernel[LINUX_BOOT_PATH_MAX];
	char initrd[LINUX_BOOT_PATH_MAX];
	char commandline[LINUX_BOOT_CMDLINE_MAX];
	bool use_initrd;
}linux_boot_config;

/* The running tree is the only source of the device tree for this boot. */
#define LINUX_BOOT_DTB_REPLACEABLE false

extern void linux_boot_config_init(linux_boot_config*config);
extern int linux_boot_set_paths(
	linux_boot_config*config,const char*kernel,const char*initrd,
	char*error,size_t length
);
/* Empty paths are a null string and a boot must name a kernel. */
extern int linux_boot_validate(const linux_boot_config*config,char*error,size_t length);
/* An arm64 Linux Image carries ARM64_IMAGE_MAGIC in its header. */
extern bool linux_boot_kernel_header(const void*data,size_t size,uint64_t*image_size);
extern int linux_boot_check_kernel(const char*path,char*error,size_t length);
/* A command line the kernel takes: no embedded NUL and bounded. */
extern int linux_boot_set_commandline(
	linux_boot_config*config,const char*text,char*error,size_t length
);
/* Loads the image and, only when the configuration is valid, performs the boot. */
extern int linux_boot_run(const linux_boot_config*config,char*error,size_t length);
/* Root privilege is checked before any file or kexec operation. */
extern int linux_boot_privilege(char*error,size_t length);

#endif
