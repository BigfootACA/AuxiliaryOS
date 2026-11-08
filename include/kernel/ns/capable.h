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
struct task;

/* The capabilities this kernel models, numbered as Linux does. */
#define NS_CAP_FOWNER    3U
#define NS_CAP_SETPCAP   8U
#define NS_CAP_NET_BIND_SERVICE 10U
#define NS_CAP_NET_ADMIN 12U
#define NS_CAP_NET_RAW   13U
#define NS_CAP_IPC_LOCK  14U
#define NS_CAP_IPC_OWNER 15U
#define NS_CAP_SYS_PTRACE 19U
#define NS_CAP_SYS_ADMIN 21U
#define NS_CAP_SYS_NICE  23U
#define NS_CAP_SYS_BOOT  22U
#define NS_CAP_SYS_TIME  25U
#define NS_CAP_SYSLOG    34U
#define NS_CAP_LAST      40U
/* Every capability this kernel models. */
#define NS_CAP_FULL ((1ULL<<(NS_CAP_LAST+1))-1)

/*
 * Whether the caller has cap in ns.  A NULL ns means the initial user
 * namespace, which owns namespaces created from the initial context.
 * User namespaces are not implemented, so capabilities held in the initial
 * namespace are what counts; a namespace owned by another user namespace
 * fails closed.
 */
extern bool ns_capable(const struct ns_common*ns,uint32_t cap);
/* Whether t holds cap in its effective set. */
extern bool task_capable(const struct task*t,uint32_t cap);
#ifdef __cplusplus
}
#endif
#endif
