/*
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * POSIX access control lists, as Linux numbers them
 */

#ifndef _UAPI_LINUX_POSIX_ACL_H
#define _UAPI_LINUX_POSIX_ACL_H

#define ACL_UNDEFINED_ID ((unsigned int)-1)

// the two lists a directory may have
#define ACL_TYPE_ACCESS  0x8000
#define ACL_TYPE_DEFAULT 0x4000

// e_tag: who an entry is about
#define ACL_USER_OBJ  0x01
#define ACL_USER      0x02
#define ACL_GROUP_OBJ 0x04
#define ACL_GROUP     0x08
#define ACL_MASK      0x10
#define ACL_OTHER     0x20

/* AuxiliaryOS ACL principal for a service holding the named grant. */
#define ACL_USER_SERVICE_CAPABILITY ((unsigned int)0xfffffffd)

// e_perm
#define ACL_READ    0x04
#define ACL_WRITE   0x02
#define ACL_EXECUTE 0x01

#endif
