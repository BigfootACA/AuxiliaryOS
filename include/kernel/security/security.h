/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_SECURITY_H
#define _KERNEL_SECURITY_H

#include <defines.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <kernel/core/initdata.h>
#include <kernel/security/commoncap.h>

#ifdef __cplusplus
extern "C" {
#endif

struct task;
struct file;
struct filesystem;
struct socket;
struct ipcbus_entry;
struct ipcbus_conn;
struct devfs_entry;
struct security_cred;
struct exec_image;
struct task_ptrace_creds;
struct mm_struct;
struct perm_cred;
struct socket_address;
struct socket_message;

#define SECURITY_MAX_MODULES 8

enum security_blob_kind {
	SECURITY_BLOB_CRED,
	SECURITY_BLOB_TASK,
	SECURITY_BLOB_FILE,
	SECURITY_BLOB_INODE,
	SECURITY_BLOB_SOCKET,
	SECURITY_BLOB_IPCBUS_ENTRY,
	SECURITY_BLOB_IPCBUS_CONN,
	SECURITY_BLOB_DEVFS,
	SECURITY_BLOB_SUPERBLOCK,
	SECURITY_BLOB_MM,
	SECURITY_BLOB_COUNT
};

struct security_blob_sizes {
	size_t size[SECURITY_BLOB_COUNT];
};

struct security_operations {
	uint64_t id;
	bool (*enabled)(void);
#define SECURITY_HOOK(ret, name, params, args) ret (*name) params;
#include <kernel/security/hook-defs.h>
#undef SECURITY_HOOK
};

struct security_module {
	const char *name;
	unsigned order;
	const struct security_operations *ops;
	const struct security_blob_sizes *blobs;
};

#define REGISTER_SECURITY_MODULE(name, priority, operations, sizes) \
	static const struct security_module security_module_##name = { \
		#name, priority, operations, sizes \
	}; \
	INITDATA(security_##name, INITDATA_SECURITY_MODULE, &security_module_##name)

struct security_hook_heads {
#define SECURITY_HOOK(ret, name, params, args) \
	struct { unsigned count; ret (*hooks[SECURITY_MAX_MODULES]) params; } name;
#include <kernel/security/hook-defs.h>
#undef SECURITY_HOOK
};

/* Published once before object creation; modules cannot be unloaded. */
extern const struct security_hook_heads *const security_hooks;
extern struct security_hook_heads security_hook_table __attribute__((visibility("hidden")));
#include <kernel/security/branch.h>

#define SECURITY_DISPATCH_int(name, params, args) \
	static inline int security_##name params { \
		if (!security_hook_active(name)) return 0; \
		const struct security_hook_heads *heads = security_hooks; \
		for (unsigned i = 0; i < heads->name.count; i++) { \
			int result = heads->name.hooks[i] args; \
			if (result) return result; \
		} \
		return 0; \
	}
#define SECURITY_DISPATCH_void(name, params, args) \
	static inline void security_##name params { \
		if (!security_hook_active(name)) return; \
		for (unsigned i = 0; i < security_hooks->name.count; i++) \
			security_hooks->name.hooks[i] args; \
	}
#define SECURITY_HOOK(ret, name, params, args) SECURITY_DISPATCH_##ret(name, params, args)
#define SECURITY_CAPABLE_HOOK(ret, name, params, args)
#include <kernel/security/hook-defs.h>
#undef SECURITY_CAPABLE_HOOK
#undef SECURITY_HOOK
#undef SECURITY_DISPATCH_int
#undef SECURITY_DISPATCH_void

static inline int security_capable(const struct task *task, unsigned cap)
{
	int result = cap_capable(task, cap);
	if (result || !security_hook_active(capable)) return result;
	for (unsigned i = 0; i < security_hooks->capable.count; i++) {
		result = security_hooks->capable.hooks[i](task, cap);
		if (result) return result;
	}
	return 0;
}

extern void security_init(void);
extern void security_freeze(void);
extern size_t security_module_count(void);
extern const struct security_module *security_module_at(size_t index);
extern size_t security_blob_size(enum security_blob_kind kind);
extern int security_blob_alloc(enum security_blob_kind kind, void **blob);
extern void security_blob_free(void *blob);
extern void *security_blob_get(void *blob, enum security_blob_kind kind,
	const struct security_operations *ops);
extern int security_inode_ensure(struct file *file);
extern void *security_inode_blob(struct file *file);

#ifdef __cplusplus
}
#endif
#endif
