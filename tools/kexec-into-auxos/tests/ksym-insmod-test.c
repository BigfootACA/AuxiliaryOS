// SPDX-License-Identifier: GPL-2.0
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

static const char *fixture_path(const char *path)
{
	const char *fixture;

	if (!strcmp(path, "/proc/kallsyms")) {
		fixture = getenv("KIA_TEST_KALLSYMS");
		if (fixture && *fixture)
			return fixture;
	}
	if (!strcmp(path, "/proc/sys/kernel/kptr_restrict")) {
		fixture = getenv("KIA_TEST_KPTR_RESTRICT");
		if (fixture && *fixture)
			return fixture;
	}
	return path;
}

/* what a test wants to see or to happen while kallsyms is being read */
static void during_read(void)
{
	const char *kptr = getenv("KIA_TEST_KPTR_RESTRICT");
	const char *seen = getenv("KIA_TEST_KPTR_SEEN");
	char value = 0;
	int fd;

	if (kptr && seen) {
		fd = open(kptr, O_RDONLY | O_CLOEXEC);
		if (fd >= 0) {
			(void)!read(fd, &value, 1);
			close(fd);
		}
		fd = open(seen, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
		if (fd >= 0) {
			(void)!write(fd, &value, 1);
			close(fd);
		}
	}
	if (getenv("KIA_TEST_KPTR_SIGNAL"))
		raise(SIGTERM);
}

static ssize_t fixture_pwrite(int fd, const void *data, size_t size, off_t offset)
{
	const char *refused = getenv("KIA_TEST_KPTR_REFUSE");

	if (refused && size && *refused == *(const char *)data) {
		errno = EIO;
		return -1;
	}
	return pwrite(fd, data, size, offset);
}

static int fixture_open(const char *path, int flags, ...)
{
	if (!strcmp(path, "/proc/kallsyms"))
		during_read();
	if (flags & O_CREAT) {
		va_list ap;
		mode_t mode;

		va_start(ap, flags);
		mode = va_arg(ap, mode_t);
		va_end(ap);
		return open(fixture_path(path), flags, mode);
	}
	return open(fixture_path(path), flags);
}

static FILE *fixture_fopen(const char *path, const char *mode) __attribute__((unused));

static FILE *fixture_fopen(const char *path, const char *mode)
{
	return fopen(fixture_path(path), mode);
}

#define open fixture_open
#define fopen fixture_fopen
#define pwrite fixture_pwrite
#define main ksym_insmod_main
#include "ksym-insmod.c"
#undef main

int main(int argc, char **argv)
{
	return ksym_insmod_main(argc, argv);
}
