/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <defines.h>
#include <sys/types.h>
#include <stdio.h>
#include <kernel/core/cmdline.h>
#include <kernel/core/log.h>
#include <kernel/core/kernel.h>
#include <kernel/core/rcupdate.h>
#include <kernel/core/spinlock.h>
#include <kernel/fs/filesystem.h>
#include <kernel/mm/page.h>
#include <kernel/task/sync.h>
#include <kernel/task/task-api.h>
#include <generated/mac-classes.h>
#include "mac-private.h"

static const char *const permissions[AUXPOL_CLASS_COUNT][64]={
#define PERMISSION(c,b,cn,pn) [c][b]=#pn,
	AUXPOL_PERMISSION_LIST(PERMISSION)
#undef PERMISSION
};
static const struct mac_class schema[AUXPOL_CLASS_COUNT]={
#define CLASS(id,name,count) [id]={#name,permissions[id],count},
	AUXPOL_CLASS_LIST(CLASS)
#undef CLASS
};
struct mac_installed { struct rcu_head rcu; struct mac_policy *policy; uint64_t generation; };
static struct mac_installed *active;
static uint64_t published_generation;
static spinlock sid_lock;
static char *contexts[MAC_SID_MAX];
static unsigned sid_count;
static mutex update_lock=mutex_initiator("mac-update");
static uint64_t denial_count;
static unsigned mode=1;
static bool locked;
static char boot_mode[16]="permissive";
static const char *const initial_contexts[]={
	"system_u:system_r:kernel_t:s0","system_u:object_r:unlabeled_t:s0",
	"system_u:system_r:init_t:s0","system_u:object_r:security_t:s0",
	"system_u:object_r:file_t:s0","system_u:object_r:device_t:s0",
	"system_u:object_r:bus_t:s0",
};
REGISTER_CMDLINE(mac_mode) {
	.key="sec.mode=",.type=cmd_cb_str,
	.target.ptr=boot_mode,.val_len=sizeof(boot_mode),
};

static unsigned class_index(const char *name)
{
	for(unsigned i=0;i<AUXPOL_CLASS_COUNT;i++)if(!strcmp(name,schema[i].name))return i;
	return MAC_NONE;
}

static uint64_t permission_bit(unsigned class_id,const char *name)
{
	if(class_id==MAC_NONE)return 0;
	for(unsigned i=0;i<schema[class_id].count;i++)if(!strcmp(name,permissions[class_id][i]))return 1ULL<<i;
	return 0;
}

static const char *sid_text(uint32_t sid)
{
	unsigned count=__atomic_load_n(&sid_count,__ATOMIC_ACQUIRE);
	return sid&&sid<=count?contexts[sid-1]:NULL;
}

static int intern(const char *text,uint32_t *sid)
{
	uintn_t flags=spinlock_lock_irqsave(&sid_lock);
	for(unsigned i=0;i<sid_count;i++)if(!strcmp(contexts[i],text)){
		*sid=i+1;spinlock_unlock_irqrestore(&sid_lock,flags);return 0;
	}
	if(sid_count==MAC_SID_MAX){spinlock_unlock_irqrestore(&sid_lock,flags);return ENOSPC;}
	spinlock_unlock_irqrestore(&sid_lock,flags);
	size_t size=strlen(text)+1;
	/* Context lookup can hold an RCU read lock. Never reclaim here. */
	char *copy=mm_slab_alloc_flags(size,0);
	if(!copy)return ENOMEM;
	memcpy(copy,text,size);
	flags=spinlock_lock_irqsave(&sid_lock);
	for(unsigned i=0;i<sid_count;i++)if(!strcmp(contexts[i],text)){
		*sid=i+1;spinlock_unlock_irqrestore(&sid_lock,flags);mm_slab_free(copy);return 0;
	}
	if(sid_count==MAC_SID_MAX){
		spinlock_unlock_irqrestore(&sid_lock,flags);mm_slab_free(copy);return ENOSPC;
	}
	unsigned index=sid_count;
	contexts[index]=copy;
	__atomic_store_n(&sid_count,index+1,__ATOMIC_RELEASE);
	*sid=index+1;
	spinlock_unlock_irqrestore(&sid_lock,flags);
	return 0;
}

