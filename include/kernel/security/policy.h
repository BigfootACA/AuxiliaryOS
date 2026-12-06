/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_SECURITY_POLICY_H
#define _KERNEL_SECURITY_POLICY_H
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define MAC_POLICY_MAX_SIZE (16U*1024*1024)
#define MAC_POLICY_MAX_SECTION (8U*1024*1024)
#define MAC_CONTEXT_MAX 512
#define MAC_CATEGORY_MAX 256
#define MAC_NONE UINT32_MAX

struct mac_policy;
struct mac_class {
	const char *name;
	const char *const *permissions;
	unsigned count;
};
struct mac_context {
	uint32_t user,role,type,level;
	uint64_t categories[MAC_CATEGORY_MAX/64];
};
struct mac_decision {
	uint64_t allowed,auditallow,dontaudit;
};

extern int mac_policy_parse(const void *data,size_t size,uint64_t previous,
	const struct mac_class *schema,unsigned classes,struct mac_policy **result);
extern void mac_policy_free(struct mac_policy *policy);
extern uint64_t mac_policy_serial(const struct mac_policy *policy);
extern int mac_context_parse(const struct mac_policy *policy,const char *text,
	struct mac_context *context);
extern int mac_policy_decide(const struct mac_policy *policy,
	const struct mac_context *source,const struct mac_context *target,
	uint32_t class_id,struct mac_decision *decision);
extern uint32_t mac_policy_transition(const struct mac_policy *policy,unsigned kind,
	uint32_t source,uint32_t target,uint32_t class_id,const char *name);
extern const char *mac_policy_label(const struct mac_policy *policy,unsigned kind,
	const char *key);
extern int mac_policy_boolean(struct mac_policy *policy,const char *name,bool value);
#endif
