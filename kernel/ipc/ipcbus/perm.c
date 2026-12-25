/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Who may use a channel, method or property
 *
 * Each has an owning user and group, permission bits and maybe an access
 * control list, checked as a file's are (see <kernel/task/perm.h>), all
 * under its entry's lock, which every check takes anyway to find the
 * object. CAP_IPC_OWNER bypasses permission checks on existing objects.
 */
#define TAG "ipcbus"
#include"ipcbus-private.h"
#include<kernel/ns/capable.h>
#include<kernel/task/task-api.h>
#include<kernel/security/commoncap.h>

#define PERM_FLAGS (IPCBUS_PERM_OWNER|IPCBUS_PERM_GROUP|IPCBUS_PERM_MODE|IPCBUS_PERM_ACL)

void ipcbus_principal_current(ipcbus_principal*principal){
	task*t=task_current();
	*principal=(ipcbus_principal){.pid=t?t->pid:0,.start_ns=t?task_start_ns(t):0};
}

static bool credential_live(const ipcbus_conn*conn,const ipcbus_principal*principal,perm_cred*cred,task_ptrace_creds*ptrace){
	if(conn->kernel){
		*cred=(perm_cred){.bus=conn->id,.caps=NS_CAP_FULL,.kernel=true};
		security_subject_capture(NULL,&cred->security);
		return true;
	}
	if(!perm_cred_lookup(principal->pid,principal->start_ns,cred,ptrace))return false;
	cred->bus=conn->id;
	return true;
}

static bool system_unit_allowed(const perm_cred*cred){
	static const char*const units[]={"bluetoothd","bootmgrd","deviced","netd","powerd","usbd"};
	if(cred->role==AUX_ROLE_ADMIN||cred->role==AUX_ROLE_MANAGER)return true;
	if(cred->role!=AUX_ROLE_SERVICE)return false;
	for(size_t i=0;i<sizeof(units)/sizeof(*units);i++)
		if(!strcmp(cred->unit,units[i]))return true;
	return false;
}

static bool thermal_unit_allowed(const perm_cred*cred){
	return cred&&cred->role==AUX_ROLE_SERVICE&&!strcmp(cred->unit,"thermal-status");
}

bool ipcbus_cred_live(const ipcbus_conn*conn,const ipcbus_principal*principal,perm_cred*cred){
	return credential_live(conn,principal,cred,NULL);
}

bool ipcbus_read_live(const ipcbus_sub*sub,ipcbus_kread*read){
	perm_cred cred;
	*read=sub->read_ctx;
	if(!credential_live(sub->conn,&sub->principal,&cred,&read->ptrace))return false;
	if(sub->conn->kernel)return true;
	read->uid=cred.uid;read->gid=cred.gid;read->ngroups=cred.ngroups;
	memcpy(read->groups,cred.groups,cred.ngroups*sizeof(read->groups[0]));
	return true;
}

void ipcbus_perm_init(ipcbus_perm*perm,const ipcbus_sender*who,uint32_t mode){
	*perm=(ipcbus_perm){
		.uid=who?who->uid:0,
		.gid=who?who->gid:0,
		.invalid=who?who->invalid:0,
		.mode=mode&PERM_MODE_BITS,
		.role_flags=who?0:mode&IPCBUS_ROLE_FLAGS,
	};
}

void ipcbus_perm_fini(ipcbus_perm*perm){
	ipcbus_kpublication_put(perm->publication);
	perm->publication=NULL;
	perm_acl_put(perm->acl);
	perm->acl=NULL;
	devfs_acl_put(perm->device_acl);
	perm->device_acl=NULL;
}

// methods declare no capability of their own, so full root admin needs CAP_SYS_ADMIN
static bool perm_admin_override(const perm_cred*cred){
	task_ptrace_creds who={.uid=cred->ruid,.euid=cred->uid,.effective=cred->caps,
		.role=cred->role,.valid=true};
	return cred_is_full_admin(&who,NS_CAP_SYS_ADMIN);
}

// bus 0 is the kernel's own walk, which sees every name
bool ipcbus_perm_listed_locked(const ipcbus_perm*perm,uint64_t bus,const perm_cred*cred){
	return !bus||!perm||!perm->owner_bus||bus==perm->owner_bus||bus==perm->peer_bus||
		(cred&&perm_admin_override(cred));
}

