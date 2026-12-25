/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_SECURITY_H
#define _KERNEL_SECURITY_H

#include <defines.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <kernel/core/initdata.h>
#include <kernel/security/commoncap.h>
#include <kernel/security/subject.h>
#include <kernel/security/audit.h>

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

#define SECURITY_MAX_MODULES SECURITY_SUBJECT_SLOTS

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
	uint64_t (*subject)(const struct task *task);
	/* size is capacity on entry and required length on success or E2BIG.
	 * A NULL value with zero capacity queries the length. Attribute callbacks
	 * run with sched_lock held and must not sleep.
	 */
	int (*getselfattr)(const struct task *task,unsigned attr,void *value,size_t *size,uint64_t *flags);
	int (*setselfattr)(struct task *task,unsigned attr,const void *value,size_t size,uint64_t flags);
	int (*getpeersec)(struct socket *socket,void *value,size_t *size);
	int (*getsecurity)(struct file *file,const char *name,void *value,size_t capacity,size_t *length);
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

extern void security_audit_capable(const struct task *task,unsigned cap,int result);
extern void security_audit_flush(void);
/* Write out what is queued, waiting for it no longer than this. */
extern void security_audit_drain(uint64_t ms);
#define SECURITY_AUDIT_DRAIN_MS 1000U

/*
 * Linux PTRACE_MODE_NOAUDIT: run the hooks without emitting a denial audit.
 * mode keeps the flag for hooks that write their own records.
 */
static inline int security_ptrace_access_check_noaudit(
	const struct task*task,unsigned mode,const struct task_ptrace_creds*caller){
	if(!security_hook_active(ptrace_access_check))return 0;
	const struct security_hook_heads*heads=security_hooks;
	for(unsigned i=0;i<heads->ptrace_access_check.count;i++){
		int result=security_audit_errno(
			heads->ptrace_access_check.hooks[i](task,mode,caller));
		if(result)return result;
	}
	return 0;
}

#define SECURITY_DISPATCH_int(name, params, args) \
	static inline int security_##name params { \
		if (!security_hook_active(name)) return 0; \
		const struct security_hook_heads *heads = security_hooks; \
		for (unsigned i = 0; i < heads->name.count; i++) { \
			int result = security_audit_errno(heads->name.hooks[i] args); \
			if (result) { security_audit_hook(#name,result); return result; } \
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
#define SECURITY_FREE_HOOK(ret, name, params, args) \
	static inline void security_call_##name params { \
		for (unsigned i = 0; i < security_hooks->name.count; i++) \
			security_hooks->name.hooks[i] args; \
	}
#define SECURITY_CAPABLE_HOOK(ret, name, params, args)
#include <kernel/security/hook-defs.h>
#undef SECURITY_CAPABLE_HOOK
#undef SECURITY_FREE_HOOK
#undef SECURITY_HOOK
#undef SECURITY_DISPATCH_int
#undef SECURITY_DISPATCH_void

static inline int security_capability_hooks(const struct task *task,
	const struct security_identity *subject, unsigned cap, bool audit)
{
	if (!security_hook_active(capable)) return 0;
	for (unsigned i = 0; i < security_hooks->capable.count; i++) {
		int result = security_audit_errno(security_hooks->capable.hooks[i](task, subject, cap, audit));
		if (result) return result;
	}
	return 0;
}

static inline int security_capable_audited(const struct task *task, unsigned cap, bool audit)
{
	int result = security_audit_errno(cap_capable(task, cap));
	if (!result) result = security_capability_hooks(task, NULL, cap, audit);
	if (result && audit) security_audit_capable(task, cap, result);
	return result;
}

static inline int security_capable(const struct task *task, unsigned cap)
{
	return security_capable_audited(task, cap, true);
}

/* For a probe whose answer only picks a default, so a miss is no denial to record. */
static inline int security_capable_noaudit(const struct task *task, unsigned cap)
{
	return security_capable_audited(task, cap, false);
}

/* A deferred caller has a captured identity and no live task to audit. */
static inline int security_cred_capable(const struct security_identity *subject,
	uint64_t effective, unsigned cap)
{
	int result = cap_mask_capable(effective, cap);
	return result ? result : security_capability_hooks(NULL, subject, cap, true);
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
extern int security_inode_getsecurity(struct file *file,const char *name,
	void *value,size_t capacity,size_t *length);

/* A failed shared-blob allocation never entered the module alloc hooks.
 * Modules with no storage still receive their matching free callbacks.
 */
#define SECURITY_FREE(name, kind, blob, args) do { \
	if (security_hook_active(name) && \
		((blob) || !security_blob_size(SECURITY_BLOB_##kind))) \
		security_call_##name args; \
} while (0)
#define security_cred_free(cred) SECURITY_FREE(cred_free, CRED, (cred)->security, (cred))
#define security_task_free(task) SECURITY_FREE(task_free, TASK, (task)->security, (task))
#define security_mm_free(mm) SECURITY_FREE(mm_free, MM, (mm)->security, (mm))
#define security_file_free(file) SECURITY_FREE(file_free, FILE, (file)->security, (file))
#define security_inode_free(blob) SECURITY_FREE(inode_free, INODE, blob, (blob))
#define security_sb_free(fs) SECURITY_FREE(sb_free, SUPERBLOCK, (fs)->security, (fs))
#define security_socket_free(sock) SECURITY_FREE(socket_free, SOCKET, (sock)->security, (sock))
#define security_ipcbus_conn_free(conn) SECURITY_FREE(ipcbus_conn_free, IPCBUS_CONN, (conn)->lsm_security, (conn))
#define security_ipcbus_entry_free(entry) SECURITY_FREE(ipcbus_entry_free, IPCBUS_ENTRY, (entry)->lsm_security, (entry))
#define security_devfs_node_free(entry) SECURITY_FREE(devfs_node_free, DEVFS, devfs_security_blob(entry), (entry))

#ifdef __cplusplus
}
#endif
#endif
