// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "efi-sdboot-test"
#include <defines.h>
#include <errno.h>
#include <kernel/core/log.h>
#include <kernel/fs/filesystem.h>
#include <kernel/task/exec.h>
#include <kernel/task/handoff.h>
#include <kernel/task/task.h>
#include <kernel/tests/selftest.h>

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

static int sdboot_selftest(void)
{
	static const char path[] = "/EFI/systemd/systemd-bootaa64.efi";
	task *child, *pin;
	file *binary = NULL;
	int code = -1;

	passed = 0;
	failed = 0;
	if (file_open(NULL, &binary, path, FILE_ROX) != 0) {
		log_info("EFI systemd-boot fixture unavailable");
		return ENODEV;
	}
	file_unref(binary);
	child = user_task_create("efi-sdboot", path);
	check(child, "create an EFI task for the unmodified loader");
	if (!child)
		goto done;
	pin = task_get(child);
	if (task_start(child)) {
		check(false, "start the unmodified loader");
		user_task_discard(child);
		task_put(pin);
		goto done;
	}
	if (!task_join_handoff(child, &code))
		check(false, "loader returned before Linux took over");
	task_put(pin);
done:
	log_info("EFI systemd-boot self test done: %u passed, %u failed",
		 passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(efi_sdboot, "efi-sdboot",
			 "unmodified systemd-boot compatibility",
			 sdboot_selftest, SELFTEST_ALLOW_ENODEV);
