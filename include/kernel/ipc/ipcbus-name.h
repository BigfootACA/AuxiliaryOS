/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS path and name validation, shared by the namespace, policy and the
 * host fuzz test.
 */
#ifndef _KERNEL_IPC_IPCBUS_NAME_H
#define _KERNEL_IPC_IPCBUS_NAME_H
#include<stdbool.h>
#include<sys/ipcbus.h>

#ifdef __cplusplus
extern "C"{
#endif

/*
 * A path is "/" or slash separated components of [A-Za-z0-9_.-], none of
 * them "." or "..", so that a path never means two things. A name is one
 * such component.
 */
extern int ipcbus_check_names(const char*path,const char*name);

// a path alone, as a prefix
extern int ipcbus_check_path(const char*path);

// whether path names the kernel's own namespace or something under it
extern bool ipcbus_kernel_name(const char*path);

#ifdef __cplusplus
}
#endif
#endif
