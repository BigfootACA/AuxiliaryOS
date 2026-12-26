/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Mount namespace: one visible tree of mount edges.
 */
#ifndef _KERNEL_NS_MNT_H
#define _KERNEL_NS_MNT_H
#include<defines.h>
#include<list.h>
#include<kernel/ns/namespace.h>
#ifdef __cplusplus
extern "C"{
#endif
typedef struct mnt_namespace mnt_namespace;
struct file;
struct fs_context;

struct mnt_namespace{
	ns_common ns;
	/* Every live namespace, for cross-namespace mount propagation. */
	list all;
	/* Mount edges in this namespace; protected by the filesystem mount lock. */
	list*mounts;
	/* The task root at namespace creation, held by reference. */
	struct file*root;
};

/* Referenced current mount namespace; the caller drops it with ns_put(). */
extern mnt_namespace*mnt_ns_current(void);
extern struct file*mnt_ns_root(mnt_namespace*ns);
/* Referenced snapshot of live mount namespaces; free() the array. */
extern int mnt_ns_snapshot(mnt_namespace***out,size_t*count);

/*
 * Takes the mount path lock for a copy of from, once no rename under way would
 * move a mount of it; a fatal signal ends the wait.
 */
struct mount_remove_guard;
extern int filesystem_mount_clone_begin(mnt_namespace*from,struct mount_remove_guard**out);
extern void filesystem_mount_clone_end(struct mount_remove_guard*guard);
/* Filesystem-side table copy and teardown for namespace lifetime. */
extern int filesystem_mount_namespace_clone(mnt_namespace*from,mnt_namespace*to);
extern int mnt_ns_rebind_fs(mnt_namespace*ns,struct fs_context*ctx);
extern void filesystem_mount_namespace_release(mnt_namespace*ns);
extern uint32_t filesystem_mount_namespace_count(mnt_namespace*ns);
#ifdef __cplusplus
}
#endif
#endif
