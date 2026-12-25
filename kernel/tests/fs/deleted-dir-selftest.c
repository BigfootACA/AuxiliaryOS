// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../../fs/core/fs.h"
#include <kernel/tests/selftest.h>
#include <kernel/core/log.h>
#include <errno.h>

static unsigned int passed, failed;

static bool check(bool success, const char *description)
{
	if (success)
		passed++;
	else
		failed++, log_error("FAIL: %s", description);
	return success;
}

/* Every way to add an entry answers ENOENT to a handle on a removed directory. */
static void takes_nothing(file *dir, file *source)
{
	file *out = NULL;

	check(file_create(dir, &out, "f", FILE_RW, 0600) == ENOENT, "create in a removed directory");
	file_unref(out), out = NULL;
	/* openat(dirfd, O_CREAT) */
	check(file_open(dir, &out, "c", FILE_CREATE | FILE_RW) == ENOENT, "open with create in one");
	file_unref(out), out = NULL;
	check(file_create_owner(dir, &out, "o", FILE_RW, 0600, 0, 0) == ENOENT, "create with an owner in one");
	file_unref(out), out = NULL;
	check(file_mkdir(dir, &out, "d", 0700) == ENOENT, "mkdir in one");
	file_unref(out), out = NULL;
	/* A filesystem without special nodes says so for any directory. */
	check(file_mknod(dir, &out, "p", FILE_PIPE, 0600, 0) == (dir->fs->drv->fs_mknod ? ENOENT : ENOTSUP),
	      "mknod in one");
	file_unref(out), out = NULL;
	check(file_symlink(dir, &out, "s", "target") == ENOENT, "symlink in one");
	file_unref(out);
	check(file_link(source, dir, "l") == ENOENT, "link into one");
	check(file_rename(source, dir, "r") == ENOENT, "rename into one");
}

/* A move replaces an empty directory of the same name, where the filesystem lets it. */
static void replaced_by_move(file *root, file *source)
{
	file *src = NULL, *into = NULL, *old = NULL;

	if (check(!file_mkdir(root, &src, "src", 0700) && !file_mkdir(root, &into, "into", 0700) &&
			  !file_mkdir(into, &old, "src", 0700),
		  "make a directory and another one to move it onto")) {
		int r = file_move(src, into);

		if (!r)
			takes_nothing(old, source);
		else
			check(r == EEXIST || r == ENOTSUP, "a filesystem which keeps the target says so");
	}
	file_unref(old);
	file_unref(into);
	file_unref(src);
}

/* Also run by filesystems that need a disk of their own, on their root. Returns the number of failures. */
extern unsigned selftest_removed_dir(file *root);
unsigned selftest_removed_dir(file *root)
{
	file *source = NULL, *dir = NULL, *other = NULL, *again = NULL, *moved = NULL, *inside = NULL;
	unsigned before = failed;

	if (!check(!file_create(root, &source, "source", FILE_RW, 0600) && !file_mkdir(root, &dir, "dir", 0700) &&
			   !file_open(root, &other, "dir", FILE_READ),
		   "make a file, and a directory opened twice"))
		goto out;
	if (!check(!file_remove(dir), "remove the directory"))
		goto out;
	takes_nothing(dir, source);
	takes_nothing(other, source);
	/* The inode number may be the removed one's. */
	if (!check(!file_mkdir(root, &again, "dir", 0700), "make a directory of the same name"))
		goto out;
	check(!file_create(again, &inside, "f", FILE_RW, 0600), "which takes entries");
	check(!inside || !file_remove(inside), "and gives them up");
	file_unref(inside), inside = NULL;
	takes_nothing(dir, source);

	if (!check(!file_mkdir(root, &moved, "moved", 0700) && !file_rename(moved, root, "dir"),
		   "rename a directory over an empty one"))
		goto out;
	takes_nothing(again, source);
	check(!file_create(moved, &inside, "f", FILE_RW, 0600), "the renamed directory takes entries");
	check(!inside || !file_remove(inside), "and gives them up");
	check(!file_remove(moved), "remove it");
	takes_nothing(moved, source);
	replaced_by_move(root, source);
	check(!file_remove(source), "remove the file, which never moved");
out:
	file_unref(inside);
	file_unref(moved);
	file_unref(again);
	file_unref(other);
	file_unref(dir);
	file_unref(source);
	return failed - before;
}

static bool fail_inode;
static void *(*real_inode_get)(file *fo);

static void *failing_inode_get(file *fo)
{
	return fail_inode ? NULL : real_inode_get(fo);
}

/* A handle without an inode, whose directory cannot get one: it stays rather than go unmarked. */
static void removal_needs_the_inode(file *root)
{
	file *dir = NULL, *again = NULL;
	fs_driver *drv = root->fs->drv;

	/* Made by the driver alone, so that no inode of it exists yet. */
	if (!check(!drv->fs_create(root, &dir, "unmarked", FILE_DIR | FILE_READ, 0700) && !dir->f_inode,
		   "make a directory without an inode"))
		goto out;
	fail_inode = true;
	check(file_remove(dir) == ENOMEM, "a directory without its inode is not removed");
	fail_inode = false;
	check(!file_open(root, &again, "unmarked", FILE_READ), "and is still there");
	check(!file_remove(dir), "and goes once it can have one");
	file_unref(again), again = NULL;
	check(file_create(dir, &again, "f", FILE_RW, 0600) == ENOENT, "and takes nothing afterwards");
out:
	fail_inode = false;
	file_unref(again);
	file_unref(dir);
}

/* Without fs_open_inode, as on f2fs, a handle opened before the removal still learns of it. */
static void old_handle_knows(file *root)
{
	file *dir = NULL, *old = NULL, *inside = NULL;

	if (check(!file_mkdir(root, &dir, "stale", 0700) && !file_open_private(root, &old, "stale", FILE_READ, 0),
		  "open a directory twice")) {
		check(!file_remove(dir), "remove it through one handle");
		check(file_create(old, &inside, "f", FILE_RW, 0600) == ENOENT, "the other takes nothing either");
	}
	file_unref(inside);
	file_unref(old);
	file_unref(dir);
}

static int deleted_dir_selftest(void)
{
	static fs_driver test_drv;
	filesystem *fs = filesystem_new();
	file *root = file_new();
	int r = ENOMEM;

	passed = failed = 0;
	if (!fs || !root) {
		filesystem_unref(fs);
		goto out;
	}
	root->fs = fs;
	root->type = FILE_FOLDER;
	root->flags = FILE_READ;
	fs->anonymous = true;
	fs->drv = fs_driver_lookup("tmpfs");
	r = fs->drv ? fs->drv->fs_mount(fs, root) : ENODEV;
	if (!r) {
		selftest_removed_dir(root);
		/* The same filesystem, with inode allocation that can be made to fail. */
		test_drv = *fs->drv;
		real_inode_get = test_drv.fs_inode_get;
		test_drv.fs_inode_get = failing_inode_get;
		fs->drv = &test_drv;
		removal_needs_the_inode(root);
		test_drv.fs_open_inode = NULL;
		old_handle_knows(root);
	}
out:
	if (r)
		failed++;
	file_unref(root);
	log_info("deleted directory self test done: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(deleted_dir, "deleted-dir", "removed directories take no entries",
			 deleted_dir_selftest, SELFTEST_DEFAULT);
