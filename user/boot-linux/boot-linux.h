/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_BOOT_LINUX_H
#define AUXILIARYOS_USER_BOOT_LINUX_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<aux/permissions.h>

#define LINUX_BOOT_PATH_MAX 512U
#define LINUX_BOOT_CMDLINE_MAX 1024U
#define LINUX_BOOT_ERROR_MAX 160U
#define LINUX_BOOT_DEFAULT_INITRD "/boot/ramdisk"

/*
 * What a direct boot loads. Without a device tree of its own the boot uses the
 * running tree; a named DTB file replaces it through segment loading.
 */
typedef struct linux_boot_config{
	char kernel[LINUX_BOOT_PATH_MAX];
	char initrd[LINUX_BOOT_PATH_MAX];
	char dtb[LINUX_BOOT_PATH_MAX];
	char commandline[LINUX_BOOT_CMDLINE_MAX];
	bool use_initrd;
	bool use_dtb;
}linux_boot_config;

extern void linux_boot_config_init(linux_boot_config*config);
extern int linux_boot_set_paths(
	linux_boot_config*config,const char*kernel,const char*initrd,
	char*error,size_t length
);
extern int linux_boot_set_dtb(
	linux_boot_config*config,const char*dtb,char*error,size_t length
);
/* Empty paths are a null string and a boot must name a kernel. */
extern int linux_boot_validate(const linux_boot_config*config,char*error,size_t length);
/* An arm64 Linux Image carries ARM64_IMAGE_MAGIC in its header. */
extern bool linux_boot_kernel_header(const void*data,size_t size,uint64_t*image_size);
extern int linux_boot_check_kernel(const char*path,char*error,size_t length);
/* A DTB file must be a complete, well-formed tree before it joins a boot. */
extern int linux_boot_check_dtb(const char*path,char*error,size_t length);
/* A command line the kernel takes: no embedded NUL and bounded. */
extern int linux_boot_set_commandline(
	linux_boot_config*config,const char*text,char*error,size_t length
);
/* Loads the image and, only when the configuration is valid, performs the boot. */
extern int linux_boot_run(const linux_boot_config*config,char*error,size_t length);
extern int linux_boot_run_fds(
	const linux_boot_config*config,int kernel_fd,int initrd_fd,int dtb_fd,
	char*error,size_t length
);
/* Root or the kexec group is checked before any file or kexec operation. */
extern int linux_boot_privilege(char*error,size_t length);

#endif
