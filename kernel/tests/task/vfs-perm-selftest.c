// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "vfs-perm-test"
#include <defines.h>
#include <errno.h>
#include <stdbool.h>
#include <string.h>
#include <kernel/core/irq.h>
#include <kernel/core/log.h>
#include <kernel/fs/filesystem.h>
#include <kernel/fs/perm.h>
#include <kernel/mm/memory.h>
#include <kernel/mm/vma.h>
#include <kernel/task/exec.h>
#include <kernel/task/fd.h>
#include <kernel/ns/capable.h>
#include <kernel/task/syscall.h>
#include <kernel/task/task.h>
#include <kernel/tests/selftest.h>
#include <fcntl.h>
#include <sys/mount.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <time.h>

#ifndef UTIME_OMIT
#define UTIME_OMIT 0x3ffffffe
#endif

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

struct vfs_perm_fixture {
	file *mount;
	bool mounted;
	char path[FILE_PATH_MAX];
};

static bool fixture_open(struct vfs_perm_fixture *fixture, const char *name)
{
	int result;

	if (!fixture)
		return false;
	memzero(fixture, sizeof(*fixture));
	result = file_mkdir(filesystem_get_root(), &fixture->mount, name, 0755);
	if (result)
		return false;
	result = filesystem_mount(fixture->mount, "tmpfs", name, NULL, NULL);
	if (result) {
		file_unref(fixture->mount);
		fixture->mount = NULL;
		return false;
	}
	fixture->mounted = true;
	if (!file_get_path(fixture->mount, fixture->path, sizeof(fixture->path))) {
		(void)filesystem_umount(fixture->mount);
		fixture->mounted = false;
		return false;
	}
	return true;
}

static void fixture_close(struct vfs_perm_fixture *fixture)
{
	if (!fixture)
		return;
	if (fixture->mounted) {
		(void)filesystem_umount(fixture->mount);
		fixture->mounted = false;
	}
	if (fixture->mount) {
		(void)file_remove(fixture->mount);
		file_unref(fixture->mount);
		fixture->mount = NULL;
	}
}

static void attach_mm(task *current, mm_struct *mm)
{
	uintn_t flags = irq_save();

	current->mm = mm;
	if (mm)
		mm_activate(mm);
	else
		mm_deactivate();
	irq_restore(flags);
}

static bool nosuid_setuid;

static int nosuid_probe(file *file)
{
	return file && file->type == FILE_NORMAL &&
		!strcmp(file->name, "setid-image") ? 0 : ENOEXEC;
}

static int nosuid_head(exec_loader *loader)
{
	(void)loader;
	return 0;
}

static int nosuid_prepare(exec_loader *loader, const exec_request *request,
				  exec_image *image)
{
	(void)loader;
	(void)request;
	nosuid_setuid = image->set_uid;
	return SETERR(EAGAIN);
}

REGISTER_EXEC_HANDLER(vfs_perm_nosuid) {
	.name = "vfs-perm-nosuid",
	.file_access = EXEC_FILE_EXECUTABLE,
	.probe = nosuid_probe,
	.load_head = nosuid_head,
	.prepare = nosuid_prepare,
};

static void test_nosuid_remount(void)
{
	struct vfs_perm_fixture fixture = { 0 };
	file *image = NULL;
	exec_image prepared = { 0 };
	char request_path[FILE_PATH_MAX];
	exec_request request = { .format = "vfs-perm-nosuid" };
	int result;

	if (!fixture_open(&fixture, "vfs-perm-selftest-exec")) {
		check(false, "create the nosuid remount fixture");
		return;
	}
	check(!file_create(fixture.mount, &image, "setid-image",
				  FILE_RW | FILE_EXEC, 0755),
		"create a set-id executable on the test mount");
	if (image) {
		check(!file_chmod(image, 04755), "set the executable set-id bit");
		file_unref(image);
		image = NULL;
	}
	check(!file_open(fixture.mount, &image, "setid-image", FILE_ROX),
		"reopen the set-id executable for inspection");
	if (!image)
		goto out;
	strlcpy(request_path, fixture.path, sizeof(request_path));
	strlcat(request_path, "/setid-image", sizeof(request_path));
	request.path = request_path;
	nosuid_setuid = false;
	result = exec_image_prepare_request(&request, &prepared);
	if (result != EAGAIN || !nosuid_setuid)
		log_error("nosuid writable prepare result=%d setuid=%d", result,
			  nosuid_setuid);
	check(result == EAGAIN && nosuid_setuid,
		"a writable mount applies set-id credentials during exec preparation");
	exec_image_discard(&prepared);
	check(!filesystem_remount(fixture.mount, MS_REMOUNT | MS_NOSUID),
		"remount the executable mount nosuid");
	check(file_mount_flags(image) & MS_NOSUID,
		"the executable handle observes the effective nosuid remount");
	nosuid_setuid = true;
	result = exec_image_prepare_request(&request, &prepared);
	if (result != EAGAIN || nosuid_setuid)
		log_error("nosuid remounted prepare result=%d setuid=%d", result,
			  nosuid_setuid);
	check(result == EAGAIN && !nosuid_setuid,
		"a nosuid remount suppresses set-id credentials during exec preparation");
	exec_image_discard(&prepared);
out:
	if (image) {
		(void)file_remove(image);
		file_unref(image);
	}
	fixture_close(&fixture);
}

