/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int export_capture(void)
{
	static char buffer[65536];
	struct stat st;
	uint64_t size;
	off_t offset = 0;
	int input = open("/tmp/captured.wim", O_RDONLY);
	int output = open("/dev/disk/by-partlabel/WIM-OUTPUT", O_WRONLY);
	int rc = 1;

	if (input < 0 || output < 0 || fstat(input, &st) || st.st_size <= 0)
		goto done;
	size = st.st_size;
	while (offset < st.st_size) {
		size_t want = (size_t)(st.st_size - offset);
		if (want > sizeof(buffer))
			want = sizeof(buffer);
		ssize_t got = pread(input, buffer, want, offset);
		if (got <= 0 || pwrite(output, buffer, got, 512 + offset) != got)
			goto done;
		offset += got;
	}
	if (pwrite(output, &size, sizeof(size), 0) != sizeof(size) || fsync(output))
		goto done;
	rc = 0;
done:
	if (input >= 0)
		close(input);
	if (output >= 0)
		close(output);
	if (rc)
		perror("export captured WIM");
	return rc;
}

int main(void)
{
	const char *data = "/dev/disk/by-partlabel/WIM-DATA";
	struct timespec retry = {.tv_nsec = 100000000};
	char *args[16] = {"/wimlib-imagex"};
	char *line = NULL;
	size_t size = 0, count = 1;
	struct timespec start, end;
	int status;
	pid_t pid;
	FILE *cmd;

	for (unsigned attempt = 0; mount(data, "/wim-data", "ext4", MS_RDONLY, NULL); attempt++) {
		if (errno != ENOENT || attempt >= 30) {
			perror("mount WIM-DATA");
			return 1;
		}
		nanosleep(&retry, NULL);
	}
	cmd = fopen("/wim-command", "r");
	if (!cmd) {
		perror("/wim-command");
		return 1;
	}
	while (getline(&line, &size, cmd) >= 0) {
		if (count == sizeof(args) / sizeof(*args) - 1)
			return 1;
		line[strcspn(line, "\n")] = '\0';
		args[count++] = line;
		line = NULL;
		size = 0;
	}
	if (ferror(cmd) || count == 1 || fclose(cmd))
		return 1;
	if (clock_gettime(CLOCK_MONOTONIC, &start))
		return 1;
	pid = fork();
	if (!pid) {
		execv(args[0], args);
		perror(args[0]);
		_exit(127);
	}
	if (pid < 0 || waitpid(pid, &status, 0) != pid) {
		perror("wimlib-imagex child");
		return 1;
	}
	if (clock_gettime(CLOCK_MONOTONIC, &end) || umount("/wim-data")) {
		perror("finish wimlib test");
		return 1;
	}
	printf("WIMLIB_RESULT status=%d elapsed=%.3fs\n", status,
	       (double)(end.tv_sec - start.tv_sec) + (end.tv_nsec - start.tv_nsec) / 1e9);
	if (status)
		return 1;
	if (!strcmp(args[1], "capture")) {
		if (export_capture())
			return 1;
		puts("WIMLIB_CAPTURE_EXPORTED");
	}
	return 0;
}
