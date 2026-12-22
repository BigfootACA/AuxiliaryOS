/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * prctl and resource limits
 *
 * prctl knows what a service manager asks of it: being the subreaper of
 * what it starts, a signal when the parent ends, giving up gaining
 * privileges through exec, and the process's name. Resource limits are
 * kept for every one of Linux's, and the descriptor one is enforced.
 */
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<errno.h>
#include<string.h>
#include<stdlib.h>
#include"../task.h"
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/security/seccomp.h>
#include<linux/seccomp.h>
#include<kernel/task/signal.h>
#include<kernel/mm/vma.h>
#include<kernel/ns/capable.h>
#include<kernel/security/security.h>
#include<kernel/ns/pid.h>
#include<kernel/fs/filesystem.h>
#if defined(__aarch64__)
#include<platform.h>
#include<asm/hwcap.h>
#endif

#define PR_SET_PDEATHSIG        1
#define PR_GET_PDEATHSIG        2
#define PR_GET_DUMPABLE         3
#define PR_SET_DUMPABLE         4
#define PR_SET_KEEPCAPS         8
#define PR_GET_KEEPCAPS         7
#define PR_SET_NAME            15
#define PR_GET_NAME            16
#define PR_GET_SECCOMP         21
#define PR_SET_SECCOMP         22
#define PR_CAPBSET_READ 23
#define PR_CAPBSET_DROP 24
#define PR_SET_SECUREBITS 28
#define PR_GET_SECUREBITS 27
#define PR_SET_CHILD_SUBREAPER 36
#define PR_GET_CHILD_SUBREAPER 37
#define PR_SET_NO_NEW_PRIVS    38
#define PR_GET_NO_NEW_PRIVS    39
#define PR_AUX_SET_EXEC_ROLE   0x415801
#define PR_AUX_SET_APP_IDENTITY 0x415802
#define PR_AUX_GRANT_ADMIN     1
#define PR_AUX_GRANT_ACCESSIBILITY 2
#define PR_AUX_GRANT_APP_EVENTS 4
#define PR_CAP_AMBIENT         47
#define PR_CAP_AMBIENT_IS_SET  1
#define PR_CAP_AMBIENT_RAISE   2
#define PR_CAP_AMBIENT_LOWER   3
#define PR_CAP_AMBIENT_CLEAR_ALL 4
#define PR_SVE_SET_VL          50
#define PR_SVE_GET_VL          51

// Linux's default sysctl_nr_open, independent of our smaller fd table
#define RLIMIT_NOFILE_MAX 1048576U

static task*current_user(void){
	task*t=task_current();
	return t&&t->mm?t:NULL;
}

static bool unit_is_kifs(task *t, const char *unit)
{
	file *fo;
	char path[128];
	bool ok = false;

	if (!t || !unit || !unit[0])
		return false;
	snprintf(path, sizeof(path), "/kifs/etc/esysmgr/units/%s.yaml", unit);
	if (file_open(NULL, &fo, path, FILE_PATH | FILE_EXEC))
		return false;
	ok = fo->fs && fo->fs->drv && !strcmp(fo->fs->drv->name, "kifs");
	file_unref(fo);
	return ok;
}

