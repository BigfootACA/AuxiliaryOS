// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../../fs/tmpfs/tmpfs/tmpfs-private.h"
#include <kernel/task/task.h>
#include <kernel/tests/selftest.h>
#include <kernel/mm/writeback.h>

#define TMPFS_WORKERS 4
#define TMPFS_ITERATIONS 2048

struct tmpfs_lifetime_test {
	file *root, *anchor;
	task *workers[TMPFS_WORKERS];
	unsigned int go, lookups, mounts;
};

static int tmpfs_lifetime_worker(void *context)
{
	struct tmpfs_lifetime_test *test = context;
	filesystem *fs = test->root->fs;
	static const char content[] = "shared inode";

	while (!__atomic_load_n(&test->go, __ATOMIC_ACQUIRE))
		task_msleep(1);
	for (unsigned int i = 0; i < TMPFS_ITERATIONS; i++) {
		file *handle = NULL, *mount;
		char bytes[sizeof(content)];
		int r = file_lookup(test->root, &handle, "shared", FILE_READ);

		if (r)
			return r;
		bool valid = handle->userdata == test->anchor->userdata &&
			     !file_pread(handle, 0, bytes, sizeof(bytes)) &&
			     !memcmp(bytes, content, sizeof(bytes));
		file_unref(handle);
		if (!valid)
			return EIO;
		__atomic_add_fetch(&test->lookups, 1, __ATOMIC_RELAXED);
		mount = file_new();
		if (!mount)
			return ENOMEM;
		mount->fs = filesystem_ref(fs);
		mount->type = FILE_FOLDER;
		r = fs->drv->fs_mount(fs, mount);
		valid = !r && mount->userdata == test->root->userdata;
		file_unref(mount);
		if (!valid)
			return r ? r : EIO;
		__atomic_add_fetch(&test->mounts, 1, __ATOMIC_RELAXED);
	}
	return 0;
}

static int tmpfs_lifetime_selftest(void)
{
	struct tmpfs_lifetime_test *test = zalloc(sizeof(*test));
	filesystem *fs;
	unsigned int started = 0;
	int r = 0;

	if (!test)
		return ENOMEM;
	fs = filesystem_new();
	test->root = file_new();
	if (!fs || !test->root) {
		filesystem_unref(fs);
		r = ENOMEM;
		goto out;
	}
	test->root->fs = fs;
	test->root->type = FILE_FOLDER;
	test->root->flags = FILE_READ;
	fs->anonymous = true;
	fs->drv = fs_driver_lookup("tmpfs");
	if (!fs->drv) {
		r = ENODEV;
		goto out;
	}
	r = fs->drv->fs_mount(fs, test->root);
	if (!r)
		r = file_create(test->root, &test->anchor, "shared", FILE_RW,
				0600);
	if (!r)
		r = file_pwrite(test->anchor, 0, "shared inode",
				sizeof("shared inode"));
	if (r)
		goto out;
	for (; started < TMPFS_WORKERS; started++) {
		task *worker = task_create_kernel_ex(
			"tmpfs-reference", tmpfs_lifetime_worker, test,
			TASK_PRIORITY_DEFAULT, false);

		if (!worker) {
			r = ENOMEM;
			break;
		}
		test->workers[started] = worker;
		r = task_start(worker);
		if (r) {
			task_free(worker);
			test->workers[started] = NULL;
			break;
		}
	}
	__atomic_store_n(&test->go, 1, __ATOMIC_RELEASE);
	for (unsigned int i = 0; i < started; i++) {
		int result = 0, joined = task_join(test->workers[i], &result);

		if (joined)
			return joined;
		if (!r && result)
			r = result;
	}
	/* One reference from the tree, one from the handle and one from its inode. */
	int root_refs = __atomic_load_n(&tmpfs_file_node(test->root)->refcnt,
					__ATOMIC_ACQUIRE);
	int anchor_refs = __atomic_load_n(&tmpfs_file_node(test->anchor)->refcnt,
					  __ATOMIC_ACQUIRE);
	int root_expected = 2 + !!test->root->f_inode;
	int anchor_expected = 2 + !!test->anchor->f_inode;

	if (root_refs != root_expected || anchor_refs != anchor_expected)
		log_error("tmpfs references: root %d of %d, file %d of %d",
			  root_refs, root_expected, anchor_refs, anchor_expected);
	if (!r && (test->lookups != TMPFS_WORKERS * TMPFS_ITERATIONS ||
		   test->mounts != TMPFS_WORKERS * TMPFS_ITERATIONS ||
		   root_refs != root_expected || anchor_refs != anchor_expected))
		r = EIO;
out:
	log_info(
		"tmpfs lifetime self test done: %u lookups, %u mounts, %u failures",
		test->lookups, test->mounts, r ? 1 : 0);
	if(test->root&&test->root->fs)
		(void)writeback_global_sync_scope(test->root->fs);
	file_unref(test->anchor);
	file_unref(test->root);
	free(test);
	return r;
}

REGISTER_DRIVER_SELFTEST(tmpfs_lifetime, "tmpfs-lifetime",
			 "concurrent tmpfs inode references",
			 tmpfs_lifetime_selftest, SELFTEST_DEFAULT);
