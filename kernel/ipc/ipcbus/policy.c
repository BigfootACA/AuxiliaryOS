/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Only an explicit prefix rule or CAP_SYS_ADMIN permits publication.
 * The longest matching rule selects its owning user and optional group.
 * /kernel publication, activation and monitoring are reserved for the kernel.
 *
 * CAP_SYS_ADMIN may publish, see and hold names outside /kernel. UID zero
 * without it still needs an explicit prefix rule; /kernel stays reserved.
 * Kernel tasks and connections retain their trusted path.
 */
#define TAG "ipcbus"
#include"ipcbus-private.h"
#include<kernel/ns/capable.h>
#include<kernel/mm/memory.h>

typedef struct ipcbus_rule{
	list node;
	uint32_t uid;
	// a group whose members are let in as well, or -1
	int64_t gid;
	size_t len;
	char prefix[];
}ipcbus_rule;

static spinlock policy_lock=spinlock_initiator;
static list_queue rules=list_queue_initiator;

static bool string_under(const char*path,const char*prefix,size_t len){
	if(len==1)return true;
	return !strncmp(path,prefix,len)&&(!path[len]||path[len]=='/');
}

// the rule over path, policy_lock held; NULL when none is
static ipcbus_rule*rule_over_locked(const char*path){
	ipcbus_rule*best=NULL;
	for(list*l=rules.head;l;l=list_next(l)){
		ipcbus_rule*r=container_of(l,ipcbus_rule,node);
		if(string_under(path,r->prefix,r->len)&&(!best||r->len>best->len))best=r;
	}
	return best;
}

static bool let_in(const ipcbus_rule*r,const task*t){
	return t->euid==r->uid||(r->gid>=0&&task_in_group(t,(gid_t)r->gid));
}

static bool policy_admin(bool sysadmin){
	return sysadmin;
}

bool ipcbus_policy_path_allowed(const char*path,bool kernel){
	return kernel||!ipcbus_kernel_name(path);
}

/* A missing rule never grants an unprivileged caller publication rights. */
static bool allowed(const char*path){
	task*t=task_current();
	ipcbus_rule*r;
	bool ok;
	// Kernel tasks retain trusted access; root and SYS_ADMIN use the same exception.
	if(!t||!t->mm)return true;
	if(ipcbus_kernel_name(path))return false;
	if(policy_admin(task_capable_noaudit(t,NS_CAP_SYS_ADMIN)))
		return true;
	spinlock_lock(&policy_lock);
	r=rule_over_locked(path);
	ok=r&&let_in(r,t);
	spinlock_unlock(&policy_lock);
	return ok;
}

bool ipcbus_policy_allows(const char*path){
	return allowed(path);
}

bool ipcbus_policy_may_activate(const char*path){
	task*t=task_current();
	bool kernel=!t||!t->mm;
	if(!ipcbus_policy_path_allowed(path,kernel))return false;
	if(kernel||t->aux_role==AUX_ROLE_MANAGER)return true;
	return allowed(path);
}

bool ipcbus_policy_may_monitor(const char*prefix){
	return allowed(prefix);
}

bool ipcbus_policy_owns(const char*path){
	return allowed(path);
}

static bool cred_in_group(const perm_cred*cred,uint32_t gid){
	if(cred->invalid&PERM_CRED_GID_INVALID)return false;
	if(cred->gid==gid)return true;
	for(uint32_t i=0;i<cred->ngroups&&i<TASK_NGROUPS;i++)if(cred->groups[i]==gid)return true;
	return false;
}

bool ipcbus_policy_has_grant(const char *path, const perm_cred *cred)
{
	ipcbus_rule *rule;
	bool allowed;

	if (!ipcbus_policy_path_allowed(path, false))
		return false;
	spinlock_lock(&policy_lock);
	rule = rule_over_locked(path);
	allowed = rule && (cred->uid == rule->uid ||
		(rule->gid >= 0 && cred_in_group(cred, (uint32_t)rule->gid)));
	spinlock_unlock(&policy_lock);
	return allowed;
}

bool ipcbus_policy_may_see(const ipcbus_entry*e,const perm_cred*cred){
	return ipcbus_policy_may_see_path(e->key,cred);
}

/*
 * Thermal status reads only the kernel thermal-zone namespace. Object-level
 * role flags still decide which members it can read or subscribe to; this
 * exception lets it discover the zone names without opening other /kernel
 * namespaces to userspace.
 */
static bool thermal_status_sees_zone(const char*path,const perm_cred*cred){
	static const char prefix[]="/kernel/thermal/zone";
	size_t length=sizeof(prefix)-1;
	return path&&cred&&cred->role==AUX_ROLE_SERVICE&&
		!strcmp(cred->unit,"thermal-status")&&
		!strncmp(path,prefix,length)&&(!path[length]||path[length]=='/');
}

