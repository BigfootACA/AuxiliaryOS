#ifndef _KERNEL_SECURITY_AUDIT_H
#define _KERNEL_SECURITY_AUDIT_H

#include <stdbool.h>
#include <stdint.h>
#include <kernel/security/policy.h>

struct security_audit_record {
	uint64_t seq, time_ns, count, first_ns, last_ns;
	uint32_t pid, tgid, uid, euid, cap;
	int32_t result;
	int64_t syscall_nr;
	char type[24], comm[32], exe[128], scontext[MAC_CONTEXT_MAX], tcontext[MAC_CONTEXT_MAX], tclass[32];
	char perms[64], object[128], arch[16];
	bool permissive, kmsg, replay_only;
};

static inline int security_audit_errno(int result)
{
	return result < 0 && result >= -4095 ? -result : result;
}

extern void security_audit_record(const struct security_audit_record *record);
extern void security_audit_avc(uint32_t sid,const char *source,const char *target,
	const char *class_name,const char *permission,bool denied,bool permissive,bool kmsg);
extern void security_audit_hook(const char *hook, int result);

#endif