static const char *category_name(const struct mac_policy *policy,unsigned index)
{
	return mac_string(policy,mac_u32(mac_record(policy,14,index,4)));
}

static int context_sid(const struct mac_policy *policy,const char *text,uint32_t *sid)
{
	struct mac_context context;
	int error=mac_context_parse(policy,text,&context);
	if(error)return error;
	/* Category ordering must survive changes to policy symbol indices. */
	const char *user=context.user==0?"system_u":context.user==1?"user_u":"app_u";
	const char *role=context.role==0?"object_r":context.role==1?"system_r":context.role==2?"user_r":"app_r";
	char canonical[MAC_CONTEXT_MAX];
	int length=snprintf(canonical,sizeof(canonical),"%s:%s:%s:%s",user,role,
		mac_string(policy,mac_u32(mac_record(policy,4,context.type,8))),
		mac_string(policy,mac_u32(mac_record(policy,15,context.level,16))));
	if(length<0||(unsigned)length>=sizeof(canonical))return E2BIG;
	unsigned char order[MAC_CATEGORY_MAX];
	unsigned count=0;
	for(unsigned i=0;i<MAC_CATEGORY_MAX;i++)if(context.categories[i/64]&(1ULL<<(i%64))){
		unsigned at=count;
		const char *name=category_name(policy,i);
		while(at&&strcmp(name,category_name(policy,order[at-1]))<0){order[at]=order[at-1];at--;}
		order[at]=(unsigned char)i;count++;
	}
	for(unsigned i=0;i<count;i++){
		int added=snprintf(canonical+length,sizeof(canonical)-length,"%c%s",i?',':':',category_name(policy,order[i]));
		if(added<0||(unsigned)added>=sizeof(canonical)-length)return E2BIG;
		length+=added;
	}
	return intern(canonical,sid);
}

int mac_context_to_sid(const char *text,uint32_t *sid)
{
	rcu_read_lock();
	struct mac_installed *installed=rcu_dereference(active);
	int error=installed?context_sid(installed->policy,text,sid):EAGAIN;
	rcu_read_unlock();
	return error;
}

int mac_sid_to_context(uint32_t sid,void *value,size_t *size)
{
	const char *text=sid_text(sid);
	if(!text)return EINVAL;
	size_t capacity=*size;
	*size=strlen(text)+1;
	if(capacity<*size)return E2BIG;
	memcpy(value,text,*size);
	return 0;
}

struct mac_cred *mac_task_cred(const struct task *task)
{
	return task?security_blob_get(task->cred_security,SECURITY_BLOB_CRED,&mac_operations):NULL;
}

uint32_t mac_task_sid(const struct task *task)
{
	bool lock=task&&task!=task_current()&&!sched_lock_held();
	if(lock)sched_lock_acquire();
	struct mac_cred *cred=mac_task_cred(task);
	uint32_t sid=cred&&cred->sid?__atomic_load_n(&cred->sid,__ATOMIC_RELAXED):MAC_SID_KERNEL;
	if(lock)sched_lock_release();
	return sid;
}

static bool boolean(const struct mac_policy *policy,const char *name)
{
	unsigned index=mac_symbol(policy,9,name);
	return index!=MAC_NONE&&policy->booleans[index];
}

static bool domain_permissive(const struct mac_policy *policy,const struct mac_context *context)
{
	char name[MAC_CONTEXT_MAX];
	const char *type=mac_string(policy,mac_u32(mac_record(policy,4,context->type,8)));
	if(snprintf(name,sizeof(name),"permissive_%s",type)>=(int)sizeof(name))return false;
	return boolean(policy,name);
}

