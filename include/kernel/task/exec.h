#ifndef _KERNEL_EXEC_H
#define _KERNEL_EXEC_H
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<sys/types.h>
#include<kernel/core/initdata.h>
#include<kernel/ns/file-cap.h>
#include<kernel/security/subject.h>
#ifdef __cplusplus
extern "C"{
#endif
typedef struct exec_loader exec_loader;
typedef struct exec_loader_handler exec_loader_handler;
typedef struct file file;
typedef enum exec_type exec_type;
typedef enum exec_file_access exec_file_access;
typedef struct exec_image exec_image;
typedef struct exec_request exec_request;
struct mm_struct;
struct task;
struct cpu_context;
struct perm_cred;
typedef struct exec_binding exec_binding;

typedef enum exec_memory_operation{
	EXEC_MEMORY_PROBE,
	EXEC_MEMORY_READ,
	EXEC_MEMORY_WRITE,
}exec_memory_operation;

typedef struct exec_memory_access{
	exec_memory_operation operation;
	uintn_t address;
	void*buffer;
	size_t size;
	uint32_t permissions;
}exec_memory_access;

typedef enum exec_fast_result{
	/* Not a fast trap: try the binding's syscall handler. */
	EXEC_FAST_NONE,
	/* Handled: return to user mode at once. */
	EXEC_FAST_DONE,
	/* Handled: still take the general return to user mode. */
	EXEC_FAST_EXIT,
}exec_fast_result;

typedef struct exec_binding_ops{
	/* Optional: whether what was prepared is for cred, which the image is about to be run with. */
	int(*confirm)(exec_binding*binding,const struct perm_cred*cred);
	int(*attach)(exec_binding*binding,struct task*owner);
	void(*release)(exec_binding*binding,struct task*owner);
	/* Pure classification before filtering; absent means handlers own all calls. */
	bool(*owns_syscall)(const exec_binding*binding,const struct task*owner,const struct cpu_context*context);
	/* A claimed trap never falls through to native dispatch. */
	bool(*syscall)(exec_binding*binding,struct task*owner,struct cpu_context*context);
	bool(*fault)(exec_binding*binding,struct task*owner,struct cpu_context*context);
	/* Optional shortcut for binding-owned syscall traps after filtering. */
	exec_fast_result(*fast_trap)(exec_binding*binding,struct task*owner,struct cpu_context*context);
	void(*resume)(exec_binding*binding,struct task*owner,struct cpu_context*context);
	/* Re-arm state after a scheduler switch without replaying callbacks. */
	void(*resume_retry)(exec_binding*binding,struct task*owner,struct cpu_context*context);
	bool(*memory_fault)(exec_binding*binding,struct task*owner,struct cpu_context*context);
	int(*memory_access)(exec_binding*binding,struct task*owner,struct mm_struct*mm,const exec_memory_access*access);
}exec_binding_ops;

struct exec_binding{
	const exec_binding_ops*ops;
};

enum exec_type{
	EXEC_EXECUTABLE,
	EXEC_LINUX_EXEC,
	EXEC_EFI,
};

enum exec_file_access{
	EXEC_FILE_EXECUTABLE,
	EXEC_FILE_LOADABLE,
};

/* A prepared image owns one mm reference until the process adopts it. */
struct exec_image{
	struct security_identity executable;
	struct mm_struct*mm;
	exec_type type;
	uintn_t entry;
	uintn_t stack;
	uintn_t args[8];
	uintn_t return_address;
	exec_binding*binding;
	bool nondumpable;
	// a set-user-id or set-group-id file: the ids the process runs with
	bool set_uid,set_gid;
	bool has_setid;
	uid_t uid;
	gid_t gid;
	uint64_t kifs_ino;
	bool role_secure;
	bool has_file_caps;
	bool caps_secure;
	file_capabilities file_caps;
	bool secureexec;
};

/* What the current task may do once it runs image, for one that has to know before it does. */
extern int exec_image_cred(const exec_image*image,struct perm_cred*cred);

struct exec_request{
	const char*path;
	char*const*argv;
	char*const*envp;
	const char*format;
	void*context;
	uint32_t file_flags;
	uint32_t format_flags;
	/*
	 * The process shares its state with others that go on as before: its
	 * set-user-id and set-group-id bits are not honoured, and what the
	 * image is told of its ids, AT_SECURE among them, says so.
	 */
	bool no_set_id;
};

struct exec_loader_handler{
	const char*name;
	/* Explicit format loaders can read firmware on filesystems without Unix X bits.
	 * Autodetected process execution always requires executable-file permission. */
	exec_file_access file_access;
	int(*probe)(file*fo);
	int(*init)(exec_loader*ld);
	int(*load_head)(exec_loader*ld);
	int(*prepare)(exec_loader*ld,const exec_request*request,exec_image*image);
	int(*fini)(exec_loader*ld);
};
#define HAVE_exec_loader_handler

struct exec_loader{
	int refcnt;
	file*file;
	exec_type exec;
	const exec_loader_handler*hand;
	void*userdata;
};
#define HAVE_exec_loader

extern exec_loader*exec_loader_new_with(const exec_loader_handler*hand);
extern exec_loader*exec_loader_new(const char*name);
extern void exec_loader_unref(exec_loader*ld);
extern int exec_loader_load_path(exec_loader*ld,const char*path);
extern exec_loader*exec_loader_new_path(const char*path);
extern const exec_loader_handler*exec_loader_probe(file*f);
extern exec_loader*exec_loader_new_file(file*f);
extern int exec_loader_load_file(exec_loader*ld,file*f);
extern int exec_image_prepare(const char*path,char*const argv[],char*const envp[],exec_image*image);
extern int exec_image_prepare_file(file*f,const exec_request*request,exec_image*image);
extern int exec_image_prepare_request(const exec_request*request,exec_image*image);
extern struct task*user_task_create_format_args(
	const char*name,const char*path,char*const argv[],char*const envp[],
	const char*format,void*context,void(*release_context)(void*)
);
extern struct task*user_task_create_format_args_with_flags(
	const char*name,const char*path,char*const argv[],char*const envp[],
	const char*format,void*context,void(*release_context)(void*),
	uint32_t file_flags,uint32_t format_flags
);
/* Transfer a prepared image on success; failure leaves the caller's ownership intact. */
extern struct task*user_task_create_image(const char*name,exec_image*image);
/* Set standard streams before task_start(); each stream gets a reference. */
extern int user_task_set_stdio(struct task *task, file *input, file *output, file *error);
/* Load this open file rather than opening the path; set before task_start(). */
extern int user_task_set_image(struct task *task, file *image);
extern int user_task_discard(struct task*task);
extern void exec_image_discard(exec_image*image);
extern int exec_task_adopt(struct task*owner,exec_image*image);
extern void exec_task_release(struct task*owner);
/* Stage private fd and signal tables, then publish both without failing late. */
extern int task_exec_unshare(struct task*task);
extern bool exec_task_owns_syscall(const struct task*owner,const struct cpu_context*context);
extern bool exec_task_syscall(struct task*owner,struct cpu_context*context);
extern bool exec_task_fault(struct task*owner,struct cpu_context*context);
extern exec_fast_result exec_task_fast_trap(struct task*owner,struct cpu_context*context);
extern bool exec_task_memory_fault(struct task*owner,struct cpu_context*context);
/* ENOSYS leaves ordinary user addressing to MM. Any other result is final. */
extern int exec_task_memory_access(struct task*owner,struct mm_struct*mm,const exec_memory_access*access);
/* Whether exec_task_memory_access would hand the owner's accesses to its binding. */
extern bool exec_task_memory_delegated(struct task*owner);
extern void exec_task_resume(struct task*owner,struct cpu_context*context);
extern void exec_task_resume_retry(struct task*owner,struct cpu_context*context);

#if defined(INITDATA)&&defined(HAVE_exec_loader_handler)
#define REGISTER_EXEC_HANDLER(_key) \
	static const exec_loader_handler exec_loader_handler_##_key;\
	INITDATA(exec_loader_handler_##_key,INITDATA_EXEC_HANDLER,&exec_loader_handler_##_key);\
	static const exec_loader_handler exec_loader_handler_##_key=
#endif
#ifdef __cplusplus
}
#endif
#endif
