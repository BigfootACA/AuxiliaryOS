// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../../fs/tmpfs/tmpfs/tmpfs-private.h"
#include <kernel/tests/selftest.h>
#include <kernel/mm/writeback.h>

static unsigned int passed, failed;

static bool check(bool success, const char *description)
{
	if (success)
		passed++;
	else
		failed++, log_error("FAIL: %s", description);
	return success;
}

/* References the handles and their inodes hold, beside the one of each name. */
static bool link_refs(file *a, file *b, int names)
{
	tmpfs_node *n = tmpfs_file_node(a);

	return n->names == (unsigned int)names &&
	       __atomic_load_n(&n->refcnt, __ATOMIC_ACQUIRE) ==
		       names + 2 + !!(a->f_inode || b->f_inode);
}

static void link_handles(file *root)
{
	tmpfs_super *sb = tmpfs_file_super(root);
	size_t nodes = sb->nodes;
	file *a = NULL, *b = NULL, *again = NULL;

	if (!check(!file_create(root, &a, "a", FILE_RW, 0600) && !file_link(a, root, "b") &&
			   !file_lookup(root, &b, "b", FILE_RW) &&
			   tmpfs_file_node(a) == tmpfs_file_node(b) && link_refs(a, b, 2),
		   "each name holds one reference on the node"))
		goto out;
	check(sb->nodes == nodes + 2, "and counts against the node limit");
	bool removed = !file_lookup(root, &again, "a", FILE_RW) && !file_remove(again);

	file_unref(again);
	check(removed && file_remove(a) == ENOENT && link_refs(b, a, 1),
	      "a handle whose name went does not remove the other one");
	check(file_rename(a, root, "c") == ENOENT && link_refs(b, a, 1),
	      "nor does it rename the other one");
	check(!file_remove(b) && link_refs(b, a, 0) && sb->nodes == nodes &&
		      file_remove(b) == ENOENT,
	      "the last name leaves only the handles");
	check(file_link(b, root, "c") == ENOENT && link_refs(b, a, 0) && sb->nodes == nodes,
	      "a file without a name does not get a new one");
out:
	file_unref(a);
	file_unref(b);
}

static void link_limit(file *root)
{
	tmpfs_super *sb = tmpfs_file_super(root);
	size_t limit = sb->nodes_limit;
	file *a = NULL, *dir = NULL;

	if (!check(!file_create(root, &a, "a", FILE_RW, 0600) && !file_mkdir(root, &dir, "dir", 0700),
		   "create a file and a directory"))
		goto out;
	sb->nodes_limit = sb->nodes;
	check(file_link(a, root, "b") == ENOSPC && file_link(a, root, "a") == EEXIST &&
		      tmpfs_file_node(a)->names == 1,
	      "a link needs room for a name, which a duplicate does not get to");
	sb->nodes_limit = limit;
	check(!file_remove(dir) && file_link(a, dir, "b") == ENOENT && tmpfs_file_node(a)->names == 1,
	      "a removed directory takes no link");
	check(!file_remove(a), "remove the file");
out:
	file_unref(dir);
	file_unref(a);
}

/* The tree goes with two names of one file in different directories, and a handle on it. */
static void link_teardown(file *root, file **held)
{
	file *dir = NULL;

	check(!file_mkdir(root, &dir, "dir", 0700) && !file_create(dir, held, "a", FILE_RW, 0600) &&
		      !file_link(*held, root, "b") && !file_pwrite(*held, 0, "kept", 5) &&
		      tmpfs_file_node(*held)->names == 2,
	      "leave a file with two names behind");
	file_unref(dir);
}

static int tmpfs_link_selftest(void)
{
	filesystem *fs = filesystem_new();
	file *root = file_new(), *held = NULL;
	tmpfs_super *sb = NULL;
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
	if (r)
		goto out;
	link_handles(root);
	link_limit(root);
	link_teardown(root, &held);
	(void)writeback_global_sync_scope(fs);
	sb = tmpfs_file_super(root);
	tmpfs_super_ref(sb);
out:
	if (r)
		failed++;
	file_unref(held);
	file_unref(root);
	if (sb) {
		selftest_wait_while(__atomic_load_n(&sb->refs, __ATOMIC_ACQUIRE) > 1)
			task_yield();
		check(!sb->bytes && __atomic_load_n(&sb->refs, __ATOMIC_ACQUIRE) == 1,
		      "a filesystem that goes away frees it once");
		tmpfs_super_unref(sb);
	}
	log_info("tmpfs link self test done: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(tmpfs_link, "tmpfs-link",
			 "tmpfs hard links",
			 tmpfs_link_selftest, SELFTEST_DEFAULT);