static int compute_av(const char *from,const char *to,uint32_t class_id,struct mac_access_decision *out)
{
	*out=(struct mac_access_decision){0};
	struct mac_context a,b;
	struct mac_decision decision;
	rcu_read_lock();
	struct mac_installed *installed=rcu_dereference(active);
	int error=!installed?EAGAIN:from&&to?mac_context_parse(installed->policy,from,&a):EINVAL;
	if(!error)error=mac_context_parse(installed->policy,to,&b);
	if(!error)error=mac_policy_decide(installed->policy,&a,&b,class_id,&decision);
	if(!error){
		out->allowed=decision.allowed;out->auditallow=decision.auditallow;out->dontaudit=decision.dontaudit;
		out->generation=installed->generation;out->domain_permissive=domain_permissive(installed->policy,&a);
	}
	rcu_read_unlock();
	return error;
}

int mac_compute_av(uint32_t source,uint32_t target,uint32_t class_id,struct mac_access_decision *out)
{
	return compute_av(sid_text(source),sid_text(target),class_id,out);
}

static int check(uint32_t source,uint32_t target,const char *text,const char *class_name,const char *permission,bool strict,bool audit)
{
	if(!strict&&!mac_get_mode()&&!mac_policy_locked())return 0;
	unsigned class_id=class_index(class_name);
	uint64_t bit=permission_bit(class_id,permission);
	struct mac_access_decision av;
	int error=text?compute_av(sid_text(source),text,class_id,&av):mac_avc_lookup(source,target,class_id,&av);
	if(error==EAGAIN&&!strict)return 0;
	bool denied=error||!bit||!(av.allowed&bit);
	if(!denied&&!(av.auditallow&bit))return 0;
	bool permissive=denied&&!strict&&!mac_policy_locked()&&(mac_get_mode()==1||av.domain_permissive);
	if(audit){
		if(denied)__atomic_add_fetch(&denial_count,1,__ATOMIC_RELAXED);
		security_audit_avc(source,sid_text(source),text?:sid_text(target),class_name,permission,
			denied,permissive,!(av.dontaudit&bit));
	}
	return denied&&!permissive?EACCES:0;
}

int mac_check(uint32_t source,uint32_t target,const char *class_name,const char *permission)
{
	return check(source,target,NULL,class_name,permission,false,true);
}

int mac_check_noaudit(uint32_t source,uint32_t target,const char *class_name,const char *permission)
{
	return check(source,target,NULL,class_name,permission,false,false);
}

bool mac_allowed(uint32_t source,uint32_t target,const char *class_name,const char *permission)
{
	unsigned class_id=class_index(class_name);
	uint64_t bit=permission_bit(class_id,permission);
	struct mac_access_decision decision;
	/* Privilege exceptions require an explicit grant and do not audit a miss. */
	return bit&&!mac_avc_lookup(source,target,class_id,&decision)&&(decision.allowed&bit)==bit;
}

int mac_check_context(uint32_t source,const char *text,const char *class_name,const char *permission)
{
	struct mac_context context;
	rcu_read_lock();
	struct mac_installed *installed=rcu_dereference(active);
	int error=installed?mac_context_parse(installed->policy,text,&context):EAGAIN;
	rcu_read_unlock();
	return error?error:check(source,0,text,class_name,permission,false,true);
}

int mac_capable(const struct task *task,const struct security_identity *subject,unsigned cap,bool audit)
{
	unsigned class_id=class_index("capability");
	if(class_id==MAC_NONE||cap>=schema[class_id].count)return EACCES;
	uint32_t sid=subject?security_identity_value(subject,&mac_operations):mac_task_sid(task);
	sid=sid?:MAC_SID_UNLABELED;
	return check(sid,sid,NULL,"capability",permissions[class_id][cap],false,audit);
}

int mac_admin(const char *permission,bool verifier)
{
	const struct task *task=task_current();
	if(!task)return EPERM;
	int error=security_capable(task,NS_CAP_MAC_ADMIN);
	if(error)return error;
	if(verifier&&(task->aux_role!=AUX_ROLE_SERVICE||strcmp(task->aux_role_unit,"confd")))return EACCES;
	if(verifier){
		char text[MAC_CONTEXT_MAX];size_t length=sizeof(text);
		if(mac_sid_to_context(mac_task_sid(task),text,&length)||strcmp(text,"system_u:system_r:confd_t:s0"))return EACCES;
	}
	return check(mac_task_sid(task),MAC_SID_SECURITY,NULL,"security",permission,true,true);
}

