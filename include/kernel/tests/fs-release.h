/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_FS_RELEASE_H
#define KERNEL_TESTS_FS_RELEASE_H
#include<kernel/fs/filesystem.h>

/*
 * Drops a test's last reference to a volume and waits for its release, which
 * may be deferred to a worker. A release which stays pending is finished by
 * losing the medium of the disk in fs->source. False when it is still not
 * done: the volume keeps using the disk, which must not be freed.
 */
extern bool selftest_filesystem_release(filesystem*fs);

#endif
