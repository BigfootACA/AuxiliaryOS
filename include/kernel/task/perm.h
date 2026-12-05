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
 * Root, an effective uid of 0, may do anything, except run a file that
 * nobody may execute.
 */
#ifndef _KERNEL_TASK_PERM_H
#define _KERNEL_TASK_PERM_H
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<linux/posix_acl_xattr.h>
#include<kernel/task/task.h>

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
// the permission bits of a mode, those a list stands for
#define PERM_MODE_BITS 0777U
// entries one list holds at most
#define PERM_ACL_MAX 128U

// who asks: effective ids, supplementary groups and capabilities
typedef struct perm_cred{
	uint32_t uid;
	uint32_t gid;
	uint32_t ngroups;
	uint32_t groups[TASK_NGROUPS];
	uint64_t caps;
	/* IPC bus the credential came from, 0 for kernel or file access. */
	uint64_t bus;
	uint8_t role;
	char unit[64];
	char role_unit[64];
	uint64_t service_grants;
}perm_cred;

// a checked list, sorted by tag and id, never changed once made
typedef struct perm_acl{
	unsigned refs;
	uint32_t count;
	struct posix_acl_xattr_entry ent[];
}perm_acl;

// kernel/task/perm.c: the current task's, root's for no task
extern void perm_cred_current(perm_cred*cred);
extern void perm_cred_task(perm_cred*cred,const task*t);
extern bool perm_cred_in_group(const perm_cred*cred,uint32_t gid);

header_func bool perm_capable(const perm_cred*cred,unsigned cap){
	return (cred->caps&(1ULL<<cap))!=0;
}

/*
 * Whether cred may do want (PERM_READ, PERM_WRITE, PERM_EXEC, PERM_RUN) to
 * what uid and gid own with mode and acl, which may be NULL: 0 or EACCES.
 */
extern int perm_check(const perm_cred*cred,uint32_t uid,uint32_t gid,uint32_t mode,const perm_acl*acl,uint32_t want);

// whether cred owns the inode or holds CAP_FOWNER
extern bool perm_is_owner(const perm_cred*cred,uint32_t uid);

/*
 * Whether cred belongs to gid or holds CAP_CHOWN.
 */
extern bool perm_may_chgrp(const perm_cred*cred,uint32_t gid);

extern perm_acl*perm_acl_get(perm_acl*acl);
extern void perm_acl_put(perm_acl*acl);

/*
 * A list from its extended attribute form, sorted and checked: EINVAL when
 * it is not a valid list. A header with no entries is no list, *out NULL.
 */
extern int perm_acl_parse(const void*data,size_t len,perm_acl**out);

// the permission bits a list stands for: its owner, mask or group, and other entries
extern uint32_t perm_acl_mode(const perm_acl*acl);

// whether a list says no more than its mode would: only the three base entries
extern bool perm_acl_minimal(const perm_acl*acl);

// how long its extended attribute form is
extern size_t perm_acl_size(const perm_acl*acl);

/*
 * Its extended attribute form into buf, perm_acl_size() long. For an access
 * list kept with a mode, the owner, mask and other entries say what mode
 * does; NULL writes a default list as it is.
 */
extern void perm_acl_write(const perm_acl*acl,const uint32_t*mode,void*buf);

/*
 * What a new file in a folder with default list dflt gets, as POSIX says:
 * *mode, the permissions it was made with, umask not applied, is narrowed
 * by the list, and *access is the access list it has, NULL when the mode
 * says it all.
 */
extern int perm_acl_inherit(const perm_acl*dflt,uint32_t*mode,perm_acl**access);

#ifdef __cplusplus
}
#endif
#endif
