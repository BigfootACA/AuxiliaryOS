// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "vfs-perm-test"
#include <defines.h>
#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/irq.h>
#include <kernel/core/log.h>
#include <kernel/fs/filesystem.h>
#include <kernel/fs/metadata.h>
#include <kernel/fs/perm.h>
#include <kernel/mm/memory.h>
#include <kernel/mm/vma.h>
#include <kernel/ns/file-cap.h>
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

#ifdef CONFIG_FULL_SELFTEST
static file *mutation_mount;
static int *mutation_result;

static void mutation_probe(file *fo)
{
	if (mutation_mount && mutation_result && fo &&
		fo->fs == mutation_mount->fs)
		*mutation_result = filesystem_remount(mutation_mount,
			MS_REMOUNT | MS_RDONLY);
}
#endif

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
static bool nosuid_file_caps;

static int nosuid_probe(file *file)
{
	static const size_t probe_size = 4;
	uint8_t header[4];
	int result;
	if (!file || file->type != FILE_NORMAL ||
		(strcmp(file->name, "setid-image") &&
		 strcmp(file->name, "fd-image") &&
		 strcmp(file->name, "fd-image-renamed")))
		return ENOEXEC;
	result = file_pread(file, 0, header, probe_size);
	if (result)
		return ENOEXEC;
	return 0;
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
	nosuid_file_caps = image->has_file_caps;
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
	file *image = NULL, *bind_target = NULL, *bind_image = NULL;
	file *fd_image = NULL, *fd_path = NULL, *fd_write = NULL;
	file *fd_decoy = NULL, *fd_link = NULL;
	file *unlink_image = NULL, *rename_source = NULL;
	exec_image prepared = { 0 };
	char request_path[FILE_PATH_MAX];
	char bind_path[FILE_PATH_MAX];
	uint8_t probe_header[4];
	exec_request request = { .format = "vfs-perm-nosuid" };
	task *current = task_current();
	mm_struct *saved_mm = current ? current->mm : NULL, *exec_mm = NULL;
	fd_table *saved_files = current ? current->files : NULL, *exec_files = NULL;
	cpu_context *exec_context = NULL;
	cpu_context *saved_trap = current ? current->trap_ctx : NULL;
	static const uintn_t path_address = 0x3c500000;
	static const uintn_t argv_address = 0x3c510000;
	static const uintn_t envp_address = 0x3c520000;
	static const uintn_t empty_path_address = 0x3c530000;
	uintn_t argv[2] = { path_address, 0 };
	uintn_t envp[1] = { 0 };
	bool attached = false, bind_mounted = false;
	int result, exec_fd = -1, path_fd = -1, write_fd = -1;
	int exec_dir_fd = -1;

	if (!fixture_open(&fixture, "vfs-perm-selftest-exec")) {
		check(false, "create the nosuid remount fixture");
		return;
	}
	check(!file_create(fixture.mount, &image, "setid-image",
				  FILE_RW | FILE_EXEC, 0755),
		"create a set-id executable on the test mount");
	if (image) {
		static const uint8_t caps[20] = {
			1, 0, 0, 2, 1, 0, 0, 0,
		};
		static const uint8_t magic[] = { 'V', 'F', 'S', '!' };
		size_t written = 0;
		check(!file_write(image, magic, sizeof(magic), &written) &&
			written == sizeof(magic),
			"write an executable header for the execveat loader");
		check(image->fs && image->fs->drv && image->fs->drv->fs_setxattr &&
			!image->fs->drv->fs_setxattr(image, FILE_CAP_XATTR, caps,
				sizeof(caps), 0),
			"set file capabilities on the executable");
		check(!file_chmod(image, 04755), "set the executable set-id bit");
		file_unref(image);
		image = NULL;
	}
	check(!file_open(fixture.mount, &image, "setid-image", FILE_ROX),
		"reopen the set-id executable for inspection");
	if (!image)
		goto out;
	result = file_pread(image, 0, probe_header, sizeof(probe_header));
	check(result == 0, "read the executable header through a real file handle");
	strlcpy(request_path, fixture.path, sizeof(request_path));
	strlcat(request_path, "/setid-image", sizeof(request_path));
	{
		exec_request direct_request = { .path = request_path };
		result = exec_image_prepare_file(file_ref(image), &direct_request,
			&prepared);
		check(result == EAGAIN,
			"opened-file execution selects the real loader probe");
		exec_image_discard(&prepared);
	}
	request.path = request_path;
	nosuid_setuid = false;
	nosuid_file_caps = false;
	result = exec_image_prepare_request(&request, &prepared);
	if (result != EAGAIN || !nosuid_setuid)
		log_error("nosuid writable prepare result=%d setuid=%d", result,
			  nosuid_setuid);
	check(result == EAGAIN && nosuid_setuid,
		"a writable mount applies set-id credentials during exec preparation");
	check(nosuid_file_caps,
		"a writable mount applies file capabilities during exec preparation");
	exec_image_discard(&prepared);
	exec_context = zalloc(sizeof(*exec_context));
	exec_files = fdtable_new();
	exec_mm = mm_new();
	if (!current || !exec_context || !exec_files || !exec_mm ||
		mm_map_area(exec_mm, path_address, PAGE_SIZE,
			VM_READ | VM_WRITE, VM_PRIVATE | VM_ANON, NULL, 0) ||
		mm_map_area(exec_mm, argv_address, PAGE_SIZE,
			VM_READ | VM_WRITE, VM_PRIVATE | VM_ANON, NULL, 0) ||
		mm_map_area(exec_mm, envp_address, PAGE_SIZE,
			VM_READ | VM_WRITE, VM_PRIVATE | VM_ANON, NULL, 0) ||
		mm_map_area(exec_mm, empty_path_address, PAGE_SIZE,
			VM_READ | VM_WRITE, VM_PRIVATE | VM_ANON, NULL, 0) ||
		mm_copy_to_user(exec_mm, path_address, request_path,
			strlen(request_path) + 1) ||
		mm_copy_to_user(exec_mm, argv_address, argv, sizeof(argv)) ||
		mm_copy_to_user(exec_mm, envp_address, envp, sizeof(envp)) ||
		mm_copy_to_user(exec_mm, empty_path_address, "", 1)) {
		check(false, "prepare real execve and execveat arguments");
		goto out;
	}
	attach_mm(current, mm_ref(exec_mm));
	attached = true;
	current->files = exec_files;
	current->trap_ctx = exec_context;
	exec_dir_fd = fd_install(file_ref(fixture.mount), 0, 0);
	check(exec_dir_fd >= 0, "install a directory descriptor for execveat");
	nosuid_setuid = false;
	nosuid_file_caps = false;
	result = syscall_dispatch(SYS_execve, path_address, argv_address,
		envp_address, 0, 0, 0);
	if (result != -EAGAIN || !nosuid_setuid || !nosuid_file_caps)
		log_error("real execve writable result=%d setuid=%d caps=%d", result,
			nosuid_setuid, nosuid_file_caps);
	check(result == -EAGAIN && nosuid_setuid && nosuid_file_caps,
		"real execve applies set-id and file capabilities on a writable mount");
	nosuid_setuid = false;
	nosuid_file_caps = false;
	result = syscall_dispatch(SYS_execveat, (uintn_t)AT_FDCWD,
		path_address, argv_address, envp_address, 0, 0);
	if (result != -EAGAIN || !nosuid_setuid || !nosuid_file_caps)
		log_error("real execveat writable result=%d setuid=%d caps=%d", result,
			nosuid_setuid, nosuid_file_caps);
	check(result == -EAGAIN && nosuid_setuid && nosuid_file_caps,
		"real execveat applies set-id and file capabilities on a writable mount");
	check(!file_create(fixture.mount, &fd_image, "fd-image",
		FILE_RW | FILE_EXEC, 0755),
		"create a set-id image for fd-based execveat");
	if (fd_image) {
		static const uint8_t caps[20] = {
			1, 0, 0, 2, 1, 0, 0, 0,
		};
		static const uint8_t magic[] = { 'V', 'F', 'S', '!' };
		size_t written = 0;
		check(!file_write(fd_image, magic, sizeof(magic), &written) &&
			written == sizeof(magic),
			"write an executable header for fd-based execveat");
		(void)file_chmod(fd_image, 04755);
		(void)fd_image->fs->drv->fs_setxattr(fd_image, FILE_CAP_XATTR,
			caps, sizeof(caps), 0);
		file_unref(fd_image);
		fd_image = NULL;
	}
	check(!file_open(fixture.mount, &fd_image, "fd-image", FILE_ROX),
		"open the fd-based executable before renaming it");
	if (fd_image) {
		exec_fd = fd_install(file_ref(fd_image), 0, 0);
		check(exec_fd >= 0,
			"install the fd-based executable for execveat");
		check(!file_open(fixture.mount, &fd_path, "fd-image", FILE_PATH),
			"open an O_PATH-like executable descriptor");
		if (fd_path)
			path_fd = fd_install(file_ref(fd_path), 0, 0);
		check(path_fd >= 0,
			"install the O_PATH-like descriptor for execveat");
		check(!file_open(fixture.mount, &fd_write, "fd-image", FILE_WRITE),
			"open a write-only executable descriptor");
		if (fd_write)
			write_fd = fd_install(file_ref(fd_write), 0, 0);
		check(write_fd >= 0,
			"install the write-only descriptor for execveat");
		if (write_fd >= 0) {
			result = syscall_dispatch(SYS_execveat, write_fd,
				empty_path_address, argv_address, envp_address,
				AT_EMPTY_PATH, 0);
			check(result == -ETXTBSY,
				"execveat rejects a live write-only executable fd");
			check(file_pread(fd_write, 0, probe_header,
				sizeof(probe_header)) == EACCES,
				"failed execveat preserves write-only fd access");
			(void)fd_close(write_fd);
			write_fd = -1;
			file_unref(fd_write);
			fd_write = NULL;
		}
		check(!file_open(fixture.mount, &rename_source, "fd-image", FILE_PATH),
			"open a separate handle to rename the executable");
		check(rename_source &&
			!file_rename(rename_source, fixture.mount, "fd-image-renamed"),
			"rename the executable after opening it");
		if (rename_source) {
			file_unref(rename_source);
			rename_source = NULL;
		}
		check(!file_create(fixture.mount, &fd_decoy, "fd-image",
			FILE_RW | FILE_EXEC, 0755),
			"create a non-privileged replacement at the original path");
		if (fd_decoy) {
			file_unref(fd_decoy);
			fd_decoy = NULL;
		}
		if (exec_fd >= 0) {
			nosuid_setuid = false;
			nosuid_file_caps = false;
			result = syscall_dispatch(SYS_execveat, exec_fd, 0,
				argv_address, envp_address, AT_EMPTY_PATH, 0);
			check(result == -EFAULT,
				"execveat rejects a null AT_EMPTY_PATH pointer");
			result = syscall_dispatch(SYS_execveat, exec_fd,
				empty_path_address, argv_address, envp_address,
				AT_EMPTY_PATH, 0);
			check(result == -EAGAIN && nosuid_setuid && nosuid_file_caps,
				"execveat on an opened fd ignores a replaced pathname");
			check(!file_open(fixture.mount, &unlink_image,
				"fd-image-renamed", FILE_PATH),
				"resolve the renamed executable before unlinking it");
			if (unlink_image) {
				check(!file_remove(unlink_image),
					"unlink the executable while its fd remains open");
				file_unref(unlink_image);
				unlink_image = NULL;
			}
			nosuid_setuid = false;
			nosuid_file_caps = false;
			result = syscall_dispatch(SYS_execveat, exec_fd,
				empty_path_address, argv_address, envp_address,
				AT_EMPTY_PATH, 0);
			check(result == -EAGAIN && nosuid_setuid && nosuid_file_caps,
				"execveat on an unlinked fd keeps the executable identity");
		}
		if (path_fd >= 0) {
			result = syscall_dispatch(SYS_execveat, path_fd,
				empty_path_address, argv_address, envp_address,
				AT_EMPTY_PATH, 0);
			check(result == -EAGAIN,
				"execveat accepts the private O_PATH execution handle");
			check(file_pread(fd_path, 0, probe_header,
				sizeof(probe_header)) == EACCES,
				"failed execveat does not add read access to O_PATH fd");
		}
		check(!file_symlink(fixture.mount, &fd_link, "fd-link", "setid-image"),
			"create a symlink for execveat nofollow");
		if (fd_link) {
			char link_path[FILE_PATH_MAX];
			strlcpy(link_path, fixture.path, sizeof(link_path));
			strlcat(link_path, "/fd-link", sizeof(link_path));
			check(!mm_copy_to_user(exec_mm, path_address, link_path,
				strlen(link_path) + 1),
				"prepare the execveat nofollow path");
			result = syscall_dispatch(SYS_execveat,
				(uintn_t)AT_FDCWD, path_address, argv_address,
				envp_address, AT_SYMLINK_NOFOLLOW, 0);
			check(result == -ELOOP,
				"execveat AT_SYMLINK_NOFOLLOW rejects a symlink");
		}
	}
	result = syscall_dispatch(SYS_execveat, exec_dir_fd,
		empty_path_address, argv_address, envp_address, AT_EMPTY_PATH, 0);
	check(result == -EACCES,
		"execveat rejects a directory AT_EMPTY_PATH target");
	check(!mm_copy_to_user(exec_mm, path_address, request_path,
		strlen(request_path) + 1),
		"restore the executable path after fd checks");
	check(!filesystem_remount(fixture.mount, MS_REMOUNT | MS_NOEXEC),
		"remount the executable mount noexec");
	check(file_mount_flags(image) & MS_NOEXEC,
		"the executable handle observes the effective noexec remount");
	result = syscall_dispatch(SYS_execveat, (uintn_t)AT_FDCWD,
		path_address, argv_address, envp_address, 0, 0);
	check(result == -EACCES,
		"execveat rejects a pathname on a noexec mount");
	if (exec_fd >= 0) {
		result = syscall_dispatch(SYS_execveat, exec_fd,
			empty_path_address, argv_address, envp_address,
			AT_EMPTY_PATH, 0);
		check(result == -EACCES,
			"execveat rejects an fd on a noexec mount");
	}
	check(!filesystem_remount(fixture.mount, MS_REMOUNT),
		"restore the executable mount after the noexec test");
	check(!filesystem_remount(fixture.mount, MS_REMOUNT | MS_NOSUID),
		"remount the executable mount nosuid");
	check(file_mount_flags(image) & MS_NOSUID,
		"the executable handle observes the effective nosuid remount");
	nosuid_setuid = true;
	nosuid_file_caps = true;
	result = exec_image_prepare_request(&request, &prepared);
	if (result != EAGAIN || nosuid_setuid)
		log_error("nosuid remounted prepare result=%d setuid=%d", result,
			  nosuid_setuid);
	check(result == EAGAIN && !nosuid_setuid,
		"a nosuid remount suppresses set-id credentials during exec preparation");
	check(!nosuid_file_caps,
		"a nosuid remount suppresses file capabilities during exec preparation");
	exec_image_discard(&prepared);
	nosuid_setuid = true;
	nosuid_file_caps = true;
	result = syscall_dispatch(SYS_execve, path_address, argv_address,
		envp_address, 0, 0, 0);
	if (result != -EAGAIN || nosuid_setuid || nosuid_file_caps)
		log_error("real execve nosuid result=%d setuid=%d caps=%d", result,
			nosuid_setuid, nosuid_file_caps);
	check(result == -EAGAIN && !nosuid_setuid && !nosuid_file_caps,
		"real execve suppresses credentials on a nosuid remount");
	nosuid_setuid = true;
	nosuid_file_caps = true;
	result = syscall_dispatch(SYS_execveat, (uintn_t)AT_FDCWD,
		path_address, argv_address, envp_address, 0, 0);
	if (result != -EAGAIN || nosuid_setuid || nosuid_file_caps)
		log_error("real execveat nosuid result=%d setuid=%d caps=%d", result,
			nosuid_setuid, nosuid_file_caps);
	check(result == -EAGAIN && !nosuid_setuid && !nosuid_file_caps,
		"real execveat suppresses credentials on a nosuid remount");
	check(!filesystem_remount(fixture.mount, MS_REMOUNT),
		"restore the executable mount before the bind test");
	check(!file_mkdir(filesystem_get_root(), &bind_target,
		"vfs-perm-selftest-bind", 0755),
		"create the executable bind target");
	if (bind_target) {
		check(!filesystem_bind(fixture.mount, bind_target, false),
			"bind the executable mount for the nosuid test");
		bind_mounted = true;
		check(!filesystem_remount(bind_target,
			MS_BIND | MS_REMOUNT | MS_NOSUID),
			"remount the executable bind edge nosuid");
		if (file_get_path(bind_target, bind_path, sizeof(bind_path)) &&
			strlcat(bind_path, "/setid-image", sizeof(bind_path)) <
			 sizeof(bind_path)) {
			check(!file_open(NULL, &bind_image, bind_path, FILE_ROX),
				"open the executable through the nosuid bind edge");
			if (bind_image) {
				check(file_mount_flags(bind_image) & MS_NOSUID,
					"the executable handle observes the nosuid bind edge");
				check(!mm_copy_to_user(exec_mm, path_address, bind_path,
					strlen(bind_path) + 1),
					"prepare the bind-edge execveat path");
				nosuid_setuid = true;
				nosuid_file_caps = true;
				result = syscall_dispatch(SYS_execveat, (uintn_t)AT_FDCWD,
					path_address, argv_address, envp_address, 0, 0);
				check(result == -EAGAIN && !nosuid_setuid &&
					!nosuid_file_caps,
					"execveat suppresses credentials on a nosuid bind edge");
			}
		}
	}
out:
	if (exec_fd >= 0)
		(void)fd_close(exec_fd);
	if (path_fd >= 0)
		(void)fd_close(path_fd);
	if (write_fd >= 0)
		(void)fd_close(write_fd);
	if (exec_dir_fd >= 0)
		(void)fd_close(exec_dir_fd);
	if (fd_link) {
		(void)file_remove(fd_link);
		file_unref(fd_link);
	}
	if (fd_decoy) {
		(void)file_remove(fd_decoy);
		file_unref(fd_decoy);
	}
	if (fd_image)
		file_unref(fd_image);
	if (fd_path)
		file_unref(fd_path);
	if (fd_write)
		file_unref(fd_write);
	if (unlink_image)
		file_unref(unlink_image);
	if (rename_source)
		file_unref(rename_source);
	if (bind_image)
		file_unref(bind_image);
	if (bind_mounted)
		(void)filesystem_umount(bind_target);
	if (bind_target) {
		(void)file_remove(bind_target);
		file_unref(bind_target);
	}
	if (attached) {
		current->trap_ctx = saved_trap;
		attach_mm(current, saved_mm);
		mm_unref(exec_mm);
	}
	if (exec_mm)
		mm_unref(exec_mm);
	if (current)
		current->files = saved_files;
	if (exec_files)
		fdtable_unref(exec_files);
	free(exec_context);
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
	u64 saved_caps = current ? current->cap_effective : 0;
	uid_t saved_euid = current ? current->euid : 0;
	int mapped_fd = -1, protected_fd = -1, result;
	bool attached = false;
#ifdef CONFIG_FULL_SELFTEST
	file *failed = NULL;
	int failed_fd = -1;
#endif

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
#ifdef CONFIG_FULL_SELFTEST
	check(!file_create(fixture.mount, &failed, "mprotect-failure-file",
				  FILE_RW, 06755),
		"create a set-id file for failed mprotect");
#endif
	if (!mapped || !protected
#ifdef CONFIG_FULL_SELFTEST
		|| !failed
#endif
	) {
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
#ifdef CONFIG_FULL_SELFTEST
	failed_fd = fd_install(file_ref(failed), 0, 0);
	if (failed_fd < 0)
		result = failed_fd;
	else
		result = syscall_dispatch(SYS_mmap, 0x3c110000, PAGE_SIZE,
					  PROT_READ, MAP_SHARED | MAP_FIXED, failed_fd, 0);
	check(result == 0x3c110000,
		"shared read-only mmap succeeds before failed mprotect");
	if (result == 0x3c110000) {
		vm_area *area;
		uid_t test_euid = current->euid;
		u64 test_caps = current->cap_effective;

		current->euid = 0;
		current->cap_effective = NS_CAP_FULL;
		result = file_chmod(failed, 06755);
		current->euid = test_euid;
		current->cap_effective = test_caps;
		check(result == 0,
			"restore set-id bits on the mapped file for the failure test");

		mm_mprotect_test_set_drop_error(ENOMEM);
		result = syscall_dispatch(SYS_mprotect, 0x3c110000, PAGE_SIZE,
					   PROT_READ | PROT_WRITE, 0, 0, 0);
		mm_mprotect_test_set_drop_error(0);
		check(result == -ENOMEM,
			"mprotect reports a failed shared privilege drop");
		spinlock_lock(&mm->lock);
		area = mm_find_area_locked(mm, 0x3c110000);
		check(area && area->prot == VM_READ,
			"failed mprotect leaves the shared VMA read-only");
		spinlock_unlock(&mm->lock);
		memzero(&permissions, sizeof(permissions));
		check(!file_get_perm(failed, &permissions) &&
			(permissions.mode & (S_ISUID | S_ISGID)),
			"failed mprotect preserves set-id bits until the drop commits");
		file_perm_fini(&permissions);
		check(!syscall_dispatch(SYS_munmap, 0x3c110000, PAGE_SIZE,
					0, 0, 0, 0),
			"unmap the failed mprotect mapping");
	}
#endif
out:
	if (mapped_fd >= 0)
		(void)fd_close(mapped_fd);
	if (protected_fd >= 0)
		(void)fd_close(protected_fd);
#ifdef CONFIG_FULL_SELFTEST
	if (failed_fd >= 0)
		(void)fd_close(failed_fd);
#endif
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
#ifdef CONFIG_FULL_SELFTEST
	if (failed) {
		(void)file_remove(failed);
		file_unref(failed);
	}
#endif
	fixture_close(&fixture);
}

static void test_readonly_mapping_policy(void)
{
	struct vfs_perm_fixture fixture = { 0 };
	file *mapped = NULL, *mutation = NULL;
	task *current = task_current();
	fd_table *saved_files = current ? current->files : NULL, *files = NULL;
	mm_struct *saved_mm = current ? current->mm : NULL, *mm = NULL;
	int fd = -1, result;
	uintptr_t address = 0;
	struct page *ref = NULL;
	bool attached = false;
	int mutation_remount_result = 0;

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
	check(!file_open(fixture.mount, &mutation, "readonly-file", FILE_READ),
		"open a read-only descriptor for mutation race checks");
	if (mutation) {
		mutation_mount = fixture.mount;
		mutation_result = &mutation_remount_result;
		filesystem_set_mutation_test_hook(mutation_probe);
		mutation_remount_result = 0;
		check(!file_chmod(mutation, 0644) && mutation_remount_result == EBUSY,
			"chmod holds a mount writer across its mutation");
		mutation_remount_result = 0;
		check(!file_chown(mutation, (uid_t)-1, (gid_t)-1) &&
			mutation_remount_result == EBUSY,
			"chown holds a mount writer across its mutation");
		{
			file_metadata metadata = { .fields = FILE_METADATA_ACCESS };
			mutation_remount_result = 0;
			check(!file_set_metadata(mutation, &metadata) &&
				mutation_remount_result == EBUSY,
				"metadata updates hold a mount writer across mutation");
		}
		filesystem_set_mutation_test_hook(NULL);
		mutation_mount = NULL;
		mutation_result = NULL;
		file_unref(mutation);
		mutation = NULL;
	}
	check(!file_open(fixture.mount, &mapped, "readonly-file", FILE_RW),
		"open a writable mapping fixture before remounting it read-only");
	if (!mapped)
		goto out;
	check(mapped->flags & FILE_WRITE,
		"retain writable access on the mapping fixture");
	check(filesystem_remount(fixture.mount, MS_REMOUNT | MS_RDONLY) == EBUSY,
		"a live writable descriptor blocks a read-only remount");
	check(!filesystem_test_set_superblock_readonly(mapped, true),
		"simulate effective read-only policy while retaining the real descriptor");
	check(file_mount_flags(mapped) & MS_RDONLY,
		"the mapping handle observes the effective read-only remount");
	check(file_chmod(mapped, 0644) == EROFS,
		"chmod rejects an effectively read-only mount");
	check(file_chown(mapped, (uid_t)-1, (gid_t)-1) == EROFS,
		"chown rejects an effectively read-only mount");
	{
		file_metadata metadata = { .fields = FILE_METADATA_ACCESS };
		check(file_set_metadata(mapped, &metadata) == EROFS,
			"metadata updates reject an effectively read-only mount");
	}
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
	filesystem_set_mutation_test_hook(NULL);
	mutation_mount = NULL;
	mutation_result = NULL;
	if (mutation)
		file_unref(mutation);
	if (fd >= 0)
		(void)fd_close(fd);
	if (mapped && (file_mount_flags(mapped) & MS_RDONLY))
		(void)filesystem_test_set_superblock_readonly(mapped, false);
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
	static const char user_name[] = "user.vfsperm";
	static const char user_value[] = "x";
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
	unsigned writers_before;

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
	writers_before=fixture.mount->fs->fs_writers;
	check(!mm_copy_to_user(mm,name_address,user_name,sizeof(user_name))&&
		!mm_copy_to_user(mm,value_address,user_value,sizeof(user_value)-1),
		"prepare a non-ACL xattr user buffer");
	current->euid=1000;
	current->cap_effective=0;
	result=syscall_dispatch(SYS_fsetxattr,fd,name_address,value_address,
		sizeof(user_value)-1,XATTR_CREATE,0);
	check(result==-EROFS&&fixture.mount->fs->fs_writers==writers_before,
		"an unprivileged setxattr on a read-only mount returns EROFS without changing writers");
	result=syscall_dispatch(SYS_fremovexattr,fd,name_address,0,0,0,0);
	check(result==-EROFS&&fixture.mount->fs->fs_writers==writers_before,
		"an unprivileged removexattr on a read-only mount returns EROFS without changing writers");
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
	values[0].tv_nsec = 1000000000;
	values[1].tv_nsec = 0;
	check(!mm_copy_to_user(mm, times_address, values, sizeof(values)),
		"prepare an invalid utimensat timestamp");
	result = syscall_dispatch(SYS_utimensat, (uintn_t)AT_FDCWD,
				  invalid_path, times_address, 0, 0, 0);
	check(result == -EINVAL,
		"utimensat reports invalid times before path lookup");
	result = syscall_dispatch(SYS_utimensat, (uintn_t)AT_FDCWD,
				  invalid_path, 0x3c420000, 0, 0, 0);
	check(result == -EFAULT,
		"utimensat reports a bad times pointer before path lookup");
	if (attached) {
		attach_mm(current, saved_mm);
		mm_unref(mm);
	}
	if (mm)
		mm_unref(mm);
}

static void test_remount_non_mountpoint(void)
{
	struct vfs_perm_fixture fixture = { 0 };
	file *plain = NULL;
	if (!fixture_open(&fixture, "vfs-perm-selftest-remount")) {
		check(false, "create the non-mountpoint remount fixture");
		return;
	}
	check(!file_create(fixture.mount, &plain, "plain", FILE_DIR|FILE_READ, 0755),
		"create a non-mountpoint remount target");
	if (plain) {
		check(filesystem_remount(plain, MS_REMOUNT|MS_RDONLY)==EINVAL,
			"remounting a non-mountpoint returns EINVAL");
		file_unref(plain);
	}
	fixture_close(&fixture);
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
	test_remount_non_mountpoint();
	log_info("vfs permission self test done: %u passed, %u failed",
		 passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(vfs_perm, "vfs-perm",
	"VFS permission and mount policy self test", vfs_perm_selftest,
	SELFTEST_DEFAULT);
