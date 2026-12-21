// SPDX-License-Identifier: GPL-2.0
/*
 * kexec-into-auxos-load: the payloads. Reads the Image, initramfs and tree
 * files, checks the arm64 Image header the module enters through, and
 * checks the three placements against each other and the tree's memory.
 */
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "kexec-into-auxos-load.h"

int open_regular(const char *path, int flags)
{
	struct stat st;
	int fd = open(path, flags | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);

	if (fd < 0)
		return -errno;
	if (fstat(fd, &st) < 0) {
		int r = -errno;

		close(fd);
		return r;
	}
	if (!S_ISREG(st.st_mode)) {
		close(fd);
		return -EINVAL;
	}
	return fd;
}

int read_file(const char *path, struct blob *b, size_t extra)
{
	struct stat st;
	size_t got = 0;
	ssize_t n;
	int fd = open_regular(path, O_RDONLY);

	if (fd < 0)
		return fd;
	if (fstat(fd, &st) < 0) {
		int r = -errno;

		close(fd);
		return r;
	}
	if (st.st_size <= 0) {
		/* sysfs files report no size: read until EOF */
		st.st_size = 4 << 20;
	}
	if ((uintmax_t)st.st_size > SIZE_MAX - extra) {
		close(fd);
		return -EFBIG;
	}
	b->data = calloc(1, st.st_size + extra);
	if (!b->data) {
		close(fd);
		return -ENOMEM;
	}
	while ((n = read(fd, (char *)b->data + got, st.st_size - got)) > 0)
		got += n;
	close(fd);
	if (n < 0)
		return -errno;
	b->len = got;
	return 0;
}

uint64_t le64_at(const struct blob *b, size_t off)
{
	uint64_t v = 0;

	for (int i = 7; i >= 0; i--)
		v = (v << 8) | ((const uint8_t *)b->data)[off + i];
	return v;
}

static bool checked_align_up(uint64_t val, uint64_t align, uint64_t *out)
{
	if (val > UINT64_MAX - (align - 1))
		return false;
	*out = ALIGN_UP(val, align);
	return true;
}

static bool checked_end(uint64_t base, uint64_t len, uint64_t align, uint64_t *end)
{
	if (len > UINT64_MAX - base)
		return false;
	return checked_align_up(base + len, align, end);
}

/*
 * The arm64 Image header (Documentation/arch/arm64/booting.rst), checked in
 * full: the module enters the Image at its first byte and copies image_size
 * bytes, the file then zeros, so every field it depends on must be sane.
 */
const char *check_image(const struct blob *b, uint64_t addr, uint64_t *size)
{
	uint64_t text_offset, flags, aligned;

	if (b->len < 64 || memcmp((const char *)b->data + 56, "ARM\x64", 4))
		return "not an arm64 Image";
	text_offset = le64_at(b, 8);
	*size = le64_at(b, 16);
	flags = le64_at(b, 24);
	if (!*size)
		return "image_size is 0 (a pre-3.17 header): its real size is unknown";
	if (*size < b->len)
		return "image_size is smaller than the file";
	if (!checked_align_up(*size, SZ_4K, &aligned))
		return "image_size overflows 64-bit page alignment";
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
	if (!checked_end(addr, *size, SZ_4K, &aligned))
		return "Image address plus image_size overflows";
	return NULL;
}

/*
 * Print the three placements and check them: no overlap, and (unless -f)
 * each inside one memory range and clear of every reservation.
 */
int check_plan(uint64_t image_addr, uint64_t image_size, uint64_t initrd_addr,
	       size_t initrd_len, uint64_t dtb_addr, uint32_t dtb_len, bool skip_checks)
{
	uint64_t ie, te, re;

	if (!checked_end(image_addr, image_size, SZ_4K, &ie)) {
		fputs("Image placement range overflows\n", stderr);
		return -1;
	}
	if (!checked_end(dtb_addr, dtb_len, SZ_4K, &te)) {
		fputs("tree placement range overflows\n", stderr);
		return -1;
	}
	if (!checked_end(initrd_addr, initrd_len, SZ_4K, &re)) {
		fputs("initramfs placement range overflows\n", stderr);
		return -1;
	}

	printf("Image     [%#" PRIx64 ", %#" PRIx64 ")\n", image_addr, image_addr + image_size);
	printf("initramfs [%#" PRIx64 ", %#" PRIx64 ")\n", initrd_addr, initrd_addr + initrd_len);
	printf("tree      [%#" PRIx64 ", %#" PRIx64 ")\n", dtb_addr, dtb_addr + dtb_len);
	if ((image_addr < te && dtb_addr < ie) || (image_addr < re && initrd_addr < ie) ||
	    (dtb_addr < re && initrd_addr < te)) {
		fputs("the Image, the tree and the initramfs overlap\n", stderr);
		return -1;
	}
	if (skip_checks) {
		fputs("destination checks skipped (-f): the module alone decides\n", stderr);
		return 0;
	}
	if (check_range("Image", image_addr, ie) || check_range("initramfs", initrd_addr, re) ||
	    check_range("tree", dtb_addr, te))
		return -1;
	return 0;
}
