// SPDX-License-Identifier: GPL-2.0
#include <fcntl.h>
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

static int fixture_open(const char *path, int flags, ...)
{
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
#define main ksym_insmod_main
#include "ksym-insmod.c"
#undef main

int main(int argc, char **argv)
{
	return ksym_insmod_main(argc, argv);
}
