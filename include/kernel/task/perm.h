/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Unix permissions and POSIX access control lists
 *
 * One rule for everything that has an owner, a group and permission bits,
 * files and IPCBUS objects alike. The bits say what the owner, the group
 * and everyone else may do; an access control list adds named users and
 * groups, whose permissions the list's mask limits.
 *
 * As on Linux, the mode stays the authority for the owner, for everyone
 * else and, once there is a list, for its mask, which takes the place of
 * the group bits: changing the mode changes what the list says of them,
 * and setting a list sets the mode. A list kept with a mode therefore
 * always has named entries and a mask; one of only the three base entries
 * says no more than the mode and is not kept.
 *
 */
#ifndef _KERNEL_TASK_PERM_H
#define _KERNEL_TASK_PERM_H
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/task/perm-acl.h>
#include<kernel/task/task.h>
#include<kernel/security/subject.h>
#include<kernel/task/ptrace.h>

#ifdef __cplusplus
extern "C"{
#endif

#define PERM_READ  ACL_READ
#define PERM_WRITE ACL_WRITE
#define PERM_EXEC  ACL_EXECUTE
// with PERM_EXEC: execute a nondirectory, rather than search a directory
#define PERM_RUN   0x8U
#define PERM_ACCESS 0x10U
#define PERM_CHDIR 0x20U
#define PERM_DIRECTORY 0x40U
// the permission bits of a mode, those a list stands for
#define PERM_MODE_BITS 0777U
// entries one list holds at most
#define PERM_ACL_MAX 128U

/* A bounded credential can retain an id while marking that id unavailable. */
#define PERM_CRED_UID_INVALID  0x01U
#define PERM_CRED_GID_INVALID  0x02U
#define PERM_CRED_RUID_INVALID 0x04U
#define PERM_CRED_RGID_INVALID 0x08U

// who asks: effective and real ids, groups, and effective/permitted caps
typedef struct perm_cred{
	struct security_identity security;
	uint32_t uid;
	/* Real uid, which only the full root test looks at. */
	uint32_t ruid;
	uint32_t suid;
	uint32_t gid;
	uint32_t rgid;
	uint64_t caps;
	uint32_t ngroups;
	uint32_t groups[TASK_NGROUPS];
	pid_t sid;
	uint64_t generation;
	uint64_t permitted;
	/* IPC bus the credential came from, 0 for kernel or file access. */
	uint64_t bus;
	const struct mm_struct*mm;
	uint64_t app;
	uint8_t role;
	bool kernel;
	char unit[64];
	char role_unit[64];
	uint64_t service_grants;
	uint8_t invalid;
}perm_cred;

// kernel/task/perm.c: the current task's, root's for no task
extern void perm_cred_current(perm_cred*cred);
extern void perm_cred_task(perm_cred*cred,const task*t);
/* Until it is set back to what this returns, the current task's permissions are
 * asked of cred, which has to stay as it is; NULL is the task's own. */
extern const perm_cred*perm_override_set(const perm_cred*cred);
extern bool perm_cred_capable(const perm_cred*cred,uint32_t cap);
/* A live task with the same start identity, copied under the scheduler lock. */
extern bool perm_cred_lookup_pid(pid_t pid,uint64_t start_ns,perm_cred*cred);
extern bool perm_cred_lookup(pid_t pid,uint64_t start_ns,perm_cred*cred,task_ptrace_creds*ptrace);
extern bool perm_cred_in_group(const perm_cred*cred,uint32_t gid);

extern bool perm_capable(const perm_cred*cred,unsigned cap);

/*
 * Whether cred may do want (PERM_READ, PERM_WRITE, PERM_EXEC, PERM_RUN) to
 * what uid and gid own with mode and acl, which may be NULL: 0 or EACCES.
 */
extern int perm_check(const perm_cred*cred,uint32_t uid,uint32_t gid,uint32_t mode,const perm_acl*acl,uint32_t want);
/* DAC bits and ACLs only, without privileged overrides. */
extern int perm_check_dac(const perm_cred*cred,uint32_t uid,uint32_t gid,uint32_t mode,const perm_acl*acl,uint32_t want);

// whether cred owns the inode or holds CAP_FOWNER
extern bool perm_is_owner(const perm_cred*cred,uint32_t uid);

/*
 * Whether cred belongs to gid or holds CAP_CHOWN.
 */
extern bool perm_may_chgrp(const perm_cred*cred,uint32_t gid);

#ifdef __cplusplus
}
#endif
#endif
