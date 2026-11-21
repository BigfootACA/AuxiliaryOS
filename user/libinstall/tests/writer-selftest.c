/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <install/block-target.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <writer.h>

#ifndef WRITER_TEST_DIR
#define WRITER_TEST_DIR "/tmp"
#endif
#define TARGET "writer-selftest-partition"
#define BLOCK 512U
#define DEVICE_SIZE (3U * BLOCK)

enum fault {
	NO_FAULT,
	WRITABLE_STAT,
	WRITABLE_QUERY,
	WRITE_ONCE,
	WRITE_ALWAYS,
};

static struct {
	int backing, probe, writable;
	enum fault fault;
	unsigned block, reads, writes, allocation_limit_hits;
	uint64_t capacity;
} mock;
static unsigned passed, failed;

static void check(bool condition, const char *message)
{
	printf("writer selftest: %s: %s\n", condition ? "ok" : "FAIL", message);
	if (condition)
		passed++;
	else
		failed++;
}

extern int __real_open(const char *path, int flags, ...);
extern int __real_fstat(int fd, struct stat *st);
extern int __real_ioctl(int fd, unsigned long request, ...);
extern ssize_t __real_pread(int fd, void *buffer, size_t length, off_t offset);
extern ssize_t __real_pwrite(int fd, const void *buffer, size_t length, off_t offset);
extern void *__real_malloc(size_t size);

int __wrap_open(const char *path, int flags, ...)
{
	if (!strcmp(path, TARGET)) {
		int fd = dup(mock.backing);

		if ((flags & O_ACCMODE) == O_RDWR)
			mock.writable = fd;
		else
			mock.probe = fd;
		return fd;
	}
	if (flags & O_CREAT) {
		va_list args;
		int mode;

		va_start(args, flags);
		mode = va_arg(args, int);
		va_end(args);
		return __real_open(path, flags, mode);
	}
	return __real_open(path, flags);
}

int __wrap_fstat(int fd, struct stat *st)
{
	if (fd == mock.writable && mock.fault == WRITABLE_STAT) {
		errno = EACCES;
		return -1;
	}
	return __real_fstat(fd, st);
}

int __wrap_ioctl(int fd, unsigned long request, ...)
{
	va_list args;
	void *arg;

	va_start(args, request);
	arg = va_arg(args, void *);
	va_end(args);
	if (fd != mock.writable && fd != mock.probe)
		return __real_ioctl(fd, request, arg);
	if (request == INSTALL_BLOCK_QUERY) {
		install_block_target_info *info = arg;

		if (fd == mock.writable && mock.fault == WRITABLE_QUERY) {
			errno = EIO;
			return -1;
		}
		memset(info, 0, sizeof(*info));
		info->version = INSTALL_BLOCK_QUERY_VERSION;
		info->flags = INSTALL_BLOCK_TARGET_HAS_PARENT;
		info->capacity_bytes = mock.capacity;
		info->unique_guid[0] = 1;
		memcpy(info->label, "scratch", sizeof("scratch"));
		return 0;
	}
	if (request != INSTALL_BLOCK_SSZGET) {
		errno = ENOTTY;
		return -1;
	}
	*(unsigned *)arg = mock.block;
	return 0;
}

ssize_t __wrap_pread(int fd, void *buffer, size_t length, off_t offset)
{
	if (fd == mock.writable)
		mock.reads++;
	return __real_pread(fd, buffer, length, offset);
}

ssize_t __wrap_pwrite(int fd, const void *buffer, size_t length, off_t offset)
{
	if (fd == mock.writable) {
		mock.writes++;
		if (mock.fault == WRITE_ALWAYS ||
		    (mock.fault == WRITE_ONCE && mock.writes == 2)) {
			errno = EIO;
			return -1;
		}
	}
	return __real_pwrite(fd, buffer, length, offset);
}

void *__wrap_malloc(size_t size)
{
	if (size <= 1024U * 1024U)
		return __real_malloc(size);
	mock.allocation_limit_hits++;
	errno = ENOMEM;
	return NULL;
}

static int temporary(void)
{
	char path[] = WRITER_TEST_DIR "/writer-selftest.XXXXXX";
	int fd = mkstemp(path);

	if (fd >= 0)
		unlink(path);
	return fd;
}

static void reset_mock(int fd)
{
	memset(&mock, 0, sizeof(mock));
	mock.backing = fd;
	mock.probe = -1;
	mock.writable = -1;
	mock.capacity = DEVICE_SIZE;
	mock.block = BLOCK;
}