static intn_t set_exec_role(task *t, uintn_t role, uintn_t unit_addr, uintn_t flags)
{
	char unit[64] = {0};
	int r;

	if (flags & ~(uintn_t)(PR_AUX_GRANT_ADMIN|PR_AUX_GRANT_ACCESSIBILITY|
		PR_AUX_GRANT_APP_EVENTS))
		return -EINVAL;
	if (role < AUX_ROLE_NONE || role > AUX_ROLE_ACCESSIBILITY)
		return -EINVAL;
	if (role == AUX_ROLE_NONE) {
		if (flags)
			return -EINVAL;
		task_aux_role_install(t,AUX_ROLE_NONE,NULL,0);
		return 0;
	}
	if (role == AUX_ROLE_ADMIN) {
		if (flags || !t->aux_role_grant_admin || t->uid || t->euid || t->suid)
			return -EPERM;
		t->aux_role_pending = AUX_ROLE_ADMIN;
		t->aux_role_instance = 0;
		t->aux_role_grant_admin = false;
		t->aux_role_service_uid = 0;
		t->aux_role_service_gid = 0;
		t->aux_role_pending_grants = 0;
		t->aux_role_unit[0] = 0;
		return 0;
	}
	if (role == AUX_ROLE_ACCESSIBILITY) {
		if (flags || t->aux_role != AUX_ROLE_SERVICE ||
			!t->aux_role_grant_accessibility || !t->aux_role_instance ||
			!t->aux_role_unit[0] ||
			t->uid != t->aux_role_service_uid ||
			t->euid != t->aux_role_service_uid ||
			t->suid != t->aux_role_service_uid ||
			t->gid != t->aux_role_service_gid ||
			t->egid != t->aux_role_service_gid ||
			t->sgid != t->aux_role_service_gid ||
			!unit_is_kifs(t, t->aux_role_unit))
			return -EPERM;
		t->aux_role_pending = AUX_ROLE_ACCESSIBILITY;
		t->aux_role_grant_accessibility = false;
		return 0;
	}
	if (role != AUX_ROLE_SERVICE ||
		(t->aux_role != AUX_ROLE_MANAGER && t->aux_role != AUX_ROLE_SERVICE))
		return -EPERM;
	if (unit_addr) {
		r = mm_copy_str_from_user(t->mm, unit, unit_addr, sizeof(unit));
		if (r)
			return -r;
		if (!unit[0] || strchr(unit,'/') || strstr(unit,".."))
			return -EINVAL;
	} else {
		return -EINVAL;
	}
	if (!unit_is_kifs(t, unit))
		return -EPERM;
	if (t->aux_role == AUX_ROLE_SERVICE &&
		(flags || !t->aux_role_instance || strcmp(t->aux_role_unit, unit) ||
		 t->uid != t->aux_role_service_uid || t->euid != t->aux_role_service_uid ||
		 t->suid != t->aux_role_service_uid || t->gid != t->aux_role_service_gid ||
		 t->egid != t->aux_role_service_gid || t->sgid != t->aux_role_service_gid))
		return -EPERM;
	t->aux_role_pending = AUX_ROLE_SERVICE;
	t->aux_role_instance = t->instance;
	t->aux_role_service_uid = t->euid;
	t->aux_role_service_gid = t->egid;
	t->aux_role_grant_admin = (flags & PR_AUX_GRANT_ADMIN) != 0;
	t->aux_role_grant_accessibility =
		(flags & PR_AUX_GRANT_ACCESSIBILITY) != 0;
	t->aux_role_pending_grants = flags & PR_AUX_GRANT_APP_EVENTS ?
		AUX_SERVICE_GRANT_APP_EVENTS : 0;
	strlcpy(t->aux_role_unit, unit, sizeof(t->aux_role_unit));
	return 0;
}

static intn_t set_app_identity(task*t,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4){
	static uint64_t serial;
	if(t->aux_app||(t->aux_role!=AUX_ROLE_MANAGER&&t->aux_role!=AUX_ROLE_SERVICE)||
		!task_capable(t,NS_CAP_SETUID))return -EPERM;
	if(a1||a2||a3||a4)return -EINVAL;
	if(!task_is_single_threaded(t))return -EBUSY;
	strlcpy(t->aux_app_unit,t->aux_role_unit,sizeof(t->aux_app_unit));
	t->aux_app_role=t->aux_role;
	__atomic_store_n(&t->aux_app,__atomic_add_fetch(&serial,1,__ATOMIC_RELAXED),__ATOMIC_RELEASE);
	return 0;
}

// the process leader of t, whose process-wide settings these are, referenced
static task*leader_of(task*t){
	return t->pid==t->tgid?task_get(t):task_find_get(t->tgid);
}

