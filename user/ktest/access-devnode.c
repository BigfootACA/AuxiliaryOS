/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <kernel/fs/device-groups.h>
#include "access.h"

extern void ktest_check(bool ok, const char *what);

#define KTEST_BLKROGET 0x125EU

_Static_assert(DEVICE_GID_DISK != DEVICE_GID_INPUT &&
	       DEVICE_GID_DISK != DEVICE_GID_FASTRPC &&
	       DEVICE_GID_INPUT != DEVICE_GID_FASTRPC, "device gid collision");
_Static_assert((DEVICE_GID_DISK < 991 || DEVICE_GID_DISK > 993) &&
	       (DEVICE_GID_FASTRPC < 991 || DEVICE_GID_FASTRPC > 993) &&
	       (DEVICE_GID_INPUT < 991 || DEVICE_GID_INPUT > 993),
	       "device gid collides with a service gid");

static bool unprivileged_denied(const char *path, int flags, gid_t group)
{
	int status;
	pid_t child = fork();
	if (!child) {
		int fd;
		if (setgroups(group ? 1 : 0, group ? &group : NULL) ||
		    setresgid(1000, 1000, 1000) || setresuid(1000, 1000, 1000))
			_exit(120);
		fd = open(path, flags);
		if (fd >= 0) {
			close(fd);
			_exit(121);
		}
		_exit(errno == EACCES ? 0 : 122);
	}
	return child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) &&
	       !WEXITSTATUS(status);
}

static bool group_allowed(const char *path, int flags, gid_t group)
{
	int status;
	pid_t child = fork();
	if (!child) {
		gid_t groups[] = {group};
		int fd;
		if (setgroups(1, groups) || setresgid(1000, 1000, 1000) ||
		    setresuid(1000, 1000, 1000))
			_exit(120);
		fd = open(path, flags);
		if (fd < 0)
			_exit(121);
		close(fd);
		_exit(0);
	}
	return child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) &&
	       !WEXITSTATUS(status);
}

static int disk_group_access(const char *path)
{
	int status;
	pid_t child = fork();

	if (!child) {
		gid_t groups[] = {DEVICE_GID_DISK};
		int fd, readonly = 0;

		if (setgroups(1, groups) || setresgid(1000, 1000, 1000) ||
		    setresuid(1000, 1000, 1000))
			_exit(0);
		fd = open(path, O_RDONLY);
		if (fd < 0 || ioctl(fd, KTEST_BLKROGET, &readonly))
			_exit(0);
		close(fd);
		fd = open(path, O_RDWR);
		if (readonly)
			_exit(fd < 0 && errno == EROFS ? 1 : 0);
		if (fd < 0)
			_exit(0);
		close(fd);
		_exit(2);
	}
	if (child <= 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status))
		return 0;
	return WEXITSTATUS(status);
}

static void test_usb_nodes(void)
{
	char bus_path[32], path[40];
	struct stat bus_stat;
	bool found = false;

	for (unsigned int bus = 1; bus < 256; bus++) {
		snprintf(bus_path, sizeof(bus_path), "/dev/bus/usb/%03u", bus);
		if (stat(bus_path, &bus_stat) || !S_ISDIR(bus_stat.st_mode))
			continue;
		for (unsigned int device = 1; device < 128; device++) {
			struct stat st;
			int fd;

			snprintf(path, sizeof(path), "%s/%03u", bus_path, device);
			if (stat(path, &st) || !S_ISCHR(st.st_mode))
				continue;
			found = true;
			ktest_check(st.st_uid == 0 && st.st_gid == 0 &&
				    (st.st_mode & 0777) == 0600,
				    "raw USB node is root-owned and private");
			fd = open(path, O_RDWR);
			ktest_check(fd >= 0, "root can open the raw USB node");
			if (fd >= 0)
				close(fd);
			ktest_check(unprivileged_denied(path, O_RDONLY, 0),
				    "unprivileged raw USB read is denied");
			ktest_check(unprivileged_denied(path, O_WRONLY, 0),
				    "unprivileged raw USB write is denied");
		}
	}
	if (!found)
		printf("  skip: no USB device node; synthetic USB selftest covers permissions\n");
}

static void test_access_devnode(void)
{
	static const struct {
		const char *path;
		mode_t mode;
		gid_t gid;
		const char *description;
	} nodes[] = {
	    {"/dev/input/event0", 0660, DEVICE_GID_INPUT, "input events"},
	    {"/dev/hidraw0", 0600, 0, "raw HID"},
	    {"/dev/vda", 0660, DEVICE_GID_DISK, "raw block devices"},
	    {"/dev/vda1", 0660, DEVICE_GID_DISK, "block partitions"},
	    {"/dev/vdb", 0660, DEVICE_GID_DISK, "second raw block device"},
	    {"/dev/sda", 0660, DEVICE_GID_DISK, "raw storage devices"},
	    {"/dev/sda1", 0660, DEVICE_GID_DISK, "storage partitions"},
	    {"/dev/mmcblk0", 0660, DEVICE_GID_DISK, "raw MMC devices"},
	};
	struct stat st;
	test_usb_nodes();
	ktest_check(stat("/dev/hbtp_input", &st) < 0 && errno == ENOENT,
		    "the private HBTP device node is absent");
	for (unsigned int index = 0; index < sizeof(nodes) / sizeof(*nodes); index++) {
		if (stat(nodes[index].path, &st) && errno == ENOENT) {
			printf("  skip: %s absent; corresponding synthetic selftest required\n",
			       nodes[index].path);
			continue;
		}
		ktest_check(!stat(nodes[index].path, &st) && st.st_uid == 0 &&
				st.st_gid == nodes[index].gid &&
				(st.st_mode & 0777) == nodes[index].mode,
			    nodes[index].description);
		ktest_check(unprivileged_denied(nodes[index].path, O_RDONLY, 0),
			    "unprivileged device read is denied");
		ktest_check(unprivileged_denied(nodes[index].path, O_WRONLY, 0),
			    "unprivileged device write is denied");
		if (nodes[index].gid == DEVICE_GID_DISK) {
			int access = disk_group_access(nodes[index].path);

			ktest_check(access != 0, access == 1 ?
				    "disk group can read the read-only device" :
				    "disk group can read and write the raw device");
		}
	}
	if (!stat("/dev/input/event0", &st))
		ktest_check(group_allowed("/dev/input/event0", O_RDWR, DEVICE_GID_INPUT),
			    "the input group can open input events");
	if (!stat("/dev/fuse", &st))
		ktest_check(st.st_uid == 0 && st.st_gid == 0 && (st.st_mode & 0777) == 0666,
			    "FUSE retains its Linux-compatible permissions");
	char groups[1024];
	int fd = open("/etc/group", O_RDONLY);
	ssize_t count = fd < 0 ? -1 : read(fd, groups, sizeof(groups) - 1);
	if (fd >= 0)
		close(fd);
	if (count >= 0)
		groups[count] = 0;
	ktest_check(count >= 0 &&
			strstr(groups, "disk:x:" DEVICE_GROUP_STRING(DEVICE_GID_DISK) ":") &&
			strstr(groups, "fastrpc:x:" DEVICE_GROUP_STRING(DEVICE_GID_FASTRPC) ":") &&
			strstr(groups, "input:x:" DEVICE_GROUP_STRING(DEVICE_GID_INPUT) ":"),
		    "device ownership matches the published group identities");
}
KTEST_ACCESS(devnode_access, "access-devnode", test_access_devnode);
