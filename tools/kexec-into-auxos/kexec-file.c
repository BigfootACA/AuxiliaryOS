// SPDX-License-Identifier: GPL-2.0
/*
 * kexec-file: load a kernel through kexec_file_load(2), for a running Linux
 * whose kernel has CONFIG_KEXEC_FILE and no kexec-tools installed.
 *
 *	kexec-file IMAGE INITRAMFS CMDLINE	load; jump later with `systemctl kexec`
 *	kexec-file -u				unload
 *
 * The running kernel places the segments and passes its own device tree with
 * /chosen rewritten (bootargs, initrd); nothing is written to a disk.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef __NR_kexec_file_load
#define __NR_kexec_file_load 294	/* arm64 */
#endif
#define KEXEC_FILE_UNLOAD 0x1

int main(int argc, char **argv)
{
	int kfd, ifd;
	long r;

	if (argc == 2 && !strcmp(argv[1], "-u")) {
		r = syscall(__NR_kexec_file_load, -1, -1, 0UL, "", KEXEC_FILE_UNLOAD);
		if (r) {
			perror("kexec_file_load unload");
			return 1;
		}
		puts("unloaded");
		return 0;
	}
	if (argc != 4) {
		fprintf(stderr, "usage: %s IMAGE INITRAMFS CMDLINE | -u\n", argv[0]);
		return 2;
	}
	kfd = open(argv[1], O_RDONLY);
	ifd = open(argv[2], O_RDONLY);
	if (kfd < 0 || ifd < 0) {
		perror("open");
		return 1;
	}
	r = syscall(__NR_kexec_file_load, kfd, ifd, strlen(argv[3]) + 1, argv[3], 0UL);
	if (r) {
		fprintf(stderr, "kexec_file_load: %s\n", strerror(errno));
		return 1;
	}
	puts("loaded: `systemctl kexec` (or reboot(LINUX_REBOOT_CMD_KEXEC)) jumps");
	return 0;
}
