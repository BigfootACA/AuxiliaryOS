/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "boot-linux.h"
#include <boot-fdt.h>
#include <errno.h>
#include <fcntl.h>
#include <reference/arm64-image.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static void set_error(char *error, size_t length, const char *text)
{
	if (error && length)
		snprintf(error, length, "%s", text);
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