static intn_t put_int(task*t,uintn_t addr,int value){
	return mm_copy_to_user(t->mm,addr,&value,sizeof(value))?-EFAULT:0;
}

static intn_t set_name(task*t,uintn_t addr){
	char name[TASK_COMM_LEN],*copy,*old;
	size_t len;
	int r;
	if((r=mm_copy_str_from_user(t->mm,name,addr,sizeof(name)))&&r!=ENAMETOOLONG)return -r;
	name[sizeof(name)-1]=0;
	len=strlen(name);
	if(!(copy=malloc(len+1)))return -ENOMEM;
	memcpy(copy,name,len+1);
	sched_lock_acquire();
	old=t->name;
	if(old&&!strcmp(old,copy)){
		sched_lock_release();
		free(copy);
		return 0;
	}
	t->name=copy;
	sched_lock_release();
	free(old);
	task_note_change(t);
	return 0;
}

static intn_t get_name(task*t,uintn_t addr){
	char name[TASK_COMM_LEN]={0};
	sched_lock_acquire();
	if(t->name)strlcpy(name,t->name,sizeof(name));
	sched_lock_release();
	return mm_copy_to_user(t->mm,addr,name,sizeof(name))?-EFAULT:0;
}

static intn_t sys_prctl(uintn_t option,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	task*t=current_user(),*leader;
	intn_t r=0;
	(void)a5;
	if(!t)return -ESRCH;
	int error=security_task_prctl(t,option,a1,a2,a3,a4);
	if(error)return -error;
	switch(option){
#if defined(__aarch64__)
		case PR_SVE_SET_VL:
			if(!(arm_hwcap()&HWCAP_SVE)||a1<16||a1>0xffff||a1%16||a2||a3||a4)return -EINVAL;
			return 16;
		case PR_SVE_GET_VL:
			return arm_hwcap()&HWCAP_SVE?16:-EINVAL;
#endif
		case PR_SET_PDEATHSIG:
			if(a1>NSIG)return -EINVAL;
			t->pdeath_signal=(int)a1;
			return 0;
		case PR_GET_PDEATHSIG:return put_int(t,a1,t->pdeath_signal);
		case PR_GET_DUMPABLE:
		case PR_SET_DUMPABLE:
			if(option==PR_SET_DUMPABLE&&a1>1)return -EINVAL;
			if(option==PR_SET_DUMPABLE&&a1&&t->aux_role!=AUX_ROLE_NONE&&t->aux_role!=AUX_ROLE_ADMIN)return -EPERM;
			if(!t->mm)return -ESRCH;
			if(option==PR_SET_DUMPABLE)__atomic_store_n(&t->mm->nondumpable,!a1,__ATOMIC_RELAXED);
			else r=!__atomic_load_n(&t->mm->nondumpable,__ATOMIC_RELAXED);
			return r;
		case PR_SET_KEEPCAPS:
			if (a1 > 1 || a2 || a3 || a4)
				return -EINVAL;
			if (t->securebits & SECBIT_KEEP_CAPS_LOCKED)
				return -EPERM;
			if (a1)
				t->securebits |= SECBIT_KEEP_CAPS;
			else
				t->securebits &= ~SECBIT_KEEP_CAPS;
			t->keep_caps=a1!=0;
			return 0;
		case PR_GET_KEEPCAPS:
			if(a1||a2||a3||a4)return -EINVAL;
			return t->keep_caps;
		case PR_CAPBSET_READ:
			if (a1 > NS_CAP_LAST || a2 || a3 || a4)
				return -EINVAL;
			return (t->cap_bounding & (1ULL << a1)) != 0;
		case PR_CAPBSET_DROP:
			if (a1 > NS_CAP_LAST || a2 || a3 || a4)
				return -EINVAL;
			if (!task_capable(t, NS_CAP_SETPCAP))
				return -EPERM;
			t->cap_bounding &= ~(1ULL << a1);
			return 0;
		case PR_SET_SECUREBITS:
			if (a2 || a3 || a4 || (a1 & ~SECURE_ALL_BITS))
				return -EINVAL;
			if (!task_capable(t, NS_CAP_SETPCAP))
				return -EPERM;
			if ((a1 & t->securebits & SECURE_ALL_LOCKS) !=
			    (t->securebits & SECURE_ALL_LOCKS))
				return -EPERM;
			if (((a1 ^ t->securebits) & SECBIT_NOROOT) &&
			    (t->securebits & SECBIT_NOROOT_LOCKED))
				return -EPERM;
			if (((a1 ^ t->securebits) & SECBIT_NO_SETUID_FIXUP) &&
			    (t->securebits & SECBIT_NO_SETUID_FIXUP_LOCKED))
				return -EPERM;
			if (((a1 ^ t->securebits) &
			     SECBIT_NO_CAP_AMBIENT_RAISE) &&
			    (t->securebits &
			     SECBIT_NO_CAP_AMBIENT_RAISE_LOCKED))
				return -EPERM;
			if (((a1 ^ t->securebits) & SECBIT_KEEP_CAPS) &&
			    (t->securebits & SECBIT_KEEP_CAPS_LOCKED))
				return -EPERM;
			t->securebits = (uint32_t)a1;
			t->keep_caps = (t->securebits & SECBIT_KEEP_CAPS) != 0;
			return 0;
		case PR_GET_SECUREBITS:
			if (a1 || a2 || a3 || a4)
				return -EINVAL;
			return (intn_t)t->securebits;
		case PR_SET_NAME:return set_name(t,a1);
		case PR_GET_NAME:return get_name(t,a1);
		case PR_SET_CHILD_SUBREAPER:
		case PR_GET_CHILD_SUBREAPER:
			// the process's, whichever of its threads asks
			if(!(leader=leader_of(t)))return -ESRCH;
			if(option==PR_SET_CHILD_SUBREAPER)leader->child_subreaper=a1!=0;
			else r=put_int(t,a1,leader->child_subreaper);
			task_put(leader);
			return r;
		case PR_SET_NO_NEW_PRIVS:
			// it can only ever be set
			if(a1!=1||a2||a3||a4)return -EINVAL;
			t->no_new_privs=true;
			return 0;
		case PR_GET_SECCOMP:
			return seccomp_filter_count(t)?SECCOMP_MODE_FILTER:SECCOMP_MODE_DISABLED;
		case PR_SET_SECCOMP:
			if(a1!=SECCOMP_MODE_FILTER)return -EINVAL;
			return -seccomp_install(t,a2);
		case PR_GET_NO_NEW_PRIVS:
			if(a1||a2||a3||a4)return -EINVAL;
			return t->no_new_privs;
		case PR_AUX_SET_EXEC_ROLE:{
			uint8_t old_role=t->aux_role,old_pending=t->aux_role_pending;
			uint64_t old_grants=t->aux_service_grants,
				old_pending_grants=t->aux_role_pending_grants;
			r=set_exec_role(t,a1,a2,a3);
			if(!r&&(old_role!=t->aux_role||old_pending!=t->aux_role_pending||
				old_grants!=t->aux_service_grants||
				old_pending_grants!=t->aux_role_pending_grants)){
				r=mm_revoke_cred_mappings(t->mm);
				if(r){
					log_warn("credential mapping revoke failed after role change: %s",strerror(r));
					signal_send_process(t,SIGKILL,SI_KERNEL,0);
					return -r;
				}
				task_note_change(t);
			}
			return r;
		}
		case PR_AUX_SET_APP_IDENTITY:
			return set_app_identity(t,a1,a2,a3,a4);
		case PR_CAP_AMBIENT:{
			uint64_t bit;
			if(a3||a4)return -EINVAL;
			if(a1==PR_CAP_AMBIENT_CLEAR_ALL){
				if(a2)return -EINVAL;
				t->cap_ambient=0;
				return 0;
			}
			if(a1!=PR_CAP_AMBIENT_IS_SET&&a1!=PR_CAP_AMBIENT_RAISE&&
			   a1!=PR_CAP_AMBIENT_LOWER)return -EINVAL;
			if(a2>NS_CAP_LAST)return -EINVAL;
			bit=1ULL<<a2;
			if(a1==PR_CAP_AMBIENT_IS_SET)
				return (t->cap_ambient&bit)!=0;
			if(a1==PR_CAP_AMBIENT_RAISE){
				if (t->securebits & SECBIT_NO_CAP_AMBIENT_RAISE)
					return -EPERM;
				if(!(t->cap_permitted&bit)||!(t->cap_inheritable&bit))
					return -EPERM;
				t->cap_ambient|=bit;
			}else t->cap_ambient&=~bit;
			return 0;
		}
		default:return -EINVAL;
	}
}

