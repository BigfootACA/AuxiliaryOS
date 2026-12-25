/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Unix permissions, see <kernel/task/perm.h>
 *
 * A list is checked the way POSIX 1003.1e says: the owner by the owner
 * entry; a named user by its entry under the mask; a member of the owning
 * group or of a named group by whichever of those entries grants it all,
 * under the mask, and by nothing else if none does; anyone else by the
 * other entry.
 */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/task/task-api.h>
#include<kernel/task/perm.h>
#include<kernel/ns/capable.h>
#include<kernel/security/security.h>

#define ACL_PERMS (ACL_READ|ACL_WRITE|ACL_EXECUTE)

void perm_cred_task(perm_cred*cred,const task*t){
	memset(cred,0,sizeof(*cred));
	if(t&&t->perm_override){
		*cred=*t->perm_override;
		return;
	}
	cred->caps=t?t->cap_effective:NS_CAP_FULL;
	cred->kernel=!t||t->scope==TASK_KERN;
	security_subject_capture(t,&cred->security);
	if(!t)return;
	cred->uid=t->euid;
	cred->ruid=t->uid;
	cred->suid=t->suid;
	cred->gid=t->egid;
	cred->sid=t->sid;
	cred->mm=t->mm;
	cred->app=t->aux_app;
	cred->ruid=t->uid;
	cred->rgid=t->gid;
	cred->role=t->aux_role;
	memcpy(cred->unit,t->aux_role_unit,sizeof(cred->unit));
	cred->ngroups=MIN(t->ngroups,(uint32_t)TASK_NGROUPS);
	memcpy(cred->groups,t->groups,cred->ngroups*sizeof(cred->groups[0]));
	cred->role=t->aux_role;
	memcpy(cred->role_unit,t->aux_role_unit,sizeof(cred->role_unit));
	cred->role_unit[sizeof(cred->role_unit)-1]=0;
	cred->service_grants=t->aux_service_grants;
	cred->permitted=t->cap_permitted;
	cred->invalid=0;
}

void perm_cred_current(perm_cred*cred){
	task*t=task_current();
	if(t&&t->perm_override){
		*cred=*t->perm_override;
		return;
	}
	perm_cred_task(cred,t);
}

const perm_cred*perm_override_set(const perm_cred*cred){
	task*t=task_current();
	if(!t)return NULL;
	sched_lock_acquire();
	const perm_cred*old=t->perm_override;
	t->perm_override=cred;
	t->generation++;
	sched_lock_release();
	return old;
}

bool perm_cred_capable(const perm_cred*cred,uint32_t cap){
	return cred&&cap<=NS_CAP_LAST&&(cred->caps&(1ULL<<cap))!=0;
}

bool perm_cred_in_group(const perm_cred*cred,uint32_t gid){
	if(cred->invalid&PERM_CRED_GID_INVALID)return false;
	if(cred->gid==gid)return true;
	for(uint32_t i=0;i<cred->ngroups;i++)if(cred->groups[i]==gid)return true;
	return false;
}

bool perm_capable(const perm_cred*cred,unsigned cap){
	return !security_cred_capable(&cred->security,cred->caps,cap);
}

// what a list entry grants of want, under mask
static int granted(uint32_t perm,uint32_t mask,uint32_t want){
	return (perm&mask&want)==want?0:EACCES;
}

int perm_check_dac(const perm_cred*cred,uint32_t uid,uint32_t gid,uint32_t mode,const perm_acl*acl,uint32_t want){
	uint32_t mask=(mode>>3)&ACL_PERMS;
	bool member=false;
	int r;
	want&=ACL_PERMS;
	if(!(cred->invalid&PERM_CRED_UID_INVALID)&&cred->uid==uid)r=granted(mode>>6,ACL_PERMS,want);
	else if(acl){
		r=EACCES;
		for(uint32_t i=0;i<acl->count;i++)
			if(acl->ent[i].e_tag==ACL_USER&&(
				(!(cred->invalid&PERM_CRED_UID_INVALID)&&acl->ent[i].e_id==cred->uid)||
				(acl->ent[i].e_id==ACL_USER_SERVICE_CAPABILITY&&
				 cred->role==AUX_ROLE_SERVICE&&
				 (cred->service_grants&AUX_SERVICE_GRANT_APP_EVENTS)))){
				r=granted(acl->ent[i].e_perm,mask,want);
				goto decided;
			}
		for(uint32_t i=0;i<acl->count;i++){
			const struct posix_acl_xattr_entry*e=&acl->ent[i];
			uint32_t id=e->e_tag==ACL_GROUP_OBJ?gid:e->e_id;
			if(e->e_tag!=ACL_GROUP_OBJ&&e->e_tag!=ACL_GROUP)continue;
			if(!perm_cred_in_group(cred,id))continue;
			if(!granted(e->e_perm,mask,want)){
				r=0;
				goto decided;
			}
			member=true;
		}
		if(!member)r=granted(mode,ACL_PERMS,want);
	}else if(perm_cred_in_group(cred,gid))r=granted(mode>>3,ACL_PERMS,want);
	else r=granted(mode,ACL_PERMS,want);
decided:
	return r;
}

