/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * User and group ids
 *
 * Each task has the real, effective and saved ids Linux has, and its
 * supplementary groups. CAP_SETUID or CAP_SETGID allows arbitrary IDs;
 * anyone else may only move among the ids it already has, as POSIX says:
 * which is how a program that started as root drops its privileges for
 * good, or for a while. Only the calling thread changes, as on Linux,
 * where libc makes every thread follow.
 *
 * The ids say who a task is to whatever asks: file permissions and IPCBUS
 * objects check the effective ones (kernel/task/perm.c), access(2) the
 * real ones, and exec of a set-user-id or set-group-id file sets the
 * effective and saved ids to its owner or group. Each task also has the
 * umask its new files lose bits to.
 */
#include "../task.h"
#include <defines.h>
#include <errno.h>
#include <kernel/core/initdata.h>
#include <kernel/core/sections.h>
#include <kernel/mm/vma.h>
#include <kernel/ns/capable.h>
#include <kernel/security/commoncap.h>
#include <kernel/security/security.h>
#include <kernel/task/syscall.h>
#include <kernel/soc/cpu.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

// what -1 means for each id: leave it as it is
#define KEEP ((uint32_t)-1)

#ifdef CONFIG_FULL_SELFTEST
static void(*setgroups_test_hook)(void*,unsigned,unsigned);
static void*setgroups_test_context;

void syscall_setgroups_test_set_hook(
	void(*hook)(void*,unsigned,unsigned),void*context
){
	setgroups_test_hook=hook;
	setgroups_test_context=context;
}
#endif

int task_creds_copy(task*child,const task*parent){
	struct security_cred old=security_cred_read(parent),next=old;
	int error=security_cred_duplicate(&next,&old);
	if(error)return error;
	child->ngroups=parent->ngroups;
	memcpy(child->groups,parent->groups,sizeof(child->groups));
	child->aux_role = parent->aux_role;
	child->aux_role_instance = parent->aux_role_instance;
	child->aux_role_service_uid = parent->aux_role_service_uid;
	child->aux_role_service_gid = parent->aux_role_service_gid;
	child->aux_role_image = parent->aux_role_image;
	strlcpy(child->aux_role_unit, parent->aux_role_unit, sizeof(child->aux_role_unit));
	child->aux_role_pending = parent->aux_role_pending;
	child->aux_service_grants = parent->aux_service_grants;
	child->aux_role_pending_grants = parent->aux_role_pending_grants;
	child->aux_app = parent->aux_app;
	child->aux_app_role = parent->aux_app_role;
	strlcpy(child->aux_app_unit, parent->aux_app_unit, sizeof(child->aux_app_unit));
	child->aux_role_grant_admin = parent->aux_role_grant_admin;
	child->aux_role_grant_accessibility = parent->aux_role_grant_accessibility;
	memcpy(child->rlimits,parent->rlimits,sizeof(child->rlimits));
	security_cred_commit(child,&next);
	return 0;
}

void task_aux_role_install(task *t, uint8_t role, const char *unit,
	bool grant_admin)
{
	if (!t)
		return;
	t->aux_role = role;
	t->aux_role_instance = role == AUX_ROLE_SERVICE ? t->instance : 0;
	t->aux_role_service_uid = role == AUX_ROLE_SERVICE ? t->euid : 0;
	t->aux_role_service_gid = role == AUX_ROLE_SERVICE ? t->egid : 0;
	t->aux_role_image = 0;
	t->aux_role_pending = false;
	t->aux_role_grant_admin = role == AUX_ROLE_SERVICE && grant_admin;
	t->aux_role_grant_accessibility = false;
	t->aux_service_grants = 0;
	t->aux_role_pending_grants = 0;
	strlcpy(t->aux_role_unit, role == AUX_ROLE_SERVICE && unit ? unit : "",
		sizeof(t->aux_role_unit));
	if (role != AUX_ROLE_NONE && t->mm)
		__atomic_store_n(&t->mm->nondumpable, true, __ATOMIC_RELEASE);
}

