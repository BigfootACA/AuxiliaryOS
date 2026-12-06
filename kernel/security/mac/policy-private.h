/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _MAC_POLICY_PRIVATE_H
#define _MAC_POLICY_PRIVATE_H
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/security/policy.h>

struct mac_section { const unsigned char *data; uint32_t count; size_t size; };
struct mac_policy {
	unsigned char *data;
	size_t size;
	uint64_t serial;
	struct mac_section section[18];
	bool *booleans;
	uint32_t *heads,*next;
	unsigned buckets;
};
static inline uint32_t mac_u32(const void *pointer)
{
	const unsigned char *p=pointer;
	return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
}
static inline uint64_t mac_u64(const void *pointer)
{
	const unsigned char *p=pointer;
	return mac_u32(p)|(uint64_t)mac_u32(p+4)<<32;
}
static inline const unsigned char *mac_record(const struct mac_policy *p,unsigned section,unsigned index,unsigned width)
{
	return p->section[section].data+(size_t)index*width;
}
static inline bool mac_range(uint32_t first,uint32_t count,uint32_t total)
{
	return first<=total&&count<=total-first;
}
extern const char *mac_string(const struct mac_policy *policy,uint32_t offset);
extern uint32_t mac_symbol(const struct mac_policy *policy,unsigned section,const char *name);
extern int mac_expression_validate(const struct mac_policy *policy,unsigned section,uint32_t first,uint32_t count);
extern bool mac_condition(const struct mac_policy *policy,uint32_t condition);
extern bool mac_constraint(const struct mac_policy *policy,uint32_t first,uint32_t count,
	const struct mac_context *source,const struct mac_context *target);
extern int mac_digest(const void *data,size_t size,unsigned char digest[32]);
extern bool mac_context_key(unsigned kind,const char *key);
#endif