int perm_check(const perm_cred *cred, uint32_t uid, uint32_t gid, uint32_t mode,
	       const perm_acl *acl, uint32_t want)
{
	int result = perm_check_dac(cred, uid, gid, mode, acl, want);

	if (!result)
		return 0;
	if (!(want & PERM_WRITE) &&
	    (!(want & PERM_EXEC) || (want & PERM_DIRECTORY)) &&
	    perm_capable(cred, NS_CAP_DAC_READ_SEARCH))
		return 0;
	if ((!(want & PERM_EXEC) || (want & PERM_DIRECTORY) || (mode & 0111)) &&
	    perm_capable(cred, NS_CAP_DAC_OVERRIDE))
		return 0;
	return result;
}

bool perm_is_owner(const perm_cred*cred,uint32_t uid){
	return !(cred->invalid&PERM_CRED_UID_INVALID)&&
		(cred->uid==uid||perm_capable(cred,NS_CAP_FOWNER));
}

bool perm_may_chgrp(const perm_cred*cred,uint32_t gid){
	return perm_cred_in_group(cred,gid)||perm_capable(cred,NS_CAP_CHOWN);
}

perm_acl*perm_acl_get(perm_acl*acl){
	if(acl)__atomic_add_fetch(&acl->refs,1,__ATOMIC_RELAXED);
	return acl;
}

void perm_acl_put(perm_acl*acl){
	if(acl&&!__atomic_sub_fetch(&acl->refs,1,__ATOMIC_ACQ_REL))free(acl);
}

static perm_acl*acl_new(uint32_t count){
	perm_acl*acl=malloc(sizeof(*acl)+count*sizeof(acl->ent[0]));
	if(!acl)return NULL;
	acl->refs=1;
	acl->count=count;
	return acl;
}

static bool tag_has_id(uint16_t tag){
	return tag==ACL_USER||tag==ACL_GROUP;
}

/*
 * A list has ordered tags, base entries once each, and a mask when named
 * entries are present. Named IDs need not be ordered or unique.
 */
static bool acl_valid(const perm_acl*acl){
	uint32_t seen=0;
	for(uint32_t i=0;i<acl->count;i++){
		const struct posix_acl_xattr_entry*e=&acl->ent[i];
		if(i&&e->e_tag<acl->ent[i-1].e_tag)return false;
		if(e->e_perm&~ACL_PERMS)return false;
		switch(e->e_tag){
			case ACL_USER_OBJ:case ACL_GROUP_OBJ:case ACL_MASK:case ACL_OTHER:
				if(seen&e->e_tag)return false;
			break;
			case ACL_USER:case ACL_GROUP:
				if(e->e_id==ACL_UNDEFINED_ID)return false;
			break;
			default:return false;
		}
		seen|=e->e_tag;
	}
	if((seen&(ACL_USER_OBJ|ACL_GROUP_OBJ|ACL_OTHER))!=(ACL_USER_OBJ|ACL_GROUP_OBJ|ACL_OTHER))return false;
	return !(seen&(ACL_USER|ACL_GROUP))||(seen&ACL_MASK);
}

