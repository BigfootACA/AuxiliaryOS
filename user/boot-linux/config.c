/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "boot-linux.h"
#include <boot-fdt.h>
#include <errno.h>
#include <fcntl.h>
#include <reference/arm64-image.h>
#include <stdio.h>
#include <stdlib.h>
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

bool linux_boot_kernel_header(const void *data, size_t size, uint64_t *image_size)
{
	const arm64_image_header *header = data;

	if (!data || size < sizeof(*header) || header->magic != ARM64_IMAGE_MAGIC)
		return false;
	if (image_size)
		*image_size = header->image_size;
	return true;
}

int linux_boot_check_kernel(const char *path, char *error, size_t length)
{
	arm64_image_header header;
	uint64_t image_size = 0;
	ssize_t count;
	int descriptor;

	if (!path || !path[0]) {
		errno = EINVAL;
		set_error(error, length, "Enter a kernel image to boot");
		return -1;
	}
	if ((descriptor = open(path, O_RDONLY | O_CLOEXEC)) < 0) {
		set_error(error, length, "Cannot open the kernel image");
		return -1;
	}
	count = read(descriptor, &header, sizeof(header));
	close(descriptor);
	if (count != (ssize_t)sizeof(header) ||
	    !linux_boot_kernel_header(&header, sizeof(header), &image_size)) {
		errno = ENOEXEC;
		set_error(error, length, "The kernel is not an arm64 Linux Image");
		return -1;
	}
	if (!image_size) {
		errno = ENOEXEC;
		set_error(error, length, "The kernel image declares no size");
		return -1;
	}
	return 0;
}

int linux_boot_check_dtb(const char *path, char *error, size_t length)
{
	void *tree;
	size_t size;
	int result;

	if (!path || !path[0]) {
		errno = EINVAL;
		set_error(error, length, "Enter a device tree blob to load");
		return -1;
	}
	if ((result = boot_fdt_load_file(path, &tree, &size))) {
		errno = result;
		set_error(error, length, result == EINVAL ?
			"The device tree blob is not a valid FDT" :
			"Cannot read the device tree blob");
		return -1;
	}
	free(tree);
	return 0;
}
