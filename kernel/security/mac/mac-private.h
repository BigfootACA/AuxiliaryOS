/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _MAC_PRIVATE_H
#define _MAC_PRIVATE_H
#include <kernel/security/mac.h>
#include <kernel/security/security.h>
#include <kernel/security/subject.h>
#include <linux/lsm.h>
#include "policy-private.h"

#define MAC_SID_KERNEL 1U
#define MAC_SID_UNLABELED 2U
#define MAC_SID_INIT 3U
#define MAC_SID_SECURITY 4U
#define MAC_SID_FILE 5U
#define MAC_SID_DEVICE 6U
#define MAC_SID_BUS 7U
#define MAC_SID_MAX 4096U
#define MAC_MODULE_ID LSM_ID_AUXTE
struct mac_cred { uint32_t sid,previous,exec,fscreate,sockcreate; };
struct mac_file { uint32_t opener,device; };
struct mac_superblock { uint32_t context; };
struct file;
extern const struct security_operations mac_operations;
extern struct mac_cred *mac_task_cred(const struct task *task);
extern int mac_check(uint32_t source,uint32_t target,const char *class_name,const char *permission);
extern int mac_check_noaudit(uint32_t source,uint32_t target,const char *class_name,const char *permission);
extern bool mac_allowed(uint32_t source,uint32_t target,const char *class_name,const char *permission);
extern int mac_avc_lookup(uint32_t source,uint32_t target,uint32_t class_id,struct mac_access_decision *out);
extern uint64_t mac_avc_generation(void);
extern void mac_avc_stats(uint64_t *hits,uint64_t *misses);
extern int mac_check_context(uint32_t source,const char *text,const char *class_name,const char *permission);
extern int mac_admin(const char *permission,bool verifier);
extern int mac_load_image(const void *data,size_t size);
extern int mac_validate_image(const void *data,size_t size);
extern int mac_update_test(void);
extern int mac_object_test(void);
extern int mac_vfs_test(bool enforcing);
extern int mac_avc_test(uint32_t source,uint32_t target);
extern int mac_avc_flood_test(uint32_t source,uint32_t target);
extern int mac_change_boolean(const char *name,bool value);
extern uint32_t mac_match_label(unsigned kind,const char *key,uint32_t fallback);
extern int mac_transition(unsigned kind,uint32_t source,uint32_t target,
	const char *class_name,const char *name,uint32_t *result);
extern int mac_file_sid(struct file *file,uint32_t *sid);
extern int mac_file_default_sid(struct file *file,uint32_t *sid);
extern const char *mac_file_class(const struct file *file);
extern bool mac_policy_locked(void);
extern int mac_capable(const struct task *task,const struct security_identity *subject,unsigned cap,bool audit);
extern int mac_inode_readlink(struct file *file);
extern int mac_getselfattr(const struct task *task,unsigned attr,void *value,size_t *size,uint64_t *flags);
extern int mac_setselfattr(struct task *task,unsigned attr,const void *value,size_t size,uint64_t flags);
extern int mac_getpeersec(struct socket *socket,void *value,size_t *size);
extern int mac_getsecurity(struct file *file,const char *name,void *value,size_t capacity,size_t *length);
#define SECURITY_HOOK(ret,name,params,args) extern ret mac_##name params;
#include <kernel/security/hook-defs.h>
#undef SECURITY_HOOK
#endif