int perm_acl_parse(const void*data,size_t len,perm_acl**out){
	const struct posix_acl_xattr_header*h=data;
	const struct posix_acl_xattr_entry*in;
	perm_acl*acl;
	uint32_t count;
	*out=NULL;
	if(!data||len<sizeof(*h))return EINVAL;
	if((len-sizeof(*h))%sizeof(*in))return EINVAL;
	if(h->a_version!=POSIX_ACL_XATTR_VERSION)return EINVAL;
	count=(uint32_t)((len-sizeof(*h))/sizeof(*in));
	if(!count)return 0;
	if(count>PERM_ACL_MAX)return E2BIG;
	in=(const struct posix_acl_xattr_entry*)(h+1);
	if(!(acl=acl_new(count)))return ENOMEM;
	for(uint32_t i=0;i<count;i++){
		struct posix_acl_xattr_entry e;
		// the header leaves the entries 4 byte aligned only
		memcpy(&e,&in[i],sizeof(e));
		if(!tag_has_id(e.e_tag))e.e_id=ACL_UNDEFINED_ID;
		acl->ent[i]=e;
	}
	if(!acl_valid(acl)){
		perm_acl_put(acl);
		return EINVAL;
	}
	*out=acl;
	return 0;
}

static const struct posix_acl_xattr_entry*find_tag(const perm_acl*acl,uint16_t tag){
	for(uint32_t i=0;i<acl->count;i++)if(acl->ent[i].e_tag==tag)return &acl->ent[i];
	return NULL;
}

uint32_t perm_acl_mode(const perm_acl*acl){
	const struct posix_acl_xattr_entry*group=find_tag(acl,ACL_MASK)?:find_tag(acl,ACL_GROUP_OBJ);
	const struct posix_acl_xattr_entry*owner=find_tag(acl,ACL_USER_OBJ),*other=find_tag(acl,ACL_OTHER);
	return (owner?owner->e_perm<<6:0)|(group?group->e_perm<<3:0)|(other?other->e_perm:0);
}

bool perm_acl_minimal(const perm_acl*acl){
	return acl->count<=3;
}

size_t perm_acl_size(const perm_acl*acl){
	return posix_acl_xattr_size(acl->count);
}

void perm_acl_write(const perm_acl*acl,const uint32_t*mode,void*buf){
	struct posix_acl_xattr_header h={.a_version=POSIX_ACL_XATTR_VERSION};
	struct posix_acl_xattr_entry*out=(struct posix_acl_xattr_entry*)((uint8_t*)buf+sizeof(h));
	memcpy(buf,&h,sizeof(h));
	for(uint32_t i=0;i<acl->count;i++){
		struct posix_acl_xattr_entry e=acl->ent[i];
		if(mode)switch(e.e_tag){
			case ACL_USER_OBJ:e.e_perm=(uint16_t)((*mode>>6)&ACL_PERMS);break;
			case ACL_MASK:e.e_perm=(uint16_t)((*mode>>3)&ACL_PERMS);break;
			case ACL_OTHER:e.e_perm=(uint16_t)(*mode&ACL_PERMS);break;
			default:break;
		}
		memcpy(&out[i],&e,sizeof(e));
	}
}

int perm_acl_inherit(const perm_acl*dflt,uint32_t*mode,perm_acl**access){
	struct posix_acl_xattr_entry*group=NULL,*mask=NULL;
	uint32_t m=*mode;
	perm_acl*acl;
	*access=NULL;
	if(!dflt)return 0;
	if(!(acl=acl_new(dflt->count)))return ENOMEM;
	memcpy(acl->ent,dflt->ent,dflt->count*sizeof(acl->ent[0]));
	for(uint32_t i=0;i<acl->count;i++){
		struct posix_acl_xattr_entry*e=&acl->ent[i];
		switch(e->e_tag){
			case ACL_USER_OBJ:
				e->e_perm&=(m>>6)&ACL_PERMS;
				m&=((uint32_t)e->e_perm<<6)|~0700U;
			break;
			case ACL_GROUP_OBJ:group=e;break;
			case ACL_MASK:mask=e;break;
			case ACL_OTHER:
				e->e_perm&=m&ACL_PERMS;
				m&=(uint32_t)e->e_perm|~07U;
			break;
			default:break;
		}
	}
	// the mask, or with none the owning group, stands for the group bits
	if(!mask)mask=group;
	if(mask){
		mask->e_perm&=(m>>3)&ACL_PERMS;
		m&=((uint32_t)mask->e_perm<<3)|~070U;
	}
	*mode=m;
	if(perm_acl_minimal(acl))perm_acl_put(acl);
	else *access=acl;
	return 0;
}
