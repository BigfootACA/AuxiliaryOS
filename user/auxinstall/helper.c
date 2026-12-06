/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <auxinstall/helper.h>

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

static int fd_compare(const void *left, const void *right)
{
	const int *left_fd = left;
	const int *right_fd = right;

	return *left_fd < *right_fd ? -1 : *left_fd > *right_fd;
}

static int copy_and_validate_fds(const struct aux_install_helper_spec *spec,
	int report_fd, int *sorted)
{
	if (spec->fd_count > AUX_INSTALL_HELPER_MAX_FDS)
		return E2BIG;
	for (size_t index = 0; index < spec->fd_count; index++) {
		int flags;

		if (spec->fds[index] < 0)
			return EINVAL;
		flags = fcntl(spec->fds[index], F_GETFD);
		if (flags < 0)
			return errno;
		sorted[index] = spec->fds[index];
	}
	qsort(sorted, spec->fd_count, sizeof(*sorted), fd_compare);
	for (size_t index = 1; index < spec->fd_count; index++)
		if (sorted[index] == sorted[index - 1])
			return EINVAL;
	for (size_t index = 0; index < spec->fd_count; index++)
		if (sorted[index] == report_fd)
			return EINVAL;
	return 0;
}

static int close_except(const int *sorted, size_t count, int report_fd)
{
	unsigned next = 0;
	int keep[AUX_INSTALL_HELPER_MAX_FDS + 1];
	size_t keep_count = count;

	for (size_t index = 0; index < count; index++)
		keep[index] = sorted[index];
	keep[keep_count++] = report_fd;
	qsort(keep, keep_count, sizeof(*keep), fd_compare);
	for (size_t index = 1; index < keep_count; index++)
		if (keep[index] == keep[index - 1])
			return EINVAL;
	for (size_t index = 0; index < keep_count; index++) {
		unsigned fd = (unsigned)keep[index];

		if (fd > next && close_range(next, fd - 1, 0))
			return errno;
		if (fd == UINT32_MAX)
			return 0;
		next = fd + 1;
	}
	if (close_range(next, UINT32_MAX, 0))
		return errno;
	return 0;
}

static int clear_cloexec(const struct aux_install_helper_spec *spec)
{
	for (size_t index = 0; index < spec->fd_count; index++) {
		int flags = fcntl(spec->fds[index], F_GETFD);

		if (flags < 0 || fcntl(spec->fds[index], F_SETFD,
			flags & ~FD_CLOEXEC))
			return errno;
	}
	return 0;
}

static void report_child_error(int fd, int error)
{
	uint32_t value = (uint32_t)(error ? error : EIO);
	const uint8_t *bytes = (const uint8_t *)&value;
	size_t left = sizeof(value);

	while (left) {
		ssize_t written = write(fd, bytes, left);

		if (written < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (!written)
			break;
		bytes += written;
		left -= (size_t)written;
	}
	_exit(126);
}

static void restricted_child(const struct aux_install_helper_spec *spec,
	int report_read, int report_write, const int *sorted)
{
	int error;

	close(report_read);
	error = close_except(sorted, spec->fd_count, report_write);
	if (error)
		report_child_error(report_write, error);
	error = clear_cloexec(spec);
	if (error)
		report_child_error(report_write, error);
	if (setgroups(0, NULL))
		report_child_error(report_write, errno);
	if (setresgid(spec->gid, spec->gid, spec->gid))
		report_child_error(report_write, errno);
	if (setresuid(spec->uid, spec->uid, spec->uid))
		report_child_error(report_write, errno);
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0))
		report_child_error(report_write, errno);
	execve(spec->path, spec->argv, (char *const *)(spec->envp ? spec->envp :
		(char *const[]){NULL}));
	report_child_error(report_write, errno);
}

int aux_install_helper_spawn(const struct aux_install_helper_spec *spec,
	pid_t *pid)
{
	int report[2], sorted[AUX_INSTALL_HELPER_MAX_FDS], error;
	uint32_t child_error;
	ssize_t received;
	pid_t child;

	if (!spec || !pid || !spec->path || !spec->path[0] || !spec->argv ||
		!spec->argv[0] || !spec->uid || !spec->gid ||
		(spec->fd_count && !spec->fds))
		return EINVAL;
	error = copy_and_validate_fds(spec, -1, sorted);
	if (error)
		return error;
	if (pipe2(report, O_CLOEXEC))
		return errno;
	child = fork();
	if (child < 0) {
		error = errno;
		close(report[0]);
		close(report[1]);
		return error;
	}
	if (!child)
		restricted_child(spec, report[0], report[1], sorted);
	close(report[1]);
	do {
		received = read(report[0], &child_error, sizeof(child_error));
	} while (received < 0 && errno == EINTR);
	error = received < 0 ? errno : 0;
	close(report[0]);
	if (received > 0) {
		int status;

		if (received != (ssize_t)sizeof(child_error))
			error = EIO;
		else
			error = child_error ? (int)child_error : EIO;
		do {
			if (waitpid(child, &status, 0) >= 0)
				break;
		} while (errno == EINTR);
		return error;
	}
	if (error)
		return error;
	*pid = child;
	return 0;
}

int aux_install_helper_wait(pid_t pid, int *status)
{
	pid_t waited;

	if (pid <= 0 || !status)
		return EINVAL;
	do {
		waited = waitpid(pid, status, 0);
	} while (waited < 0 && errno == EINTR);
	return waited < 0 ? errno : 0;
}
