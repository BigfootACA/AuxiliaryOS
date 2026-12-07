// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "vfs-perm-test"
#include <defines.h>
#include <errno.h>
#include <stdbool.h>
#include <string.h>
#include <kernel/core/log.h>
#include <kernel/fs/filesystem.h>
#include <kernel/task/exec.h>
#include <kernel/tests/selftest.h>
#include <sys/mount.h>
#include <sys/stat.h>

static unsigned int passed, failed;

static void check(bool success, const char *description)
{
	if (success) {
		passed++;
	} else {
		failed++;
		log_error("FAIL: %s", description);
	}
}

struct vfs_perm_fixture {
	file *mount;
	bool mounted;
};

static bool fixture_open(struct vfs_perm_fixture *fixture)
{
	int result;

	if (!fixture)
		return false;
	memzero(fixture, sizeof(*fixture));
	result = file_mkdir(filesystem_get_root(), &fixture->mount,
				    "vfs-perm-selftest", 0755);
	if (result)
		return false;
	result = filesystem_mount(fixture->mount, "tmpfs",
					  "vfs-perm-selftest", NULL, NULL);
	if (result) {
		file_unref(fixture->mount);
		fixture->mount = NULL;
		return false;
	}
	fixture->mounted = true;
	return true;
}

static void fixture_close(struct vfs_perm_fixture *fixture)
{
	if (!fixture)
		return;
	if (fixture->mounted) {
		(void)filesystem_umount(fixture->mount);
		fixture->mounted = false;
	}
	if (fixture->mount) {
		(void)file_remove(fixture->mount);
		file_unref(fixture->mount);
		fixture->mount = NULL;
	}
}

static bool nosuid_setuid;

static int nosuid_probe(file *file)
{
	return file && file->type == FILE_NORMAL &&
		!strcmp(file->name, "setid-image") ? 0 : ENOEXEC;
}

static int nosuid_prepare(exec_loader *loader, const exec_request *request,
				  exec_image *image)
{
	(void)loader;
	(void)request;
	nosuid_setuid = image->set_uid;
	return SETERR(EAGAIN);
}

REGISTER_EXEC_HANDLER(vfs_perm_nosuid) {
	.name = "vfs-perm-nosuid",
	.file_access = EXEC_FILE_EXECUTABLE,
	.probe = nosuid_probe,
	.prepare = nosuid_prepare,
};

static void test_nosuid_remount(void)
{
	struct vfs_perm_fixture fixture = { 0 };
	file *image = NULL;
	exec_image prepared = { 0 };
	exec_request request = {
		.path = "/vfs-perm-selftest/setid-image",
		.format = "vfs-perm-nosuid",
	};
	int result;

	if (!fixture_open(&fixture)) {
		check(false, "create the nosuid remount fixture");
		return;
	}
	check(!file_create(fixture.mount, &image, "setid-image",
				  FILE_RW | FILE_EXEC, 0755),
		"create a set-id executable on the test mount");
	if (image) {
		check(!file_chmod(image, 04755), "set the executable set-id bit");
		file_unref(image);
		image = NULL;
	}
	check(!file_open(fixture.mount, &image, "setid-image", FILE_ROX),
		"reopen the set-id executable for inspection");
	if (!image)
		goto out;
	nosuid_setuid = false;
	result = exec_image_prepare_request(&request, &prepared);
	check(result == EAGAIN && nosuid_setuid,
		"a writable mount applies set-id credentials during exec preparation");
	exec_image_discard(&prepared);
	check(!filesystem_remount(fixture.mount, MS_REMOUNT | MS_NOSUID),
		"remount the executable mount nosuid");
	check(file_mount_flags(image) & MS_NOSUID,
		"the executable handle observes the effective nosuid remount");
	nosuid_setuid = true;
	result = exec_image_prepare_request(&request, &prepared);
	check(result == EAGAIN && !nosuid_setuid,
		"a nosuid remount suppresses set-id credentials during exec preparation");
	exec_image_discard(&prepared);
out:
	if (image) {
		(void)file_remove(image);
		file_unref(image);
	}
	fixture_close(&fixture);
}

static int vfs_perm_selftest(void)
{
	passed = 0;
	failed = 0;
	test_nosuid_remount();
	log_info("vfs permission self test done: %u passed, %u failed",
		 passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(vfs_perm, "vfs-perm",
	"VFS permission and mount policy self test", vfs_perm_selftest,
	SELFTEST_DEFAULT);