bool ipcbus_perm_allows_locked(const ipcbus_perm*perm,const perm_cred*cred,uint32_t want){
	perm_cred subject;
	ipcbus_kpublication*pub=perm?perm->publication:NULL;
	if(pub&&(!__atomic_load_n(&pub->open,__ATOMIC_ACQUIRE)||
		(pub->mm&&cred&&cred->mm!=pub->mm)||
		(pub->service[0]&&cred&&(cred->role!=AUX_ROLE_SERVICE||strcmp(cred->unit,pub->service)))))
		return false;
	/* Kernel access has no bus credential; only another bus is denied. */
	if(perm&&perm->peer_bus&&!perm->owner_bus&&cred)return false;
	if(perm&&perm->invalid)return false;
	if(perm&&perm->owner_bus&&cred&&cred->bus!=perm->owner_bus&&cred->bus!=perm->peer_bus)return false;
	if(perm&&perm->service[0]&&cred&&
		(cred->role!=AUX_ROLE_SERVICE||strcmp(cred->unit,perm->service))&&
		!perm_admin_override(cred))return false;
	if(perm&&cred&&(want&PERM_READ)&&
		(cred->caps&perm->read_caps)!=perm->read_caps)return false;
	if(!cred||!perm)return true;
	if(!cred->kernel){
		if((perm->role_flags&IPCBUS_ADMIN_ONLY)&&cred->role!=AUX_ROLE_ADMIN)return false;
		if((perm->role_flags&IPCBUS_SYSTEM_ONLY)&&!system_unit_allowed(cred)&&
			!(perm->role_flags&IPCBUS_THERMAL_ONLY&&thermal_unit_allowed(cred)))return false;
		if((perm->role_flags&IPCBUS_THERMAL_ONLY)&&!system_unit_allowed(cred)&&
			!thermal_unit_allowed(cred))return false;
	}
	if(perm->device_acl){
		uint32_t device_want=want&(PERM_READ|PERM_WRITE);
		if(want&(PERM_EXEC|PERM_RUN))device_want|=perm->device_want;
		return devfs_acl_allows(perm->device_acl,cred,device_want);
	}
	/* Asking for a capability is audited, so ask only for what the mode denies. */
	if(!perm_check_dac(cred,perm->uid,perm->gid,perm->mode,perm->acl,want))return true;
	subject = *cred;
	if((want&(PERM_READ|PERM_WRITE|PERM_EXEC))&&
		perm_capable(cred,NS_CAP_IPC_OWNER))
		want &= ~(PERM_READ|PERM_WRITE|PERM_EXEC);
	if((want&PERM_EXEC)&&(perm->mode&0111)&&perm_capable(cred,NS_CAP_DAC_OVERRIDE))
		want&=~PERM_EXEC;
	subject.caps = 0;
	return !perm_check(&subject,perm->uid,perm->gid,perm->mode,
		perm->acl,want);
}

bool ipcbus_perm_allows(ipcbus_entry*e,const ipcbus_perm*perm,const perm_cred*cred,uint32_t want){
	bool allowed;
	spinlock_lock(&e->lock);
	allowed=ipcbus_perm_allows_locked(perm,cred,want);
	spinlock_unlock(&e->lock);
	return allowed;
}

const ipcbus_perm*ipcbus_entry_perm_locked(const ipcbus_entry*e){
	switch(e->kind){
		case IPCBUS_KIND_CHANNEL:return e->ch?&e->ch->perm:NULL;
		case IPCBUS_KIND_METHOD:return e->m?&e->m->perm:NULL;
		case IPCBUS_KIND_PROPERTY:return e->prop?&e->prop->perm:NULL;
		default:return NULL;
	}
}

void ipcbus_perm_copy(ipcbus_entry*e,const ipcbus_perm*perm,ipcbus_perm*out){
	spinlock_lock(&e->lock);
	*out=*perm;
	ipcbus_kpublication_get(out->publication);
	perm_acl_get(out->acl);
	devfs_acl_get(out->device_acl);
	spinlock_unlock(&e->lock);
}

int ipcbus_perm_change(ipcbus_entry*e,ipcbus_perm*perm,const perm_cred*cred,uint32_t flags,uint32_t uid,uint32_t gid,uint32_t mode,const void*data,size_t len){
	perm_acl*acl=NULL,*old=NULL;
	bool from_acl=false;
	uint32_t acl_mode=0;
	int r=0;
	if((r=security_ipcbus_setperm(cred,e)))return r;
	if(flags&~PERM_FLAGS)return EINVAL;
	if((flags&IPCBUS_PERM_MODE)&&(mode&~PERM_MODE_BITS))return EINVAL;
	if((flags&IPCBUS_PERM_ACL)&&len){
		if((r=perm_acl_parse(data,len,&acl)))return r;
		// a list says what the bits are; one of the base entries alone is only that
		if((from_acl=acl!=NULL)){
			acl_mode=perm_acl_mode(acl);
			if(perm_acl_minimal(acl)){
				perm_acl_put(acl);
				acl=NULL;
			}
		}
	}
	spinlock_lock(&e->lock);
	if(perm->device_acl)r=EPERM;
	else if(perm->invalid)r=EACCES;
	else if(cred&&ipcbus_kernel_name(e->key))r=EPERM;
	else if(cred&&!perm_is_owner(cred,perm->uid))r=EPERM;
	// Giving away ownership remains a root operation. CAP_IPC_OWNER bypasses
	// object access checks, but does not turn a non-owner into the owner.
	else if(cred&&(flags&IPCBUS_PERM_OWNER)&&cred->uid&&uid!=perm->uid)r=EPERM;
	else if(cred&&(flags&IPCBUS_PERM_GROUP)&&gid!=perm->gid&&
		!perm_may_chgrp(cred,gid))r=EPERM;
	else{
		if(flags&IPCBUS_PERM_OWNER)perm->uid=uid;
		if(flags&IPCBUS_PERM_GROUP)perm->gid=gid;
		if(flags&IPCBUS_PERM_ACL){
			old=perm->acl;
			perm->acl=acl;
			acl=NULL;
			if(from_acl)perm->mode=acl_mode;
		}
		if(flags&IPCBUS_PERM_MODE)perm->mode=mode;
	}
	spinlock_unlock(&e->lock);
	perm_acl_put(old);
	perm_acl_put(acl);
	return r;
}