bool ipcbus_policy_may_see_path(const char*path,const perm_cred*cred){
	ipcbus_rule*r;
	bool ok;
	if(!cred)return true;
	if(thermal_status_sees_zone(path,cred))return true;
	if(!ipcbus_policy_path_allowed(path,false))return false;
	if(policy_admin(perm_capable(cred,NS_CAP_SYS_ADMIN)))return true;
	spinlock_lock(&policy_lock);
	// A delegated path is visible only to its owner or group; policy
	// administrators returned above do not depend on a path owner.
	r=rule_over_locked(path);
	ok=r&&!(cred->invalid&PERM_CRED_UID_INVALID)&&
		(cred->uid==r->uid||(r->gid>=0&&cred_in_group(cred,(uint32_t)r->gid)));
	spinlock_unlock(&policy_lock);
	return ok;
}

bool ipcbus_policy_may_hold(const ipcbus_entry*e,const perm_cred*cred){
	ipcbus_rule*r;
	bool ok;
	if(!cred)return true;
	if(!ipcbus_policy_path_allowed(e->key,false))return false;
	if(policy_admin(perm_capable(cred,NS_CAP_SYS_ADMIN)))return true;
	spinlock_lock(&policy_lock);
	r=rule_over_locked(e->key);
	ok=r&&!(cred->invalid&PERM_CRED_UID_INVALID)&&
		(cred->uid==r->uid||(r->gid>=0&&cred_in_group(cred,(uint32_t)r->gid)));
	spinlock_unlock(&policy_lock);
	return ok;
}

int ipcbus_policy_set(const char*prefix,uint32_t uid,int64_t gid){
	size_t len=strlen(prefix);
	ipcbus_rule*fresh,*old=NULL;
	int r;
	if((r=ipcbus_check_path(prefix)))return r;
	if((r=security_ipcbus_name_policy(prefix,uid,gid)))return r;
	if(gid<-1||gid>UINT32_MAX)return EINVAL;
	if(!(fresh=zalloc(sizeof(*fresh)+len+1)))return ENOMEM;
	fresh->uid=uid;
	fresh->gid=gid;
	fresh->len=len;
	memcpy(fresh->prefix,prefix,len+1);
	spinlock_lock(&policy_lock);
	// one rule a prefix, the new one replacing it
	for(list*l=rules.head;l;l=list_next(l)){
		ipcbus_rule*at=container_of(l,ipcbus_rule,node);
		if(at->len==len&&!strcmp(at->prefix,prefix)){
			old=at;
			list_queue_remove(&rules,&at->node);
			break;
		}
	}
	list_queue_push(&rules,&fresh->node);
	spinlock_unlock(&policy_lock);
	free(old);
	return 0;
}

int ipcbus_policy_remove(const char*prefix){
	int error=security_ipcbus_name_policy(prefix,0,-1);
	if(error)return error;
	ipcbus_rule*found=NULL;
	spinlock_lock(&policy_lock);
	for(list*l=rules.head;l;l=list_next(l)){
		ipcbus_rule*at=container_of(l,ipcbus_rule,node);
		if(!strcmp(at->prefix,prefix)){
			found=at;
			list_queue_remove(&rules,&at->node);
			break;
		}
	}
	spinlock_unlock(&policy_lock);
	if(!found)return ENOENT;
	free(found);
	return 0;
}

/*
 * Every rule, as an ARRAY of MAPs {"prefix", "uid", "gid" if any}. The
 * rules are copied out under the lock first, the writer may allocate.
 */
int ipcbus_policy_write(ipcbus_writer*w){
	typedef struct{uint32_t uid;int64_t gid;char prefix[IPCBUS_PATH_MAX];}copy;
	copy*all=NULL;
	size_t n=0,cap=0;
	for(;;){
		spinlock_lock(&policy_lock);
		if(rules.count<=cap)break;
		cap=rules.count;
		spinlock_unlock(&policy_lock);
		kvfree(all);
		if(!(all=kvmalloc(cap*sizeof(*all))))return -ENOMEM;
	}
	for(list*l=rules.head;l;l=list_next(l)){
		ipcbus_rule*r=container_of(l,ipcbus_rule,node);
		all[n].uid=r->uid;
		all[n].gid=r->gid;
		strlcpy(all[n].prefix,r->prefix,sizeof(all[n].prefix));
		n++;
	}
	spinlock_unlock(&policy_lock);
	ipcbus_write_array_begin(w);
	for(size_t i=0;i<n;i++){
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"prefix");
		ipcbus_write_string(w,all[i].prefix);
		ipcbus_write_key(w,"uid");
		ipcbus_write_int(w,all[i].uid);
		if(all[i].gid>=0){
			ipcbus_write_key(w,"gid");
			ipcbus_write_int(w,all[i].gid);
		}
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	kvfree(all);
	return (int)n;
}
