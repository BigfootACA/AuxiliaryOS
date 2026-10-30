/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Capability checks against a namespace's owning user namespace.
 */
#ifndef _KERNEL_NS_CAPABLE_H
#define _KERNEL_NS_CAPABLE_H
#include<defines.h>
#include<stdint.h>
#ifdef __cplusplus
extern "C"{
#endif
struct ns_common;

/* The one capability represented by the current credential model. */
#define NS_CAP_SYS_ADMIN 21U

/*
 * Whether the caller has cap in ns.  A NULL ns means the initial user
 * namespace, which owns namespaces created from the initial context.
 * User namespaces are not implemented, so only initial-namespace root has
 * capabilities; a namespace owned by another user namespace fails closed.
 */
extern bool ns_capable(const struct ns_common*ns,uint32_t cap);
#ifdef __cplusplus
}
#endif
#endif