static void release_policy(struct rcu_head *head)
{
	struct mac_installed *old=(void*)head;
	mac_policy_free(old->policy);free(old);
}

static void publish(struct mac_installed *next)
{
	struct mac_installed *old=rcu_dereference(active);
	next->generation=old?old->generation+1:1;
	if(boolean(next->policy,"policy_locked")){
		__atomic_store_n(&locked,true,__ATOMIC_RELEASE);
		__atomic_store_n(&mode,2,__ATOMIC_RELEASE);
	}
	/* Invalidate old cache entries before readers can see the new policy. */
	__atomic_store_n(&published_generation,next->generation,__ATOMIC_RELEASE);
	rcu_assign_pointer(active,next);
	if(old)call_rcu(&old->rcu,release_policy);
}

int mac_load_image(const void *data,size_t size)
{
	struct mac_installed *next=calloc(1,sizeof(*next));
	if(!next)return ENOMEM;
	int error=mac_policy_parse(data,size,0,schema,AUXPOL_CLASS_COUNT,&next->policy);
	if(error){free(next);return error;}
	mutex_lock_uninterruptible(&update_lock);
	struct mac_installed *old=rcu_dereference(active);
	if(locked)error=EPERM;
	else if(old&&next->policy->serial<=old->policy->serial)error=ESTALE;
	else {
		if(!old)for(unsigned i=0;i<sizeof(initial_contexts)/sizeof(initial_contexts[0]);i++){
			uint32_t sid;
			error=context_sid(next->policy,initial_contexts[i],&sid);
			if(!error&&sid!=i+1)error=EINVAL;
			if(error)break;
		}
		if(!error)publish(next);
	}
	mutex_unlock(&update_lock);
	if(error){mac_policy_free(next->policy);free(next);}
	return error;
}

int mac_validate_image(const void *data,size_t size)
{
	struct mac_policy *policy=NULL;
	int error=mac_policy_parse(data,size,mac_active_serial(),schema,AUXPOL_CLASS_COUNT,&policy);
	mac_policy_free(policy);
	return error;
}

int mac_change_boolean(const char *name,bool value)
{
	int error=mac_admin("setbool",true);
	if(error)return error;
	mutex_lock_uninterruptible(&update_lock);
	struct mac_installed *old=rcu_dereference(active),*next=NULL;
	if(locked)error=EPERM;
	else if(!old)error=EAGAIN;
	else if(!(next=calloc(1,sizeof(*next))))error=ENOMEM;
	else error=mac_policy_parse(old->policy->data,old->policy->size,0,schema,AUXPOL_CLASS_COUNT,&next->policy);
	if(!error){
		if(old->policy->section[9].count)
			memcpy(next->policy->booleans,old->policy->booleans,old->policy->section[9].count*sizeof(bool));
		error=mac_policy_boolean(next->policy,name,value);
	}
	if(!error)publish(next);
	else if(next){mac_policy_free(next->policy);free(next);}
	mutex_unlock(&update_lock);
	return error;
}

int mac_set_domain_permissive(uint32_t sid,bool value)
{
	const char *text=sid_text(sid),*type=text?strchr(text,':'):NULL;
	type=type?strchr(type+1,':'):NULL;
	if(!type)return EINVAL;
	const char *end=strchr(++type,':');
	if(!end)return EINVAL;
	char name[MAC_CONTEXT_MAX];
	if(snprintf(name,sizeof(name),"permissive_%.*s",(int)(end-type),type)>=(int)sizeof(name))return E2BIG;
	return mac_change_boolean(name,value);
}

unsigned mac_get_mode(void) { return __atomic_load_n(&mode,__ATOMIC_RELAXED); }
bool mac_policy_locked(void) { return __atomic_load_n(&locked,__ATOMIC_ACQUIRE); }
uint64_t mac_denial_count(void) { return __atomic_load_n(&denial_count,__ATOMIC_RELAXED); }
uint64_t mac_active_serial(void)
{
	rcu_read_lock();struct mac_installed *p=rcu_dereference(active);
	uint64_t value=p?p->policy->serial:0;rcu_read_unlock();return value;
}
uint64_t mac_avc_generation(void)
{
	return __atomic_load_n(&published_generation,__ATOMIC_ACQUIRE);
}