bool task_in_group(const task*t,gid_t gid){
	if(t->egid==gid)return true;
	for(uint32_t i=0;i<t->ngroups;i++)if(t->groups[i]==gid)return true;
	return false;
}

// an id an unprivileged task may take: one of the three it has
static bool held(uint32_t id,uint32_t r,uint32_t e,uint32_t s){
	return id==r||id==e||id==s;
}

/*
 * setresuid and setresgid: each id KEEP or a new one, which root may
 * choose freely and anyone else among the ids it holds.
 */
static int set_res(uint32_t*r,uint32_t*e,uint32_t*s,uint32_t nr,uint32_t ne,uint32_t ns,bool root){
	if(!root&&((nr!=KEEP&&!held(nr,*r,*e,*s))||(ne!=KEEP&&!held(ne,*r,*e,*s))||(ns!=KEEP&&!held(ns,*r,*e,*s))))
		return EPERM;
	if(nr!=KEEP)*r=nr;
	if(ne!=KEEP)*e=ne;
	if(ns!=KEEP)*s=ns;
	return 0;
}

/*
 * setreuid and setregid: the real id may become the real or effective
 * one, the effective any of the three; when the real one is set, or the
 * effective one to other than the old real one, the saved one follows it.
 */
static int set_re(uint32_t*r,uint32_t*e,uint32_t*s,uint32_t nr,uint32_t ne,bool root){
	uint32_t old=*r;
	if(!root&&((nr!=KEEP&&nr!=*r&&nr!=*e)||(ne!=KEEP&&!held(ne,*r,*e,*s))))return EPERM;
	if(nr!=KEEP)*r=nr;
	if(ne!=KEEP)*e=ne;
	if(nr!=KEEP||(ne!=KEEP&&ne!=old))*s=*e;
	return 0;
}

// setuid and setgid: root sets all three, anyone else only the effective one
static int set_id(uint32_t*r,uint32_t*e,uint32_t*s,uint32_t id,bool root){
	if(root){
		*r=*e=*s=id;
		return 0;
	}
	if(id!=*r&&id!=*s)return EPERM;
	*e=id;
	return 0;
}

static task*current_user(void){
	task*t=task_current();
	return t&&t->mm?t:NULL;
}

static intn_t put_ids(task*t,uintn_t a,uintn_t b,uintn_t c,uint32_t r,uint32_t e,uint32_t s){
	int w;
	if((w=mm_copy_to_user(t->mm,a,&r,sizeof(r)))||(w=mm_copy_to_user(t->mm,b,&e,sizeof(e)))||
		(w=mm_copy_to_user(t->mm,c,&s,sizeof(s))))return -w;
	return 0;
}

#define ID_GETTER(_name,_field) \
	static intn_t sys_##_name(uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){ \
		task*t=task_current(); \
		(void)a0;(void)a1;(void)a2;(void)a3;(void)a4;(void)a5; \
		return t?(intn_t)t->_field:-ESRCH; \
	}

ID_GETTER(getuid,uid)
ID_GETTER(geteuid,euid)
ID_GETTER(getgid,gid)
ID_GETTER(getegid,egid)

/*
 * An id set: a process whose effective ids changed forgets its parent
 * death signal, as on Linux, so the one who set it cannot have it sent to
 * what it became.  Nobody left as root loses permitted and effective
 * unless KEEPCAPS or NO_SETUID_FIXUP is set; leaving effective root
 * always clears effective, and entering it makes effective the permitted
 * set again. Ambient is cleared when all root IDs are given up.
 */
