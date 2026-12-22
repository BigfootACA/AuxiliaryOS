/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_SECURITY_MAC_H
#define _KERNEL_SECURITY_MAC_H
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

struct task;
struct mac_access_decision {
	uint64_t allowed,auditallow,dontaudit,generation;
	bool domain_permissive;
};
/* Cache by SID pair, class and generation; consult mode/lock on each use. */
extern int mac_compute_av(uint32_t source,uint32_t target,uint32_t class_id,
	struct mac_access_decision *decision);
extern void mac_bootstrap(void);
extern uint32_t mac_task_sid(const struct task *task);
extern int mac_task_set_new_exec(struct task *task,const char *context);
extern int mac_context_to_sid(const char *text,uint32_t *sid);
extern int mac_sid_to_context(uint32_t sid,void *value,size_t *size);
extern uint64_t mac_active_serial(void);
extern uint64_t mac_active_generation(void);
extern uint64_t mac_denial_count(void);
extern unsigned mac_get_mode(void);
extern bool mac_policy_locked(void);
extern int mac_set_mode(unsigned mode);
extern int mac_set_domain_permissive(uint32_t sid,bool value);
#endif
