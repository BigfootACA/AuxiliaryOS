/*
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * An access control list as an extended attribute holds it: a header and
 * the entries, little endian, the way getfacl and setfacl read and write
 * system.posix_acl_access and system.posix_acl_default. IPCBUS takes an
 * object's list in the same form.
 */

#ifndef _UAPI_LINUX_POSIX_ACL_XATTR_H
#define _UAPI_LINUX_POSIX_ACL_XATTR_H

#include<stddef.h>
#include<stdint.h>
#include<linux/posix_acl.h>

#define POSIX_ACL_XATTR_VERSION 0x0002

#define XATTR_NAME_POSIX_ACL_ACCESS  "system.posix_acl_access"
#define XATTR_NAME_POSIX_ACL_DEFAULT "system.posix_acl_default"

struct posix_acl_xattr_entry{
	uint16_t e_tag;
	uint16_t e_perm;
	// the user or group of ACL_USER and ACL_GROUP, ACL_UNDEFINED_ID otherwise
	uint32_t e_id;
};

struct posix_acl_xattr_header{
	uint32_t a_version;
};

static inline size_t posix_acl_xattr_size(size_t count){
	return sizeof(struct posix_acl_xattr_header)+count*sizeof(struct posix_acl_xattr_entry);
}

#endif