static intn_t ids_set(task*t,uint32_t old_uid,uint32_t old_euid,
	uint32_t old_suid,uint32_t old_egid,int r){
	bool service_egid_change=t->aux_role==AUX_ROLE_SERVICE&&
		t->aux_role_pending==AUX_ROLE_NONE;
	if(t->euid!=old_euid||t->egid!=old_egid)t->pdeath_signal=0;
	if(r)return -r;
	if(t->uid||t->euid||t->suid){
		if(t->aux_role==AUX_ROLE_ADMIN)
			task_aux_role_install(t,AUX_ROLE_NONE,NULL,0);
		if(t->aux_role_pending==AUX_ROLE_ADMIN)
			t->aux_role_pending=AUX_ROLE_NONE;
		t->aux_role_grant_admin=false;
		t->aux_service_grants=0;
		t->aux_role_pending_grants=0;
	}
	/* An active service may temporarily change only its effective group. */
	if(t->aux_role_service_uid!=t->uid||t->aux_role_service_uid!=t->euid||
		t->aux_role_service_uid!=t->suid||t->aux_role_service_gid!=t->gid||
		(!service_egid_change&&t->aux_role_service_gid!=t->egid)||
		t->aux_role_service_gid!=t->sgid){
		if(t->aux_role==AUX_ROLE_SERVICE||t->aux_role==AUX_ROLE_ACCESSIBILITY){
			t->aux_role=AUX_ROLE_NONE;
			t->aux_role_instance=0;
			t->aux_role_service_uid=0;
			t->aux_role_service_gid=0;
			t->aux_role_image=0;
			t->aux_role_unit[0]=0;
		}
		if(t->aux_role_pending==AUX_ROLE_SERVICE||
			t->aux_role_pending==AUX_ROLE_ACCESSIBILITY){
			t->aux_role_pending=AUX_ROLE_NONE;
			t->aux_role_instance=0;
			t->aux_role_service_uid=0;
			t->aux_role_service_gid=0;
			t->aux_role_image=0;
			t->aux_role_unit[0]=0;
		}
		t->aux_role_grant_accessibility=false;
	}
	(void)old_uid;(void)old_suid;
	return 0;
}

// the user ids before, kept apart from the call that may change them
#define SET_IDS(t,call) ({ \
	sched_lock_acquire(); \
	uint32_t _uid=(t)->uid,_euid=(t)->euid,_suid=(t)->suid; \
	uint32_t _egid=(t)->egid; \
	struct security_cred _old=security_cred_read(t),_ids=_old; \
	int _r=(call); \
	if(!_r){ \
		_r=security_cred_duplicate(&_ids,&_old); \
		if(!_r){ \
			_r=security_task_fix_setuid(&_ids,&_old); \
			if(!_r)_r=security_task_fix_setgid(&_ids,&_old); \
			if(!_r)security_cred_commit(t,&_ids); \
			else security_cred_abort(&_ids); \
		} \
	} \
	if(!_r&&(t)->uid!=_uid)sched_app_account_uid_changed(t); \
	intn_t _result=_r?-_r:ids_set((t),_uid,_euid,_suid,_egid,0); \
	bool _changed=!_r&&((t)->euid!=_euid||(t)->egid!=_egid); \
	if(!_r)(t)->generation++; \
	if(_changed) \
		__atomic_store_n(&(t)->mm->nondumpable,true,__ATOMIC_RELEASE); \
	sched_lock_release(); \
	if(!_r){ \
		int _revoke=mm_revoke_cred_mappings((t)->mm); \
		if(_revoke){ \
			log_warn("credential mapping revoke failed after id change: %s",strerror(_revoke)); \
			signal_send_process((t),SIGKILL,SI_KERNEL,0); \
			_result=-_revoke; \
		} \
	} \
	if(!_result)task_note_change(t); \
	_result; \
})

static intn_t sys_setuid(uintn_t id,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	task*t=current_user();
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!t)return -ESRCH;
	bool privileged=task_capable(t,NS_CAP_SETUID);
	return SET_IDS(t,set_id(&_ids.uid,&_ids.euid,&_ids.suid,(uint32_t)id,privileged));
}

static intn_t sys_setgid(uintn_t id,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	task*t=current_user();
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!t)return -ESRCH;
	bool privileged=task_capable(t,NS_CAP_SETGID);
	return SET_IDS(t,set_id(&_ids.gid,&_ids.egid,&_ids.sgid,(uint32_t)id,privileged));
}

