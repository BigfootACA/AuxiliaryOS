// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../../fs/tmpfs/tmpfs/tmpfs-private.h"
#include <kernel/tests/selftest.h>
#include <kernel/mm/writeback.h>
#include <stdio.h>

#define TMPFS_OFFSET_FILES 200

static unsigned int passed, failed;

static bool check(bool success, const char *description)
{
	if (success)
		passed++;
	else
		failed++, log_error("FAIL: %s", description);
	return success;
}

static bool offset_create(file *root, unsigned int first, unsigned int end)
{
	bool ok = true;

	for (unsigned int i = first; i < end && ok; i++) {
		file *fo = NULL;
		char name[16];

		snprintf(name, sizeof(name), "%u", i);
		ok = !file_create(root, &fo, name, FILE_RW, 0600);
		file_unref(fo);
	}
	return ok;
}

static bool offset_remove(file *root, unsigned int id)
{
	file *fo = NULL;
	char name[16];

	snprintf(name, sizeof(name), "%u", id);
	bool ok = !file_lookup(root, &fo, name, FILE_READ)&& !file_remove(fo);

	file_unref(fo);
	return ok;
}

/* Remove every entry as it is listed; all of them have to turn up once. */
static bool offset_drain(file *root, unsigned int count)
{
	static uint8_t seen[TMPFS_OFFSET_FILES];
	char name[FILE_NAME_MAX];
	size_t pos = 0, last = 0;
	bool ok = true;

	memzero(seen, sizeof(seen));
	for (unsigned int i = 0; i < count && ok; i++) {
		ok = !file_readdir(root, &pos, name, sizeof(name));
		if (!ok)
			break;
		unsigned int id = (unsigned int)strtoul(name, NULL, 10);

		ok = pos > last && pos <= INT32_MAX && id < count && !seen[id]++ &&
		     offset_remove(root, id);
		last = pos;
	}
	return ok && file_readdir(root, &pos, name, sizeof(name)) == ENOENT &&
	       !tmpfs_file_node(root)->children;
}

static void offset_wrap(file *root)
{
	tmpfs_node *dir = tmpfs_file_node(root);

	if (!check(offset_create(root, 0, 100), "create entries at low offsets"))
		return;
	dir->next_offset = TMPFS_OFFSET_MAX - 20;
	check(offset_create(root, 100, TMPFS_OFFSET_FILES) && dir->offset_wrapped,
	      "offsets wrap instead of leaving a 32-bit off_t");
	check(dir->indexed && dir->child_count == TMPFS_OFFSET_FILES,
	      "a wrapped offset never takes one still in use");
	check(offset_drain(root, TMPFS_OFFSET_FILES),
	      "a directory drains in one pass after its offsets wrapped");
}

#ifdef CONFIG_FULL_SELFTEST
static void offset_no_memory(file *root)
{
	tmpfs_node *dir = tmpfs_file_node(root);

	if (!check(offset_create(root, 0, 80) && dir->indexed, "index a directory"))
		return;
	dir->offsets.test_fail_node = true;
	check(offset_create(root, 80, 160), "entries are created without memory for the index");
	check(!dir->indexed && !dir->offsets.root, "the directory falls back to a scan");
	check(offset_drain(root, 160), "a directory without an index drains in one pass");
	dir->offsets.test_fail_node = false;
	check(offset_create(root, 0, 80) && dir->indexed, "the index returns with memory");
	check(offset_drain(root, 80) && !dir->offsets.root, "an emptied directory frees its index");
}
#endif

static int tmpfs_offset_selftest(void)
{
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
	if (r)
		goto out;
	offset_wrap(root);
#ifdef CONFIG_FULL_SELFTEST
	offset_no_memory(root);
#endif
	(void)writeback_global_sync_scope(fs);
out:
	if (r)
		failed++;
	file_unref(root);
	log_info("tmpfs offset self test done: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(tmpfs_offset, "tmpfs-offset",
			 "tmpfs directory positions",
			 tmpfs_offset_selftest, SELFTEST_DEFAULT);
