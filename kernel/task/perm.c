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
#include<string.h>
#include<kernel/task/task-api.h>
#include<kernel/task/perm.h>
#include<kernel/ns/capable.h>

#define ACL_PERMS (ACL_READ|ACL_WRITE|ACL_EXECUTE)

void perm_cred_task(perm_cred*cred,const task*t){
	memset(cred,0,sizeof(*cred));
	cred->caps=t?t->cap_effective:NS_CAP_FULL;
	security_subject_capture(t,&cred->security);
	if(!t)return;
	cred->uid=t->euid;
	cred->gid=t->egid;
	cred->mm=t->mm;
	cred->role=t->aux_role;
	memcpy(cred->unit,t->aux_role_unit,sizeof(cred->unit));
	cred->ngroups=MIN(t->ngroups,(uint32_t)TASK_NGROUPS);
	memcpy(cred->groups,t->groups,cred->ngroups*sizeof(cred->groups[0]));
	cred->role=t->aux_role;
	memcpy(cred->role_unit,t->aux_role_unit,sizeof(cred->role_unit));
	cred->role_unit[sizeof(cred->role_unit)-1]=0;
	cred->service_grants=t->aux_service_grants;
}

void perm_cred_current(perm_cred*cred){
	task*t=task_current();
	if(t&&t->perm_override){
		*cred=*t->perm_override;
		return;
	}
	perm_cred_task(cred,t);
}

bool perm_cred_in_group(const perm_cred*cred,uint32_t gid){
	if(cred->gid==gid)return true;
	for(uint32_t i=0;i<cred->ngroups;i++)if(cred->groups[i]==gid)return true;
	return false;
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
	if(cred->uid==uid)r=granted(mode>>6,ACL_PERMS,want);
	else if(acl){
		r=EACCES;
		for(uint32_t i=0;i<acl->count;i++)
			if(acl->ent[i].e_tag==ACL_USER&&
				(acl->ent[i].e_id==cred->uid||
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
	if ((cred->caps & (1ULL << NS_CAP_DAC_READ_SEARCH)) &&
	    !(want & PERM_WRITE) &&
	    (!(want & PERM_EXEC) || (want & PERM_DIRECTORY)))
		return 0;
	if ((cred->caps & (1ULL << NS_CAP_DAC_OVERRIDE)) &&
	    (!(want & PERM_EXEC) || (want & PERM_DIRECTORY) || (mode & 0111)))
		return 0;
	return result;
}

bool perm_is_owner(const perm_cred*cred,uint32_t uid){
	return cred->uid==uid||perm_capable(cred,NS_CAP_FOWNER);
}

bool perm_may_chgrp(const perm_cred*cred,uint32_t gid){
	return perm_cred_in_group(cred,gid)||perm_capable(cred,NS_CAP_CHOWN);
}
