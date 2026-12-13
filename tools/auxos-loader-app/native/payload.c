// SPDX-License-Identifier: GPL-2.0
/*
 * libauxkexec-load: the payloads. Reads the Image, initramfs and tree
 * files, checks the arm64 Image header the module enters through, and
 * checks the placements against each other and the tree's memory.
 */
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "akl-internal.h"

int akl_read_file(const char *path, void **data, size_t *len)
{
	struct stat st;
	size_t got = 0, size;
	ssize_t n = 0;
	char *buf;
	int fd = open(path, O_RDONLY | O_CLOEXEC);

	if (fd < 0)
		return -errno;
	if (fstat(fd, &st) < 0 || !st.st_size)
		size = 4 << 20;	/* sysfs files report no size: read until EOF */
	else
		size = st.st_size;
	buf = calloc(1, size + 1);
	if (!buf) {
		close(fd);
		return -ENOMEM;
	}
	while (got < size && (n = read(fd, buf + got, size - got)) > 0)
		got += n;
	if (n < 0) {
		n = -errno;
		close(fd);
		free(buf);
		return n;
	}
	close(fd);
	*data = buf;
	*len = got;
	return 0;
}

int read_blob(const char *path, struct blob *b)
{
	return akl_read_file(path, &b->data, &b->len);
}

uint64_t le64_at(const struct blob *b, size_t off)
{
	uint64_t v = 0;

	for (int i = 7; i >= 0; i--)
		v = (v << 8) | ((const uint8_t *)b->data)[off + i];
	return v;
}

/*
 * The arm64 Image header (Documentation/arch/arm64/booting.rst), checked in
 * full: the module enters the Image at its first byte and copies image_size
 * bytes, the file then zeros, so every field it depends on must be sane.
 */
const char *check_image(const struct blob *b, uint64_t addr, uint64_t *size)
{
	uint64_t text_offset, flags;

	if (b->len < 64 || memcmp((const char *)b->data + 56, "ARM\x64", 4))
		return "not an arm64 Image";
	text_offset = le64_at(b, 8);
	*size = le64_at(b, 16);
	flags = le64_at(b, 24);
	if (!*size)
		return "image_size is 0 (a pre-3.17 header): its real size is unknown";
	if (*size < b->len)
		return "image_size is smaller than the file";
	if (flags & 1)
		return "a big-endian Image";
	if (((flags >> 1) & 3) > 1)
		return "an Image for a page size other than 4K";
	if (flags >> 4)
		return "reserved flag bits are set";
	if (le64_at(b, 32) || le64_at(b, 40) || le64_at(b, 48))
		return "reserved header fields are not zero";
	if (addr < text_offset || ((addr - text_offset) & (SZ_2M - 1)))
		return "the Image address minus text_offset is not 2 MB aligned";
	return NULL;
}

static bool overlap(uint64_t a, uint64_t ae, uint64_t b, uint64_t be)
{
	return a < ae && b < be && a < be && b < ae;
}

/*
 * Print the placements and check them: no overlap, and (unless -f) each
 * inside one memory range and clear of every reservation. initrd_len 0 is
 * no initramfs.
 */
int check_plan(struct akl *a, uint64_t image_addr, uint64_t image_size, uint64_t initrd_addr,
	       size_t initrd_len, uint64_t dtb_addr, uint32_t dtb_len)
{
	uint64_t ie = ALIGN_UP(image_addr + image_size, SZ_4K);
	uint64_t te = ALIGN_UP(dtb_addr + dtb_len, SZ_4K);
	uint64_t re = initrd_len ? ALIGN_UP(initrd_addr + initrd_len, SZ_4K) : initrd_addr;

	info(a, "Image     [%#" PRIx64 ", %#" PRIx64 ")", image_addr, image_addr + image_size);
	if (initrd_len)
		info(a, "initramfs [%#" PRIx64 ", %#" PRIx64 ")", initrd_addr, initrd_addr + initrd_len);
	else
		info(a, "initramfs none");
	info(a, "tree      [%#" PRIx64 ", %#" PRIx64 ")", dtb_addr, dtb_addr + dtb_len);
	if (overlap(image_addr, ie, dtb_addr, te) || overlap(image_addr, ie, initrd_addr, re) ||
	    overlap(dtb_addr, te, initrd_addr, re)) {
		err(a, initrd_len ? "the Image, the tree and the initramfs overlap" :
				    "the Image and the tree overlap");
		return -1;
	}
	if (a->o->skip_checks) {
		err(a, "destination checks skipped (-f): the module alone decides");
		return 0;
	}
	if (check_range(a, "Image", image_addr, ie) ||
	    (initrd_len && check_range(a, "initramfs", initrd_addr, re)) ||
	    check_range(a, "tree", dtb_addr, te))
		return -1;
	return 0;
}