static void test_shared_mapping_drops_privileges(void)
{
	struct vfs_perm_fixture fixture = { 0 };
	file *mapped = NULL, *protected = NULL;
	file_perm permissions;
	task *current = task_current();
	fd_table *saved_files = current ? current->files : NULL, *files = NULL;
	mm_struct *saved_mm = current ? current->mm : NULL, *mm = NULL;
	u32 saved_caps = current ? current->cap_effective : 0;
	uid_t saved_euid = current ? current->euid : 0;
	int mapped_fd = -1, protected_fd = -1, result;
	bool attached = false;

	if (!current || !fixture_open(&fixture, "vfs-perm-selftest-map")) {
		check(false, "create the shared mapping privilege fixture");
		return;
	}
	check(!file_create(fixture.mount, &mapped, "mapped-file",
				  FILE_RW, 06755),
		"create a set-id file for shared mmap");
	check(!file_create(fixture.mount, &protected, "mprotect-file",
				  FILE_RW, 06755),
		"create a set-id file for shared mprotect");
	if (!mapped || !protected) {
		check(false, "allocate the shared mapping privilege state");
		goto out;
	}
	files = fdtable_new();
	mm = mm_new();
	if (!files || !mm) {
		check(false, "allocate the shared mapping privilege state");
		goto out;
	}
	saved_files = current->files;
	saved_mm = current->mm;
	saved_euid = current->euid;
	saved_caps = current->cap_effective;
	current->files = files;
	attach_mm(current, mm_ref(mm));
	attached = true;
	current->euid = 1000;
	current->cap_effective = 0;
	mapped_fd = fd_install(file_ref(mapped), 0, 0);
	protected_fd = fd_install(file_ref(protected), 0, 0);
	if (mapped_fd < 0)
		result = mapped_fd;
	else
		result = syscall_dispatch(SYS_mmap, 0x3c000000, PAGE_SIZE,
					  PROT_READ | PROT_WRITE,
					  MAP_SHARED | MAP_FIXED, mapped_fd, 0);
	check(result == 0x3c000000,
		"shared writable mmap succeeds for a writable descriptor");
	memzero(&permissions, sizeof(permissions));
	check(!file_get_perm(mapped, &permissions) &&
		!(permissions.mode & (S_ISUID | S_ISGID)),
		"shared writable mmap drops set-id mode bits");
	file_perm_fini(&permissions);
	if (result == 0x3c000000)
		check(!syscall_dispatch(SYS_munmap, 0x3c000000, PAGE_SIZE,
					0, 0, 0, 0),
			"unmap the shared writable mapping");
	if (protected_fd < 0)
		result = protected_fd;
	else
		result = syscall_dispatch(SYS_mmap, 0x3c100000, PAGE_SIZE,
					  PROT_READ,
					  MAP_SHARED | MAP_FIXED, protected_fd, 0);
	check(result == 0x3c100000,
		"shared read-only mmap succeeds before mprotect");
	if (result == 0x3c100000)
		result = syscall_dispatch(SYS_mprotect, 0x3c100000, PAGE_SIZE,
					   PROT_READ | PROT_WRITE, 0, 0, 0);
	check(result == 0, "shared mprotect can add write access");
	memzero(&permissions, sizeof(permissions));
	check(!file_get_perm(protected, &permissions) &&
		!(permissions.mode & (S_ISUID | S_ISGID)),
		"shared mprotect drops set-id mode bits");
	file_perm_fini(&permissions);
	if (result == 0)
		check(!syscall_dispatch(SYS_munmap, 0x3c100000, PAGE_SIZE,
					0, 0, 0, 0),
			"unmap the shared mprotect mapping");
out:
	if (mapped_fd >= 0)
		(void)fd_close(mapped_fd);
	if (protected_fd >= 0)
		(void)fd_close(protected_fd);
	current->euid = saved_euid;
	current->cap_effective = saved_caps;
	if (attached) {
		attach_mm(current, saved_mm);
		mm_unref(mm);
	}
	current->files = saved_files;
	if (files)
		fdtable_unref(files);
	if (mm)
		mm_unref(mm);
	if (mapped) {
		(void)file_remove(mapped);
		file_unref(mapped);
	}
	if (protected) {
		(void)file_remove(protected);
		file_unref(protected);
	}
	fixture_close(&fixture);
}

