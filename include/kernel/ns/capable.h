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
#define NS_CAP_DAC_OVERRIDE 1U

/* The capabilities this kernel models, numbered as Linux does. */
#define NS_CAP_CHOWN 0U
#define NS_CAP_DAC_OVERRIDE 1U
#define NS_CAP_DAC_READ_SEARCH 2U
#define NS_CAP_FOWNER    3U
#define NS_CAP_FSETID    4U
#define NS_CAP_KILL      5U
#define NS_CAP_SETGID    6U
#define NS_CAP_SETUID    7U
#define NS_CAP_KILL 5U
#define NS_CAP_SETPCAP   8U
#define NS_CAP_NET_BIND_SERVICE 10U
#define NS_CAP_NET_ADMIN 12U
#define NS_CAP_NET_RAW   13U
#define NS_CAP_IPC_LOCK  14U
#define NS_CAP_IPC_OWNER 15U
#define NS_CAP_SYS_MODULE 16U
#define NS_CAP_SYS_CHROOT 18U
#define NS_CAP_SYS_PTRACE 19U
#define NS_CAP_SYS_ADMIN 21U
#define NS_CAP_SYS_NICE  23U
#define NS_CAP_SYS_RESOURCE 24U
#define NS_CAP_SYS_BOOT  22U
#define NS_CAP_SYS_TIME  25U
#define NS_CAP_SETFCAP   31U
#define NS_CAP_AUDIT_CONTROL 30U
#define NS_CAP_MKNOD 27U
#define NS_CAP_SYSLOG    34U
#define NS_CAP_MAC_ADMIN 33U
#define NS_CAP_AUDIT_READ 37U
#define NS_CAP_PERFMON   38U
#define NS_CAP_BLOCK_SUSPEND 36U
#define NS_CAP_LAST      40U
/* Every capability this kernel models. */
#define NS_CAP_FULL ((1ULL<<(NS_CAP_LAST+1))-1)

/* Linux securebits, with the lock that freezes each setting. */
#define SECBIT_NOROOT (1U << 0)
#define SECBIT_NOROOT_LOCKED (1U << 1)
#define SECBIT_NO_SETUID_FIXUP (1U << 2)
#define SECBIT_NO_SETUID_FIXUP_LOCKED (1U << 3)
#define SECBIT_KEEP_CAPS (1U << 4)
#define SECBIT_KEEP_CAPS_LOCKED (1U << 5)
#define SECBIT_NO_CAP_AMBIENT_RAISE (1U << 6)
#define SECBIT_NO_CAP_AMBIENT_RAISE_LOCKED (1U << 7)
#define SECURE_ALL_BITS                                                        \
	(SECBIT_NOROOT | SECBIT_NOROOT_LOCKED | SECBIT_NO_SETUID_FIXUP |       \
	 SECBIT_NO_SETUID_FIXUP_LOCKED | SECBIT_KEEP_CAPS |                    \
	 SECBIT_KEEP_CAPS_LOCKED | SECBIT_NO_CAP_AMBIENT_RAISE |               \
	 SECBIT_NO_CAP_AMBIENT_RAISE_LOCKED)
#define SECURE_ALL_LOCKS                                                       \
	(SECBIT_NOROOT_LOCKED | SECBIT_NO_SETUID_FIXUP_LOCKED |                \
	 SECBIT_KEEP_CAPS_LOCKED | SECBIT_NO_CAP_AMBIENT_RAISE_LOCKED)

/*
 * Whether the caller has cap in ns.  A NULL ns means the initial user
 * namespace.  Global callsites use task_capable(); namespace-local callsites
 * pass their owning namespace to ns_capable().  Both paths fail closed when
 * the caller lacks the capability.
 */
extern bool ns_capable(const struct ns_common*ns,uint32_t cap);
/* Whether t's capabilities are over the machine rather than a user namespace. */
extern bool task_initial_user_ns(const struct task*t);
/* Whether t holds cap in its effective set. */
extern bool task_capable(const struct task*t,uint32_t cap);
/*
 * The same answer for a probe that only picks a default, such as whether a
 * write clears set-id bits: a miss is no denial and emits no audit record.
 */
extern bool task_capable_noaudit(const struct task*t,uint32_t cap);
/* Whether the current task may perform kernel performance monitoring. */
extern bool perfmon_capable(void);
#ifdef __cplusplus
}
#endif
#endif
