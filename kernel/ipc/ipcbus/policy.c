/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS policy: who may make names where
 *
 * The namespace is open until root says otherwise. A rule gives a path
 * prefix to a user, and to the members of a group if it names one: only
 * they, and root, may make channels, methods and properties under it.
 * Among rules over one path the longest prefix decides, so a rule can
 * hand part of another's space to someone else. Names made before a rule
 * was are left alone.
 *
 * A persistent property outlives its process and holds kernel memory for
 * good, so like monitoring it takes root, or a rule over its path.
 *
 * Monitoring a prefix shows every message under it, so it takes root, or
 * the right to make names there; and what is under a longer prefix handed
 * to someone else is not shown, as that right does not reach it.
 *
 * Kernel code is trusted, and its own names are not checked.
 */
#define TAG "ipcbus"
#include"ipcbus-private.h"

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

/*
 * Whether the current task may make names under path: root may, and so
 * may anyone where no rule is, else whom the rule lets in. With strict, a
 * path no rule is over is root's alone.
 */
static bool allowed(const char*path,bool strict){
	task*t=task_current();
	ipcbus_rule*r;
	bool ok;
	// kernel tasks have no user to be
	if(!t||!t->mm||!t->euid)return true;
	// the kernel owns /kernel: only its own and host root may name there
	if(ipcbus_kernel_name(path))return false;
	spinlock_lock(&policy_lock);
	r=rule_over_locked(path);
	ok=r?let_in(r,t):!strict;
	spinlock_unlock(&policy_lock);
	return ok;
}

bool ipcbus_policy_allows(const char*path){
	return allowed(path,false);
}

bool ipcbus_policy_may_monitor(const char*prefix){
	return allowed(prefix,true);
}

bool ipcbus_policy_owns(const char*path){
	return allowed(path,true);
}

static bool cred_in_group(const perm_cred*cred,uint32_t gid){
	if(cred->gid==gid)return true;
	for(uint32_t i=0;i<cred->ngroups&&i<TASK_NGROUPS;i++)if(cred->groups[i]==gid)return true;
	return false;
}

bool ipcbus_policy_may_see(const ipcbus_entry*e,const perm_cred*cred){
	ipcbus_rule*r;
	bool ok;
	if(!cred->uid)return true;
	spinlock_lock(&policy_lock);
	// key starts with the path, ended by its NUL
	r=rule_over_locked(e->key);
	ok=r&&(cred->uid==r->uid||(r->gid>=0&&cred_in_group(cred,(uint32_t)r->gid)));
	spinlock_unlock(&policy_lock);
	return ok;
}

bool ipcbus_policy_may_hold(const ipcbus_entry*e,const perm_cred*cred){
	ipcbus_rule*r;
	bool ok;
	if(!cred->uid)return true;
	if(ipcbus_kernel_name(e->key))return false;
	spinlock_lock(&policy_lock);
	// anyone where no rule is, else whom the rule lets in
	r=rule_over_locked(e->key);
	ok=!r||cred->uid==r->uid||(r->gid>=0&&cred_in_group(cred,(uint32_t)r->gid));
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
		free(all);
		if(!(all=malloc(cap*sizeof(*all))))return -ENOMEM;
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
	free(all);
	return (int)n;
}
