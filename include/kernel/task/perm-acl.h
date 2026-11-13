/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * POSIX access control list encoding, independent of the task code that
 * checks one. The same parser runs in the kernel and in the host fuzz test.
 */
#ifndef _KERNEL_TASK_PERM_ACL_H
#define _KERNEL_TASK_PERM_ACL_H
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<linux/posix_acl_xattr.h>

#ifdef __cplusplus
extern "C"{
#endif

// entries one list holds at most
#define PERM_ACL_MAX 128U

// a checked list, sorted by tag and id, never changed once made
typedef struct perm_acl{
	unsigned refs;
	uint32_t count;
	struct posix_acl_xattr_entry ent[];
}perm_acl;

/*
 * Which list an xattr name is: ACL_TYPE_ACCESS, ACL_TYPE_DEFAULT, 0 for a
 * name there is nothing under, or -EINVAL/-ERANGE for no usable name.
 */
extern int perm_acl_xattr_type(const char*name);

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