struct user_rlimit64{
	uint64_t cur;
	uint64_t max;
};

// the native getrlimit and setrlimit form, RLIM_INFINITY being all ones of its width
struct user_rlimit{
	uintn_t cur;
	uintn_t max;
};

static uint64_t from_native(uintn_t v){
	return v==(uintn_t)-1?UINT64_MAX:(uint64_t)v;
}

static uintn_t to_native(uint64_t v){
	return v>(uint64_t)(uintn_t)-1?(uintn_t)-1:(uintn_t)v;
}

/*
 * Read or change a limit of target: raising the hard one takes root, and
 * the soft one goes no higher than the hard one. The descriptor table
 * bounds the descriptor limit.
 */
static int do_prlimit(task*target,unsigned resource,const struct user_rlimit64*in,struct user_rlimit64*out){
	task*cur=task_current();
	struct task_rlimit*l;
	list*lh;
	if(resource>=TASK_RLIMITS)return EINVAL;
	int error=security_task_prlimit(target,resource,in!=NULL);
	if(error)return error;
	l=&target->rlimits[resource];
	if(out)*out=(struct user_rlimit64){l->cur,l->max};
	if(!in)return 0;
	if(in->cur>in->max)return EINVAL;
	if (in->max > l->max && cur && !task_capable(cur, NS_CAP_SYS_RESOURCE))
		return EPERM;
	if(resource==TASK_RLIMIT_NOFILE&&in->max>RLIMIT_NOFILE_MAX)return EPERM;
	if((error=security_task_setrlimit(target,resource,in->cur,in->max)))return error;
	// a process's limit, kept in each of its threads, so every one of them takes it
	sched_lock_acquire();
	if((lh=list_first(sched_tasks)))do{
		container_val(t,lh,task,all);
		if(t->tgid==target->tgid)t->rlimits[resource]=(struct task_rlimit){in->cur,in->max};
	}while((lh=list_next(lh)));
	sched_lock_release();
	return 0;
}