int main(void)
{
	static unsigned char original[DEVICE_SIZE], actual[DEVICE_SIZE];
	static unsigned char payload[BLOCK + 11];
	int target = temporary(), source = temporary();
	install_writer_options options = {
		.source_fd = source,
		.target_path = TARGET,
		.offset = BLOCK - 3,
		.verify_readback = true,
	};
	install_writer_result result;

	for (size_t i = 0; i < sizeof(original); i++)
		original[i] = (unsigned char)i;
	memset(payload, 0xe7, sizeof(payload));
	if (target < 0 || source < 0 ||
	    write(target, original, sizeof(original)) != sizeof(original) ||
	    write(source, payload, sizeof(payload)) != sizeof(payload)) {
		perror("writer fixture");
		return 1;
	}

	reset_mock(target);
	mock.capacity = UINT64_MAX;
	options.offset = (uint64_t)INT64_MAX + 1;
	check(install_writer_run(&options, &result) == INSTALL_WRITER_BOUNDS &&
	      result.status == INSTALL_WRITER_BOUNDS && !mock.reads && !mock.writes,
	      "reject an offset outside signed I/O before target I/O");
	reset_mock(target);
	mock.capacity = UINT64_MAX;
	options.offset = (uint64_t)INT64_MAX - sizeof(payload) + 1;
	check(install_writer_run(&options, &result) == INSTALL_WRITER_BOUNDS &&
	      result.status == INSTALL_WRITER_BOUNDS && !mock.reads && !mock.writes,
	      "reject a range crossing the signed I/O limit");
	reset_mock(target);
	mock.capacity = UINT64_MAX;
	options.offset = (uint64_t)INT64_MAX - sizeof(payload);
	check(install_writer_run(&options, &result) == INSTALL_WRITER_BOUNDS &&
	      result.status == INSTALL_WRITER_BOUNDS && !mock.reads && !mock.writes,
	      "reject a rounded block range crossing the signed I/O limit");

	options.offset = 0;
	reset_mock(target);
	mock.block = 1U << 31;
	mock.capacity = mock.block;
	check(install_writer_run(&options, &result) == INSTALL_WRITER_INVALID &&
	      result.status == INSTALL_WRITER_INVALID && !mock.allocation_limit_hits &&
	      !mock.reads && !mock.writes,
	      "reject an excessive block size before allocation or target I/O");
	reset_mock(target);
	mock.fault = WRITABLE_STAT;
	check(install_writer_run(&options, &result) == INSTALL_WRITER_POLICY &&
	      result.status == INSTALL_WRITER_POLICY && !mock.reads && !mock.writes,
	      "classify the writable fstat failure and clear stale success");
	reset_mock(target);
	mock.fault = WRITABLE_QUERY;
	check(install_writer_run(&options, &result) == INSTALL_WRITER_TARGET &&
	      result.status == INSTALL_WRITER_TARGET && !mock.reads && !mock.writes,
	      "classify the writable query failure and clear stale success");

	options.offset = BLOCK - 3;
	reset_mock(target);
	check(install_writer_run(&options, &result) == INSTALL_WRITER_OK &&
	      result.source_length == sizeof(payload) &&
	      pread(target, actual, sizeof(actual), 0) == sizeof(actual) &&
	      !memcmp(actual, original, options.offset) &&
	      !memcmp(actual + options.offset, payload, sizeof(payload)) &&
	      !memcmp(actual + options.offset + sizeof(payload),
	              original + options.offset + sizeof(payload),
	              sizeof(actual) - options.offset - sizeof(payload)),
	      "unaligned writes preserve bytes outside the target range");
	if (pwrite(target, original, sizeof(original), 0) != sizeof(original))
		return 1;
	reset_mock(target);
	mock.fault = WRITE_ONCE;
	check(install_writer_run(&options, &result) == INSTALL_WRITER_TARGET &&
	      result.rolled_back && result.rollback_status == INSTALL_WRITER_OK &&
	      pread(target, actual, sizeof(actual), 0) == sizeof(actual) &&
	      !memcmp(actual, original, sizeof(actual)),
	      "a write failure after partial progress restores the original bytes");
	reset_mock(target);
	mock.fault = WRITE_ALWAYS;
	check(install_writer_run(&options, &result) == INSTALL_WRITER_ROLLBACK_FAILED &&
	      result.status == INSTALL_WRITER_ROLLBACK_FAILED && !result.rolled_back,
	      "a failed restore reports rollback failure");
	close(source);
	close(target);
	printf("writer selftest: %u passed, %u failed\n", passed, failed);
	return failed ? 1 : 0;
}
