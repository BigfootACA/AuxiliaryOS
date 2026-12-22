/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_FS_RELEASE_H
#define KERNEL_TESTS_FS_RELEASE_H
#include<kernel/fs/filesystem.h>

/*
 * Drops a test's last reference to a volume and waits for its release, which
 * may be deferred to a worker. False when it is not done: the volume keeps
 * using the disk in fs->source, which must not be freed.
 */
extern bool selftest_filesystem_release(filesystem*fs);
/*
 * For a volume the test broke on purpose, so that it cannot be written back:
 * a release which stays pending is finished by taking the disk away.
 */
extern bool selftest_filesystem_release_broken(filesystem*fs);

#endif
