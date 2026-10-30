/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_NS_NSFS_H
#define _KERNEL_NS_NSFS_H
#include<defines.h>
#include<kernel/ns/namespace.h>
#ifdef __cplusplus
extern "C"{
#endif
struct file;
/* A namespace handle: the returned file owns a reference to ns. */
extern int nsfs_file_open(ns_common*ns,struct file**out);
/* Does fo name a namespace handle? */
extern bool nsfs_file_is(const struct file*fo);
/* The namespace a handle refers to, referenced, or NULL. */
extern ns_common*nsfs_file_get_ns(const struct file*fo);
#ifdef __cplusplus
}
#endif
#endif
