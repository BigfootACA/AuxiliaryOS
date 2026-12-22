/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_FS_CORE_SELFTEST_PRIVATE_H
#define KERNEL_TESTS_FS_CORE_SELFTEST_PRIVATE_H

#include "../../../fs/core/fs.h"
#include <kernel/core/driver.h>
#include <kernel/fs/fat.h>
#include <kernel/tests/selftest.h>
#include <kernel/tty/serial.h>
#include <kernel/tty/tty.h>

extern size_t fs_passed;
extern size_t fs_failed;
extern void fs_check(bool ok,const char*what);
#define passed fs_passed
#define failed fs_failed
#define check fs_check
extern void test_flags(void);
extern void test_sync_ranges(void);
extern void test_initramfs(void);
extern void test_ioctl_result(void);
extern void test_map(void);
extern void test_empty_handle_close(void);
extern void test_mount_alias_reference_ledger(void);
extern void test_mount(void);
extern void test_mount_move_rollback(void);
extern void test_mount_reference_accounting(void);
extern void test_filesystem_move_review(file*d);
extern void test_mount_detach_review(file*d);
extern void test_umount_detach_race(void);
extern void test_bind_isolation(void);
extern void test_context_clone(void);
extern void test_chroot_bind_alias_parent(void);
extern void test_cross_mount_failure(void);
extern void test_open_link_errors(void);
extern void test_non_mount_eagain(void);
extern void test_path(void);
extern void test_read(void);
extern void test_read_all(void);
extern void test_readdir(void);
extern void test_recursive_bind_self_copy(void);
extern void test_refcount(void);
extern void test_resolve(void);
extern void test_shared_folder(void);
extern void test_special_nodes(void);
extern void test_tmpfs(void);
extern void test_private_mount_boundary(void);
extern void test_tmpfs_rename_cycle(void);
extern void test_tmpfs_remove_race(void);
extern void test_tmpfs_size_limit(void);
extern void test_tmpfs_unlink_cases(void);
extern void test_tmpfs_accounting(void);
extern void test_tmpfs_large(void);
extern void test_tmpfs_large_dir(void);
extern void test_tmpfs_many(void);
extern void test_tmpfs_wide_offset(void);
extern void test_zipfs(void);
#ifdef CONFIG_MODULE_SELFTEST
extern void test_module_restart(void);
#endif

#endif
