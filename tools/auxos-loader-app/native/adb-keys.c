// SPDX-License-Identifier: GPL-2.0
/*
 * libauxkexec-load: Android's adb_keys handed to AuxOS. A cpio holding
 * etc/adb/adb_keys goes after the initramfs, so AuxOS's adbd lets in the
 * hosts Android does.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "akl-internal.h"

/*
 * One newc entry (header, name and data, each padded to 4 bytes) at out, or
 * only its size when out is NULL.
 */
static size_t cpio_entry(char *out, uint32_t ino, const char *name, uint32_t mode,
			 const void *data, size_t len)
{
	size_t namesize = strlen(name) + 1;
	size_t head = ALIGN_UP(110 + namesize, 4);
	size_t size = head + ALIGN_UP(len, 4);

	if (!out)
		return size;
	memset(out, 0, size);
	/* every newc field is 8 hex digits: callers keep len below 4 GiB */
	snprintf(out, 111, "070701%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x",
		 ino, mode, 0, 0, 1, 0, (uint32_t)len, 0, 0, 0, 0, (uint32_t)namesize, 0);
	memcpy(out + 110, name, namesize);
	if (len)
		memcpy(out + head, data, len);
	return size;
}

/*
 * Append a cpio holding etc/adb/adb_keys, Android's list of the hosts it
 * lets in, to the initramfs: AuxOS's adbd then trusts the same hosts, and
 * no key has to be built into AuxOS. A missing or empty file adds nothing.
 */
/*
 * Read the keys file without following a link, only when it is a regular
 * file no larger than AuxOS's adbd reads (kernel/drivers/usb/gadget/adb/auth.c):
 * a longer file would boot with every host refused.
 */
static int read_adb_keys(const char *path, struct blob *b)
{
	struct stat st;
	size_t got = 0;
	ssize_t n = 0;
#ifdef AKL_HOST_TEST
	uid_t owner = akl_system_owner();
#else
	uid_t owner = 1000; /* Android's system account owns /data/misc/adb. */
#endif
	int fd = akl_open_regular(path, O_RDONLY, owner);

	if (fd < 0)
		return fd;
	if (fstat(fd, &st) < 0) {
		n = -errno;
		close(fd);
		return n;
	}
	if (st.st_size > AKL_ADB_KEYS_MAX) {
		close(fd);
		return -EFBIG;
	}
	b->data = calloc(1, (size_t)st.st_size + 1);
	if (!b->data) {
		close(fd);
		return -ENOMEM;
	}
	while (got < (size_t)st.st_size &&
	       (n = read(fd, (char *)b->data + got, (size_t)st.st_size - got)) > 0)
		got += n;
	if (n < 0)
		n = -errno;
	close(fd);
	if (n < 0) {
		free(b->data);
		b->data = NULL;
		return n;
	}
	b->len = got;
	return 0;
}

int append_adb_keys(struct akl *a, struct blob *initrd, const char *path)
{
	struct blob keys = { 0 };
	size_t at, size;
	char *buf;
	int r = read_adb_keys(path, &keys);

	/* only a missing file means no keys; anything else stops the load */
	if (r == -ENOENT || (!r && !keys.len)) {
		info(a, "adb keys: none at %s", path);
		free(keys.data);
		return 0;
	}
	if (r == -EFBIG)
		err(a, "%s: larger than the %d bytes AuxOS's adbd reads", path, AKL_ADB_KEYS_MAX);
	else if (r == -EINVAL)
		err(a, "%s: not a regular file", path);
	else if (r)
		err(a, "%s: %s", path, strerror(-r));
	if (r) {
		free(keys.data);
		return r;
	}
	/* modes as initramfs/Makefile installs them */
	at = ALIGN_UP(initrd->len, 4);
	size = at + cpio_entry(NULL, 1, "etc", 040755, NULL, 0) +
	       cpio_entry(NULL, 2, "etc/adb", 040700, NULL, 0) +
	       cpio_entry(NULL, 3, "etc/adb/adb_keys", 0100600, NULL, keys.len) +
	       cpio_entry(NULL, 0, "TRAILER!!!", 0, NULL, 0);
	buf = realloc(initrd->data, size);
	if (!buf) {
		free(keys.data);
		return -ENOMEM;
	}
	memset(buf + initrd->len, 0, at - initrd->len);
	at += cpio_entry(buf + at, 1, "etc", 040755, NULL, 0);
	at += cpio_entry(buf + at, 2, "etc/adb", 040700, NULL, 0);
	at += cpio_entry(buf + at, 3, "etc/adb/adb_keys", 0100600, keys.data, keys.len);
	at += cpio_entry(buf + at, 0, "TRAILER!!!", 0, NULL, 0);
	info(a, "adb keys: %zu bytes from %s", keys.len, path);
	initrd->data = buf;
	initrd->len = at;
	free(keys.data);
	return 0;
}
