/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "iio-permission-test"
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/driver.h>
#include <kernel/fs/filesystem.h>
#include <kernel/sensors/iio.h>
#include <kernel/task/perm.h>
#include <kernel/tests/selftest.h>

static int iio_test_read(iio_device *device, const iio_channel *channel,
			 int *value, int *value2, long mask)
{
	(void)device; (void)channel; (void)value; (void)value2; (void)mask;
	return 0;
}

static int iio_permission_selftest(void)
{
	static const iio_info info = {.read_raw = iio_test_read};
	static const iio_channel channel = {.type = IIO_CHAN_TEMP};
	perm_cred cred = {.uid = 1000, .gid = 1000};
	security_subject_capture(NULL,&cred.security);
	device *dev = zalloc(sizeof(*dev));
	iio_device sensor = {.name = "iio-permission-selftest", .dev = dev,
			     .info = &info, .channels = &channel, .num_channels = 1};
	file *node = NULL;
	file_perm perm;
	char path[40];
	bool valid;
	int result;

	if (!dev)
		return ENOMEM;
	result = iio_device_register(&sensor);
	if (result) {
		free(dev);
		return result;
	}
	snprintf(path, sizeof(path), "/dev/iio:device%u", sensor.index);
	valid = file_open(NULL, &node, path, FILE_PATH) == 0;
	if (valid) {
		valid = file_get_perm(node, &perm) == 0;
		if (valid) {
			valid = !perm.uid && !perm.gid && (perm.mode & 0777) == 0600;
			file_perm_fini(&perm);
		}
		valid = valid && file_permission_cred(node, &cred, PERM_READ) == EACCES &&
			file_permission_cred(node, &cred, PERM_WRITE) == EACCES;
		file_unref(node);
	}
	result = iio_device_unregister(&sensor);
	free(dev);
	return result ? result : valid ? 0 : EACCES;
}

REGISTER_DRIVER_SELFTEST(iio_permission, "iio-permission",
			 "IIO device node permissions", iio_permission_selftest, SELFTEST_DEFAULT);