static void test_readonly_mapping_policy(void)
{
	struct vfs_perm_fixture fixture = { 0 };
	file *mapped = NULL;
	task *current = task_current();
	fd_table *saved_files = current ? current->files : NULL, *files = NULL;
	mm_struct *saved_mm = current ? current->mm : NULL, *mm = NULL;
	int fd = -1, result;
	uintptr_t address = 0;
	struct page *ref = NULL;
	bool attached = false;

	if (!current || !fixture_open(&fixture, "vfs-perm-selftest-ro")) {
		check(false, "create the read-only mapping fixture");
		return;
	}
	check(!file_create(fixture.mount, &mapped, "readonly-file", FILE_RW,
				  0644),
		"create a file for read-only mapping checks");
	if (mapped) {
		file_unref(mapped);
		mapped = NULL;
	}
	check(!file_open(fixture.mount, &mapped, "readonly-file", FILE_READ),
		"open the mapping fixture before remounting it read-only");
	if (!mapped)
		goto out;
	/* Keep the descriptor writable while the mount policy changes. */
	mapped->flags |= FILE_WRITE;
	check(!filesystem_remount(fixture.mount, MS_REMOUNT | MS_RDONLY),
		"remount the mapping fixture read-only");
	check(file_mount_flags(mapped) & MS_RDONLY,
		"the mapping handle observes the effective read-only remount");
	files = fdtable_new();
	mm = mm_new();
	if (!files || !mm) {
		check(false, "allocate the read-only mapping state");
		goto out;
	}
	saved_files = current->files;
	saved_mm = current->mm;
	current->files = files;
	attach_mm(current, mm_ref(mm));
	attached = true;
	fd = fd_install(file_ref(mapped), 0, 0);
	if (fd < 0) {
		check(false, "install the mapping fixture descriptor");
		goto out;
	}
	result = syscall_dispatch(SYS_mmap, 0x3c200000, PAGE_SIZE,
				  PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);
	check(result == -EROFS,
		"shared writable mmap rejects an effectively read-only mount");
	result = syscall_dispatch(SYS_mmap, 0x3c200000, PAGE_SIZE, PROT_READ,
				  MAP_SHARED | MAP_FIXED, fd, 0);
	check(result == 0x3c200000,
		"read-only shared mmap remains available on a read-only mount");
	if (result == 0x3c200000) {
		result = syscall_dispatch(SYS_mprotect, 0x3c200000, PAGE_SIZE,
					   PROT_READ | PROT_WRITE, 0, 0, 0);
		check(result == -EROFS,
			"mprotect rejects adding shared write access on a read-only mount");
		check(!syscall_dispatch(SYS_munmap, 0x3c200000, PAGE_SIZE,
					 0, 0, 0, 0),
			"unmap the read-only shared mapping");
	}
	check(file_map(mapped, &address, 0, PAGE_SIZE, FILE_WRITE) == EROFS,
		"file_map rejects writable access on a read-only mount");
	check(file_map_ref(mapped, &address, 0, PAGE_SIZE, FILE_WRITE, &ref) == EROFS,
		"file_map_ref rejects writable access on a read-only mount");
out:
	if (fd >= 0)
		(void)fd_close(fd);
	if (fixture.mounted && !filesystem_remount(fixture.mount, MS_REMOUNT) &&
	    mapped)
		mapped->flags &= ~FILE_WRITE;
	if (attached) {
		attach_mm(current, saved_mm);
		mm_unref(mm);
	}
	current->files = saved_files;
	if (files)
		fdtable_unref(files);
	if (mm)
		mm_unref(mm);
	if (mapped) {
		(void)file_remove(mapped);
		file_unref(mapped);
	}
	fixture_close(&fixture);
}

