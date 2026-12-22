/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "fs-core-selftest-private.h"
#include<kernel/task/fs.h>

static int fs_self_test(void){
	/* The mount tests move root and cwd about: they get a context of their own. */
	task*self=task_current();
	fs_context*saved=task_fs_get(self),*scratch=saved?fs_context_clone(saved):NULL;
	if(!scratch){
		fs_context_put(saved);
		return ENOMEM;
	}
	(void)task_fs_install(self,scratch);
	passed=0,failed=0;
	log_debug("=== filesystem self test start ===");
	fs_driver_dump();
	test_path();
	test_resolve();
	test_flags();
	test_sync_ranges();
	test_ioctl_result();
	test_read();
	test_read_all();
	test_readdir();
	test_open_link_errors();
	test_non_mount_eagain();
	test_map();
#ifdef CONFIG_MODULE_SELFTEST
	test_module_restart();
#endif
	test_mount();
	test_cross_mount_failure();
	test_empty_handle_close();
	test_mount_reference_accounting();
	test_mount_alias_reference_ledger();
	test_mount_move_rollback();
	test_recursive_bind_self_copy();
	test_umount_detach_race();
	test_bind_isolation();
	test_chroot_bind_alias_parent();
	test_shared_folder();
	test_refcount();
	test_context_clone();
	test_private_mount_boundary();
	test_tmpfs();
	test_tmpfs_rename_cycle();
	test_tmpfs_remove_race();
	test_tmpfs_size_limit();
	test_tmpfs_unlink_cases();
	test_tmpfs_accounting();
	test_tmpfs_large();
	test_tmpfs_many();
	test_tmpfs_large_dir();
	test_tmpfs_wide_offset();
	test_zipfs();
	test_special_nodes();
	check(pty_selftest()==0,"Unix98 PTY data flow and hangup semantics");
	test_initramfs();
	check(fat_selftest()==0,"FAT12/FAT16/FAT32 image regressions");
	filesystem_dump_mounts();
	log_info(
		"=== filesystem self test done: %"FMT_S" passed, %"FMT_S" failed ===",
		passed,failed
	);
	(void)task_fs_install(self,saved);
	return failed?EIO:0;
}

REGISTER_SELFTEST(filesystem,"filesystem","fs_selftest","filesystem self test",fs_self_test,SELFTEST_DEFAULT);