uint64_t mac_active_generation(void)
{
	rcu_read_lock();struct mac_installed *p=rcu_dereference(active);
	uint64_t value=p?p->generation:0;rcu_read_unlock();return value;
}

int mac_set_mode(unsigned value)
{
	if(value<1||value>2)return EINVAL;
	int error=mac_admin("setenforce",false);
	if(error)return error;
	mutex_lock_uninterruptible(&update_lock);
	if(locked)error=EPERM;
	else __atomic_store_n(&mode,value,__ATOMIC_RELEASE);
	mutex_unlock(&update_lock);
	return error;
}

uint32_t mac_match_label(unsigned kind,const char *key,uint32_t fallback)
{
	uint32_t sid=fallback;
	rcu_read_lock();
	struct mac_installed *installed=rcu_dereference(active);
	if(installed){
		const char *text=mac_policy_label(installed->policy,kind,key);
		if(text&&context_sid(installed->policy,text,&sid))sid=MAC_SID_UNLABELED;
	}
	rcu_read_unlock();
	return sid;
}

int mac_transition(unsigned kind,uint32_t source,uint32_t target,const char *class_name,const char *name,uint32_t *result)
{
	*result=target;
	const char *from=sid_text(source),*to=sid_text(target);
	rcu_read_lock();
	struct mac_installed *installed=rcu_dereference(active);
	struct mac_context a,b;
	int error=installed&&from&&to?mac_context_parse(installed->policy,from,&a):installed?EINVAL:EAGAIN;
	if(!error)error=mac_context_parse(installed->policy,to,&b);
	if(!error){
		struct mac_policy *p=installed->policy;
		unsigned type=mac_policy_transition(p,kind,a.type,b.type,kind==2?MAC_NONE:class_index(class_name),name);
		if(type==MAC_NONE)error=ENOENT;
		else {
			struct mac_context context=kind==2?a:b;
			const char *type_name=mac_string(p,mac_u32(mac_record(p,4,type,8)));
			const char *level=mac_string(p,mac_u32(mac_record(p,15,context.level,16)));
			const char *user=context.user==0?"system_u":context.user==1?"user_u":"app_u";
			const char *role=context.role==0?"object_r":context.role==1?"system_r":context.role==2?"user_r":"app_r";
			char text[MAC_CONTEXT_MAX];
			/* Domain transitions retain the source's MCS categories. */
			const char *categories=strchr(strchr(strchr(kind==2?from:to,':')+1,':')+1,':');
			categories=categories?strchr(categories+1,':'):NULL;
			int n=snprintf(text,sizeof(text),"%s:%s:%s:%s%s",user,role,type_name,level,categories?:"");
			error=n<0||n>=(int)sizeof(text)?E2BIG:context_sid(p,text,result);
		}
	}
	rcu_read_unlock();
	return error;
}

void mac_bootstrap(void)
{
	if(strcmp(boot_mode,"disabled")&&strcmp(boot_mode,"permissive")&&strcmp(boot_mode,"enforcing"))panic("invalid sec.mode");
	mode=!strcmp(boot_mode,"disabled")?0:!strcmp(boot_mode,"enforcing")?2:1;
	const void *data=NULL;
	size_t size=0;
	/* The bootstrap policy is authenticated with the immutable system image. */
	int error=kifs_image_file("/etc/security/policy.bin",&data,&size);
	if(!error)error=mac_load_image(data,size);
	PANIC_IF(error,"cannot load bootstrap MAC policy: %s",strerror(error));
	log_info("MAC policy serial=%llu mode=%s denials=%llu",(unsigned long long)mac_active_serial(),
		mac_get_mode()==2?"enforcing":mac_get_mode()==1?"permissive":"disabled",(unsigned long long)mac_denial_count());
}