/*
 * Whether cur may read or change target's limits, as Linux has it: root,
 * or one whose real ids are every one of target's, so a process made
 * more privileged by a set-user-ID program is not reached by who ran it.
 */
static bool may_prlimit(const task*cur,const task*target){
	if (task_capable(cur, NS_CAP_SYS_RESOURCE))
		return true;
	return cur->uid==target->uid&&cur->uid==target->euid&&cur->uid==target->suid&&
		cur->gid==target->gid&&cur->gid==target->egid&&cur->gid==target->sgid;
}

static intn_t sys_prlimit64(uintn_t pid,uintn_t resource,uintn_t new_limit,uintn_t old_limit,uintn_t a4,uintn_t a5){
	struct user_rlimit64 in,out;
	task*t=current_user(),*target;
	int r;
	(void)a4;(void)a5;
	if(!t)return -ESRCH;
	if(!pid)target=task_get(t);
	else if(!(target=task_find_vpid_get(pid)))return -ESRCH;
	if(target!=t&&target->tgid!=t->tgid&&!may_prlimit(t,target))r=EPERM;
	else if(new_limit&&mm_copy_from_user(t->mm,&in,new_limit,sizeof(in)))r=EFAULT;
	else r=do_prlimit(target,(unsigned)resource,new_limit?&in:NULL,&out);
	task_put(target);
	if(r)return -r;
	if(old_limit&&mm_copy_to_user(t->mm,old_limit,&out,sizeof(out)))return -EFAULT;
	return 0;
}

