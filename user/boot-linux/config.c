/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "boot-linux.h"
#include <aux/permissions.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void set_error(char *error, size_t length, const char *text)
{
	if (error && length)
		snprintf(error, length, "%s", text);
}
void linux_boot_config_init(linux_boot_config *config)
{
	if (!config)
		return;
	memset(config, 0, sizeof(*config));
	config->use_initrd = true;
}

int linux_boot_set_paths(linux_boot_config *config, const char *kernel,
	const char *initrd, char *error, size_t length)
{
	size_t kernel_length, initrd_length;

	if (!config || !kernel || !initrd) {
		errno = EINVAL;
		set_error(error, length, "No boot configuration or path");
		return -1;
	}
	kernel_length = strnlen(kernel, sizeof(config->kernel));
	initrd_length = strnlen(initrd, sizeof(config->initrd));
	if (kernel_length >= sizeof(config->kernel) ||
	    initrd_length >= sizeof(config->initrd)) {
		errno = ENAMETOOLONG;
		set_error(error, length, "The kernel or ramdisk path is too long");
		return -1;
	}
	memcpy(config->kernel, kernel, kernel_length + 1U);
	memcpy(config->initrd, initrd, initrd_length + 1U);
	return 0;
}
int linux_boot_set_dtb(linux_boot_config *config, const char *dtb,
	char *error, size_t length)
{
	size_t dtb_length;

	if (!config || !dtb) {
		errno = EINVAL;
		set_error(error, length, "No boot configuration or path");
		return -1;
	}
	dtb_length = strnlen(dtb, sizeof(config->dtb));
	if (dtb_length >= sizeof(config->dtb)) {
		errno = ENAMETOOLONG;
		set_error(error, length, "The device tree path is too long");
		return -1;
	}
	memcpy(config->dtb, dtb, dtb_length + 1U);
	return 0;
}

int linux_boot_set_commandline(linux_boot_config *config, const char *text,
	char *error, size_t length)
{
	size_t count;

	if (!config) {
		errno = EINVAL;
		set_error(error, length, "No boot configuration");
		return -1;
	}
	if (!text)
		text = "";
	count = strnlen(text, sizeof(config->commandline));
	if (count >= sizeof(config->commandline)) {
		errno = ENAMETOOLONG;
		set_error(error, length, "The command line is too long");
		return -1;
	}
	memcpy(config->commandline, text, count + 1U);
	return 0;
}

int linux_boot_validate(const linux_boot_config *config, char *error,
	size_t length)
{
	if (!config) {
		errno = EINVAL;
		set_error(error, length, "No boot configuration");
		return -1;
	}
	if (!config->kernel[0]) {
		errno = EINVAL;
		set_error(error, length, "Enter a kernel image to boot");
		return -1;
	}
	if (strnlen(config->kernel, sizeof(config->kernel)) >= sizeof(config->kernel)) {
		errno = ENAMETOOLONG;
		set_error(error, length, "The kernel path is not terminated");
		return -1;
	}
	if (config->initrd[0] &&
	    strnlen(config->initrd, sizeof(config->initrd)) >= sizeof(config->initrd)) {
		errno = ENAMETOOLONG;
		set_error(error, length, "The ramdisk path is not terminated");
		return -1;
	}
	if (config->use_initrd && !config->initrd[0]) {
		errno = EINVAL;
		set_error(error, length, "Enter a ramdisk or turn the ramdisk off");
		return -1;
	}
	if (config->dtb[0] &&
	    strnlen(config->dtb, sizeof(config->dtb)) >= sizeof(config->dtb)) {
		errno = ENAMETOOLONG;
		set_error(error, length, "The device tree path is not terminated");
		return -1;
	}
	if (config->use_dtb && !config->dtb[0]) {
		errno = EINVAL;
		set_error(error, length, "Enter a device tree or turn the device tree off");
		return -1;
	}
	if (strnlen(config->commandline, sizeof(config->commandline)) >=
	    sizeof(config->commandline)) {
		errno = EINVAL;
		set_error(error, length, "The command line is not terminated");
		return -1;
	}
	return 0;
}

int linux_boot_privilege(char *error, size_t length)
{
	gid_t groups[32];
	int count;

	if (geteuid() == 0 || getgid() == AUX_KEXEC_GID)
		return 0;
	count = getgroups((int)(sizeof(groups) / sizeof(*groups)), groups);
	if (count >= 0)
		for (int index = 0; index < count; index++)
			if (groups[index] == AUX_KEXEC_GID)
				return 0;
	errno = EACCES;
	set_error(error, length, "Kexec group permission is required to boot Linux");
	return -1;
}
