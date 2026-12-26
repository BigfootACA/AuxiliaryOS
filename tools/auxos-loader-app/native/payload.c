// SPDX-License-Identifier: GPL-2.0
/*
 * libauxkexec-load: the payloads. Reads the Image, initramfs and tree
 * files, checks the arm64 Image header the module enters through, and
 * checks the placements against each other and the tree's memory.
 */
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include "akl-internal.h"

static int open_parent(const char *path, uid_t owner, int *parent_fd, char **leaf)
{
	char *copy, *slash, *parent, *save, *part;
	struct stat st;
	int dirfd;

	if (!path || path[0] != '/')
		return -EINVAL;
	copy = strdup(path);
	if (!copy) return -ENOMEM;
	slash = strrchr(copy, '/');
	if (!slash || !slash[1]) { free(copy); return -EINVAL; }
	*leaf = strdup(slash + 1);
	if (!*leaf) { free(copy); return -ENOMEM; }
	if (strchr(*leaf, '/')) { free(*leaf); free(copy); return -EINVAL; }
	if (slash == copy) slash[1] = 0;
	else *slash = 0;
	parent = strdup(copy);
	free(copy);
	if (!parent) { free(*leaf); *leaf = NULL; return -ENOMEM; }
	dirfd = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
	if (dirfd < 0) { free(parent); free(*leaf); *leaf = NULL; return -errno; }
	for (part = strtok_r(parent, "/", &save); part; part = strtok_r(NULL, "/", &save)) {
		int next;

		if (!strcmp(part, ".") || !strcmp(part, "..")) {
			close(dirfd); free(parent); free(*leaf); *leaf = NULL;
			return -EINVAL;
		}
		next = openat(dirfd, part, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
		if (next < 0) {
			int r = -errno;
			close(dirfd); free(parent); free(*leaf); *leaf = NULL;
			return r;
		}
		close(dirfd);
		dirfd = next;
	}
	free(parent);
	if (fstat(dirfd, &st) < 0 || (owner != (uid_t)-1 && st.st_uid != owner)) {
		close(dirfd); free(*leaf); *leaf = NULL;
		return -EPERM;
	}
	*parent_fd = dirfd;
	return 0;
}

int akl_open_regular(const char *path, int flags, uid_t owner)
{
	struct stat st;
	char *leaf = NULL;
	int dirfd, fd, r = open_parent(path, owner, &dirfd, &leaf);

	if (r) return r;
	fd = openat(dirfd, leaf, flags | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	free(leaf);
	close(dirfd);
	if (fd < 0) return -errno;
	if (fstat(fd, &st) < 0) {
		int r = -errno;

		close(fd);
		return r;
	}
	if (!S_ISREG(st.st_mode)) {
		close(fd);
		return -EINVAL;
	}
	if (owner != (uid_t)-1 && st.st_uid != owner) {
		close(fd);
		return -EPERM;
	}
	return fd;
}

int akl_open_system_regular(const char *path, int flags)
{
#ifdef AKL_HOST_TEST
	uid_t owner = (path && (!strncmp(path, "/proc/", 6) ||
				!strncmp(path, "/sys/", 5))) ? 0 : geteuid();
#else
	uid_t owner = 0;
#endif
	return akl_open_regular(path, flags, owner);
}

int akl_write_file_atomic(const char *path, const void *data, size_t len, uid_t owner)
{
	char *tmp = NULL, *leaf = NULL;
	struct stat st;
	int dirfd, fd = -1, r = -1, stat_result;
	static unsigned int serial;

	r = open_parent(path, owner, &dirfd, &leaf);
	if (r) return r;
	stat_result = fstatat(dirfd, leaf, &st, AT_SYMLINK_NOFOLLOW);
	/* Older versions wrote it as root. It is replaced, not written to, so that one will do. */
	if (!stat_result &&
	    (!S_ISREG(st.st_mode) || (st.st_uid != owner && st.st_uid != 0))) {
		r = -EPERM;
		goto out;
	}
	if (stat_result < 0 && errno != ENOENT) {
		r = -errno;
		goto out;
	}
	tmp = malloc(strlen(leaf) + 48);
	if (!tmp) { r = -ENOMEM; goto out; }
	for (unsigned int attempt = 0; attempt < 32; attempt++) {
		snprintf(tmp, strlen(leaf) + 48, ".%s.tmp.%ld.%u", leaf,
			(long)getpid(), ++serial);
		fd = openat(dirfd, tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
		if (fd >= 0 || errno != EEXIST) break;
	}
	if (fd < 0) {
		r = -errno;
		goto finish;
	}
	if (fchown(fd, owner, (gid_t)-1) < 0 || fchmod(fd, 0600) < 0) {
		r = -errno;
		goto unlink_tmp;
	}
	for (size_t offset = 0; offset < len;) {
		ssize_t n = write(fd, (const char *)data + offset, len - offset);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) {
			r = n ? -errno : -EIO;
			goto unlink_tmp;
		}
		offset += n;
	}
	if (fsync(fd) < 0) {
		r = -errno;
		goto unlink_tmp;
	}
	if (close(fd) < 0) {
		fd = -1;
		r = -errno;
		goto unlink_tmp;
	}
	fd = -1;
	if (renameat(dirfd, tmp, dirfd, leaf) < 0) {
		r = -errno;
		goto unlink_tmp;
	}
	r = 0;
	goto finish;
unlink_tmp:
	if (fd >= 0) close(fd);
	unlinkat(dirfd, tmp, 0);
finish:
	free(tmp);
	free(leaf);
	close(dirfd);
out:
	return r;
}

int akl_read_file(const char *path, void **data, size_t *len, uid_t owner)
{
	struct stat st;
	size_t got = 0, size;
	ssize_t n = 0;
	char *buf;
	int fd = akl_open_regular(path, O_RDONLY, owner);

	if (fd < 0)
		return fd;
	if (fstat(fd, &st) < 0) {
		n = -errno;
		close(fd);
		return n;
	}
	if (!st.st_size)
		size = 4 << 20;	/* sysfs files report no size: read until EOF */
	else if ((uintmax_t)st.st_size > SIZE_MAX - 1) {
		close(fd);
		return -EFBIG;
	} else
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

int read_blob(const char *path, struct blob *b, uid_t owner)
{
	return akl_read_file(path, &b->data, &b->len, owner);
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
	uint64_t ie, te, re = initrd_addr;

	if (!checked_end(image_addr, image_size, SZ_4K, &ie)) {
		err(a, "Image placement range overflows");
		return -1;
	}
	if (!checked_end(dtb_addr, dtb_len, SZ_4K, &te)) {
		err(a, "tree placement range overflows");
		return -1;
	}
	if (initrd_len && !checked_end(initrd_addr, initrd_len, SZ_4K, &re)) {
		err(a, "initramfs placement range overflows");
		return -1;
	}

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
