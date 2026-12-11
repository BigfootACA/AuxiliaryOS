/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef KERNEL_FS_SYSFS_H
#define KERNEL_FS_SYSFS_H

#include<stdint.h>
#include<stddef.h>

typedef struct sysfs_attribute{
	const char*path;
	unsigned mode;
	uint32_t gid;
	void*context;
	int(*read)(void*context,uint64_t offset,void*buffer,size_t size,size_t*done);
	int(*get_size)(void*context,size_t*size);
	/* Optional: takes one whole write, as Linux store callbacks do; required for 0200. */
	int(*write)(void*context,const void*buffer,size_t size);
	/* A Linux-compatible sysfs relationship is a symbolic link, not a file. */
	const char*symlink_target;
}sysfs_attribute;

/* Attributes beneath existing sysfs directories. The descriptor pointer is the
 * publication identity: unregister retires only the publication registered by
 * that pointer. A stale descriptor cannot retire a later publication at the
 * same path; unregister returns ENOENT for it. Descriptor/path and context stay
 * alive until unregister returns; retirement then fences open files and waits
 * for callbacks already running before the context may be released. Later reads
 * and writes on those files fail with ENODEV. Callbacks run outside registry
 * locks and synchronize their own state. */
extern int sysfs_register_attribute(const sysfs_attribute*attribute);
extern int sysfs_unregister_attribute(const sysfs_attribute*attribute);
extern int sysfs_register_attributes(
	const sysfs_attribute*const*attributes,size_t count
);
extern int sysfs_unregister_attributes(
	const sysfs_attribute*const*attributes,size_t count
);
/* Whole store input: decimal digits plus at most one trailing newline. */
extern int sysfs_parse_u64(const void*buffer,size_t size,uint64_t*value);
extern int sysfs_parse_i64(const void*buffer,size_t size,int64_t*value);
extern int sysfs_parse_i64_base(
	const void*buffer,size_t size,unsigned base,int64_t*value
);
extern int sysfs_init(void);

#endif