static intn_t sys_setreuid(uintn_t r,uintn_t e,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	task*t=current_user();
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!t)return -ESRCH;
	bool privileged=task_capable(t,NS_CAP_SETUID);
	return SET_IDS(t,set_re(&_ids.uid,&_ids.euid,&_ids.suid,(uint32_t)r,(uint32_t)e,privileged));
}

static intn_t sys_setregid(uintn_t r,uintn_t e,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	task*t=current_user();
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!t)return -ESRCH;
	bool privileged=task_capable(t,NS_CAP_SETGID);
	return SET_IDS(t,set_re(&_ids.gid,&_ids.egid,&_ids.sgid,(uint32_t)r,(uint32_t)e,privileged));
}

static intn_t sys_setresuid(uintn_t r,uintn_t e,uintn_t s,uintn_t a3,uintn_t a4,uintn_t a5){
	task*t=current_user();
	(void)a3;(void)a4;(void)a5;
	if(!t)return -ESRCH;
	bool privileged=task_capable(t,NS_CAP_SETUID);
	return SET_IDS(t,set_res(&_ids.uid,&_ids.euid,&_ids.suid,(uint32_t)r,(uint32_t)e,(uint32_t)s,privileged));
}

static intn_t sys_setresgid(uintn_t r,uintn_t e,uintn_t s,uintn_t a3,uintn_t a4,uintn_t a5){
	task*t=current_user();
	(void)a3;(void)a4;(void)a5;
	if(!t)return -ESRCH;
	bool privileged=task_capable(t,NS_CAP_SETGID);
	return SET_IDS(t,set_res(&_ids.gid,&_ids.egid,&_ids.sgid,(uint32_t)r,(uint32_t)e,(uint32_t)s,privileged));
}

static intn_t sys_getresuid(uintn_t r,uintn_t e,uintn_t s,uintn_t a3,uintn_t a4,uintn_t a5){
	task*t=current_user();
	(void)a3;(void)a4;(void)a5;
	if(!t)return -ESRCH;
	return put_ids(t,r,e,s,t->uid,t->euid,t->suid);
}

static intn_t sys_getresgid(uintn_t r,uintn_t e,uintn_t s,uintn_t a3,uintn_t a4,uintn_t a5){
	task*t=current_user();
	(void)a3;(void)a4;(void)a5;
	if(!t)return -ESRCH;
	return put_ids(t,r,e,s,t->gid,t->egid,t->sgid);
}

// with size 0 only how many there are
static intn_t sys_getgroups(uintn_t size,uintn_t list,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	task*t=current_user();
	int r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!t)return -ESRCH;
	if(!size)return t->ngroups;
	if(size<t->ngroups)return -EINVAL;
	if(t->ngroups&&(r=mm_copy_to_user(t->mm,list,t->groups,t->ngroups*sizeof(t->groups[0]))))return -r;
	return t->ngroups;
}

static intn_t sys_setgroups(uintn_t size,uintn_t list,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	gid_t groups[TASK_NGROUPS];
	task*t=current_user();
	int r;
#ifdef CONFIG_FULL_SELFTEST
	unsigned test_depth=0;
	bool observe_depth=false;
#endif
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!t)return -ESRCH;
	if(!task_capable(t,NS_CAP_SETGID))return -EPERM;
	if(size>TASK_NGROUPS)return -EINVAL;
	if(size&&(r=mm_copy_from_user(t->mm,groups,list,size*sizeof(groups[0]))))return -r;
#ifdef CONFIG_FULL_SELFTEST
	if(setgroups_test_hook){
		cpu_atomic_enter();
		test_depth=cpu_get_current()->atomic_depth;
		observe_depth=true;
	}
