/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Filesystem context shared by CLONE_FS and process creation.
 */
#ifndef _KERNEL_TASK_FS_H
#define _KERNEL_TASK_FS_H
#include<defines.h>
#include<sys/types.h>
#include<kernel/core/spinlock.h>
#ifdef __cplusplus
extern "C"{
#endif
typedef struct fs_context fs_context;
struct file;

struct fs_context{
	int refs;
	/* Serializes root, working directory and umask together with sharing. */
	spinlock lock;
	/* Referenced. A NULL root falls back to the boot filesystem root. */
	struct file*root;
	struct file*cwd;
	mode_t umask;
};

extern fs_context*fs_context_new(struct file*root,struct file*cwd,mode_t umask);
extern fs_context*fs_context_get(fs_context*ctx);
extern void fs_context_put(fs_context*ctx);
extern fs_context*fs_context_clone(const fs_context*ctx);
extern struct file*fs_context_get_root(fs_context*ctx);
extern struct file*fs_context_get_cwd(fs_context*ctx);
extern mode_t fs_context_get_umask(fs_context*ctx);
extern int fs_context_set_root(fs_context*ctx,struct file*root);
extern int fs_context_set_cwd(fs_context*ctx,struct file*cwd);
extern mode_t fs_context_set_umask(fs_context*ctx,mode_t mask);
/* Replace root and working directory in one filesystem-context transaction. */
extern int fs_context_pivot(
	fs_context*ctx,struct file*root,struct file*cwd
);
#ifdef __cplusplus
}
#endif
#endif