static void test_security_xattr_readonly_policy(void)
{
	static const char name[] = "security.vfsperm";
	static const char value[] = "label";
	struct vfs_perm_fixture fixture = { 0 };
	file *target = NULL;
	task *current = task_current();
	fd_table *saved_files = current ? current->files : NULL, *files = NULL;
	mm_struct *saved_mm = current ? current->mm : NULL, *mm = NULL;
	u64 saved_caps = current ? current->cap_effective : 0;
	uid_t saved_euid = current ? current->euid : 0;
	int fd = -1, result;
	bool attached = false, creds_changed = false;
	const uintn_t name_address = 0x3c300000;
	const uintn_t value_address = 0x3c301000;

	if (!current || !fixture_open(&fixture, "vfs-perm-selftest-xattr")) {
		check(false, "create the security xattr mount fixture");
		return;
	}
	check(!file_create(fixture.mount, &target, "xattr-file", FILE_RW, 0644),
		"create the security xattr fixture");
	if (target) {
		file_unref(target);
		target = NULL;
	}
	check(!file_open(fixture.mount, &target, "xattr-file", FILE_READ),
		"open the security xattr fixture before remounting");
	if (!target)
		goto out;
	files = fdtable_new();
	mm = mm_new();
	if (!files || !mm) {
		check(false, "allocate the security xattr syscall state");
		goto out;
	}
	if (mm_map_area(mm, name_address, PAGE_SIZE,
			VM_READ | VM_WRITE, VM_PRIVATE | VM_ANON, NULL, 0) ||
	    mm_map_area(mm, value_address, PAGE_SIZE,
			VM_READ | VM_WRITE, VM_PRIVATE | VM_ANON, NULL, 0) ||
	    mm_copy_to_user(mm, name_address, name, sizeof(name)) ||
	    mm_copy_to_user(mm, value_address, value, sizeof(value) - 1)) {
		check(false, "prepare security xattr user buffers");
		goto out;
	}
	saved_files = current->files;
	saved_mm = current->mm;
	saved_euid = current->euid;
	saved_caps = current->cap_effective;
	current->files = files;
	attach_mm(current, mm_ref(mm));
	attached = true;
	current->euid = 0;
	current->cap_effective = NS_CAP_FULL;
	creds_changed = true;
	fd = fd_install(file_ref(target), 0, 0);
	if (fd < 0) {
		check(false, "install the security xattr descriptor");
		goto out;
	}
	result = syscall_dispatch(SYS_fsetxattr, fd, name_address,
				  value_address, sizeof(value) - 1, XATTR_CREATE, 0);
	check(result == 0,
		"security xattrs can be created on a writable mount");
	check(!filesystem_remount(fixture.mount, MS_REMOUNT | MS_RDONLY),
		"remount the security xattr mount read-only");
	check(file_mount_flags(target) & MS_RDONLY,
		"the security xattr handle observes the effective read-only remount");
	result = syscall_dispatch(SYS_fsetxattr, fd, name_address,
				  value_address, sizeof(value) - 1, XATTR_REPLACE, 0);
	check(result == -EROFS,
		"security xattr replacement rejects a read-only remount");
	result = syscall_dispatch(SYS_fremovexattr, fd, name_address,
				  0, 0, 0, 0);
	check(result == -EROFS,
		"security xattr removal rejects a read-only remount");
out:
	if (fd >= 0)
		(void)fd_close(fd);
	if (creds_changed) {
		current->euid = saved_euid;
		current->cap_effective = saved_caps;
	}
	if (fixture.mounted)
		(void)filesystem_remount(fixture.mount, MS_REMOUNT);
	if (attached) {
		attach_mm(current, saved_mm);
		mm_unref(mm);
	}
	current->files = saved_files;
	if (files)
		fdtable_unref(files);
	if (mm)
		mm_unref(mm);
	if (target) {
		(void)file_remove(target);
		file_unref(target);
	}
	fixture_close(&fixture);
}

static void test_utimensat_omit_noop(void)
{
	static const uintn_t times_address = 0x3c400000;
	static const uintn_t invalid_path = 0x3c410000;
	timespec values[2] = {
		{ .tv_nsec = UTIME_OMIT },
		{ .tv_nsec = UTIME_OMIT },
	};
	task *current = task_current();
	mm_struct *saved_mm = current ? current->mm : NULL, *mm = NULL;
	int result;
	bool attached = false;

	if (!current) {
		check(false, "prepare the utimensat omit fixture");
		return;
	}
	mm = mm_new();
	if (!mm || mm_map_area(mm, times_address, PAGE_SIZE,
			       VM_READ | VM_WRITE, VM_PRIVATE | VM_ANON, NULL, 0) ||
	    mm_copy_to_user(mm, times_address, values, sizeof(values))) {
		check(false, "prepare the utimensat omit fixture");
		if (mm)
			mm_unref(mm);
		return;
	}
	attach_mm(current, mm_ref(mm));
	attached = true;
	result = syscall_dispatch(SYS_utimensat, (uintn_t)AT_FDCWD,
				  invalid_path, times_address, 0, 0, 0);
	check(result == 0,
		"utimensat with two UTIME_OMIT values skips path resolution");
	if (attached) {
		attach_mm(current, saved_mm);
		mm_unref(mm);
	}
	if (mm)
		mm_unref(mm);
}

static int vfs_perm_selftest(void)
{
	passed = 0;
	failed = 0;
	test_nosuid_remount();
	test_shared_mapping_drops_privileges();
	test_readonly_mapping_policy();
	test_security_xattr_readonly_policy();
	test_utimensat_omit_noop();
	log_info("vfs permission self test done: %u passed, %u failed",
		 passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(vfs_perm, "vfs-perm",
	"VFS permission and mount policy self test", vfs_perm_selftest,
	SELFTEST_DEFAULT);