#endif
	sched_lock_acquire();
	struct security_cred old=security_cred_read(t),next=old;
	next.ngroups=(uint32_t)size;
	memcpy(next.groups,groups,size*sizeof(groups[0]));
	r=security_cred_duplicate(&next,&old);
	if(!r){
		r=security_task_fix_setgroups(&next,&old);
		if(!r)security_cred_commit(t,&next);
		else security_cred_abort(&next);
	}
	if(!r){
		t->generation++;
		if(t->aux_role==AUX_ROLE_SERVICE||t->aux_role==AUX_ROLE_ACCESSIBILITY||
			t->aux_role_pending==AUX_ROLE_SERVICE||
			t->aux_role_pending==AUX_ROLE_ACCESSIBILITY){
			t->aux_role=AUX_ROLE_NONE;
			t->aux_role_pending=AUX_ROLE_NONE;
			t->aux_role_instance=0;
			t->aux_role_service_uid=0;
			t->aux_role_service_gid=0;
			t->aux_role_image=0;
			t->aux_role_unit[0]=0;
		}
		t->aux_role_grant_admin=false;
		t->aux_role_grant_accessibility=false;
	}
	sched_lock_release();
	if(r){
#ifdef CONFIG_FULL_SELFTEST
		if(observe_depth){
			setgroups_test_hook(setgroups_test_context,test_depth,
				cpu_get_current()->atomic_depth);
			cpu_atomic_exit();
		}
#endif
		return -r;
	}
	t->generation++;
	if(t->aux_role==AUX_ROLE_SERVICE||t->aux_role==AUX_ROLE_ACCESSIBILITY||
		t->aux_role_pending==AUX_ROLE_SERVICE||
		t->aux_role_pending==AUX_ROLE_ACCESSIBILITY){
		t->aux_role=AUX_ROLE_NONE;
		// the admin a service already asked for with its grant is no part of the identity this ends
		if(t->aux_role_pending!=AUX_ROLE_ADMIN)t->aux_role_pending=AUX_ROLE_NONE;
		t->aux_role_instance=0;
		t->aux_role_service_uid=0;
		t->aux_role_service_gid=0;
		t->aux_role_image=0;
		t->aux_role_unit[0]=0;
	}
	t->aux_role_grant_admin=false;
	t->aux_role_grant_accessibility=false;
	task_note_change(t);
#ifdef CONFIG_FULL_SELFTEST
	if(observe_depth){
		setgroups_test_hook(setgroups_test_context,test_depth,
			cpu_get_current()->atomic_depth);
		cpu_atomic_exit();
	}
#endif
	/* Mappings made with the old groups must not outlive them. */
	if((r=mm_revoke_cred_mappings(t->mm))){
		log_warn("credential mapping revoke failed after group change: %s",strerror(r));
		signal_send_process(t,SIGKILL,SI_KERNEL,0);
		return -r;
	}
	return 0;
}

REGISTER_SYSCALL(getuid,SYS_getuid,"getuid",sys_getuid);
REGISTER_SYSCALL(geteuid,SYS_geteuid,"geteuid",sys_geteuid);
REGISTER_SYSCALL(getgid,SYS_getgid,"getgid",sys_getgid);
REGISTER_SYSCALL(getegid,SYS_getegid,"getegid",sys_getegid);
REGISTER_SYSCALL(setuid,SYS_setuid,"setuid",sys_setuid);
REGISTER_SYSCALL(setgid,SYS_setgid,"setgid",sys_setgid);
REGISTER_SYSCALL(setreuid,SYS_setreuid,"setreuid",sys_setreuid);
REGISTER_SYSCALL(setregid,SYS_setregid,"setregid",sys_setregid);
REGISTER_SYSCALL(setresuid,SYS_setresuid,"setresuid",sys_setresuid);
REGISTER_SYSCALL(setresgid,SYS_setresgid,"setresgid",sys_setresgid);
REGISTER_SYSCALL(getresuid,SYS_getresuid,"getresuid",sys_getresuid);
REGISTER_SYSCALL(getresgid,SYS_getresgid,"getresgid",sys_getresgid);
REGISTER_SYSCALL(getgroups,SYS_getgroups,"getgroups",sys_getgroups);
REGISTER_SYSCALL(setgroups,SYS_setgroups,"setgroups",sys_setgroups);