static intn_t sys_getrlimit(uintn_t resource,uintn_t limit,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	struct user_rlimit64 out;
	struct user_rlimit native;
	task*t=current_user();
	int r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!t)return -ESRCH;
	if((r=do_prlimit(t,(unsigned)resource,NULL,&out)))return -r;
	native=(struct user_rlimit){to_native(out.cur),to_native(out.max)};
	return mm_copy_to_user(t->mm,limit,&native,sizeof(native))?-EFAULT:0;
}

static intn_t sys_setrlimit(uintn_t resource,uintn_t limit,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	struct user_rlimit native;
	struct user_rlimit64 in;
	task*t=current_user();
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!t)return -ESRCH;
	if(mm_copy_from_user(t->mm,&native,limit,sizeof(native)))return -EFAULT;
	in=(struct user_rlimit64){from_native(native.cur),from_native(native.max)};
	return -do_prlimit(t,(unsigned)resource,&in,NULL);
}

REGISTER_SYSCALL(prctl,SYS_prctl,"prctl",sys_prctl);

#if defined(CONFIG_SELFTEST)
#include<kernel/tests/selftest.h>

static int role_control_selftest(void){
	const uintn_t address=0x2100000;
	const char missing[]="missing-role-unit";
	const char invalid[]="../logd";
	char overlong[80];
	task*subject=zalloc(sizeof(*subject));
	mm_struct*mm=mm_new();
	int result=EIO;
	if(!subject||!mm)goto out;
	subject->mm=mm;
	subject->aux_role=AUX_ROLE_MANAGER;
	if(mm_map_area(mm,address,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0))goto out;
	if(mm_copy_to_user(mm,address,missing,sizeof(missing)))goto out;
	if(set_exec_role(subject,AUX_ROLE_SERVICE,address,0)!=-EPERM)goto out;
	if(mm_copy_to_user(mm,address,invalid,sizeof(invalid)))goto out;
	if(set_exec_role(subject,AUX_ROLE_SERVICE,address,0)!=-EINVAL)goto out;
	memset(overlong,'a',sizeof(overlong));
	overlong[sizeof(overlong)-1]=0;
	if(mm_copy_to_user(mm,address,overlong,sizeof(overlong)))goto out;
	if(set_exec_role(subject,AUX_ROLE_SERVICE,address,0)!=-ENAMETOOLONG)goto out;
	subject->uid=subject->euid=subject->suid=1000;
	subject->aux_role_grant_admin=true;
	if(set_exec_role(subject,AUX_ROLE_ADMIN,0,0)!=-EPERM)goto out;
	if(set_exec_role(subject,AUX_ROLE_NONE,0,0)||subject->aux_role!=AUX_ROLE_NONE)goto out;
	result=0;
out:
	mm_unref(mm);
	free(subject);
	log_info("role control self test: %s",result?"FAIL":"PASS");
	return result;
}
REGISTER_DRIVER_SELFTEST(aux_role_control,"aux-role-control","trusted role request validation",role_control_selftest,SELFTEST_DEFAULT);
#endif
REGISTER_SYSCALL(prlimit64,SYS_prlimit64,"prlimit64",sys_prlimit64);
REGISTER_SYSCALL(getrlimit,SYS_getrlimit,"getrlimit",sys_getrlimit);
REGISTER_SYSCALL(setrlimit,SYS_setrlimit,"setrlimit",sys_setrlimit);
