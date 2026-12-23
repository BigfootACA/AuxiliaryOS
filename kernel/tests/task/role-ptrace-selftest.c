/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/mm/vma.h>
#include<kernel/ns/pid.h>
#include<kernel/ns/capable.h>
#include<kernel/security/security.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/task/signal.h>
#include<kernel/task/perm.h>
#include<kernel/task/tombstone.h>
#include<kernel/task/syscall.h>
#include<kernel/tests/selftest.h>
#include"../ipc/role-creds.h"

static int role_ptrace_selftest(void){
	task*caller=task_current(),*subject=zalloc(sizeof(*subject));
	char unit[64],app_unit[64];
	uint8_t role=caller->aux_role,app_role=caller->aux_app_role;
	uint64_t app=caller->aux_app,app_set;
	uint64_t effective=caller->cap_effective,permitted=caller->cap_permitted;
	unsigned int passed=0,failed=0;
	if(!subject)return ENOMEM;
	if(!(subject->mm=mm_new())){free(subject);return ENOMEM;}
	strlcpy(unit,caller->aux_role_unit,sizeof(unit));
	strlcpy(app_unit,caller->aux_app_unit,sizeof(app_unit));
	int error=task_creds_copy(subject,caller);
	if(error){mm_unref(subject->mm);free(subject);return error;}
	subject->tgid=caller->tgid+123;
	caller->cap_effective=caller->cap_permitted=NS_CAP_FULL;
	caller->aux_role=AUX_ROLE_NONE;
	task_aux_role_install(subject,AUX_ROLE_SERVICE,"ptrace-test",0);
#define VERIFY(expr,text) do{ \
	if(expr)passed++; \
	else{failed++;log_error("FAIL: %s",text);} \
}while(0)
	VERIFY(subject->mm->nondumpable,"role installation makes the image nondumpable");
	{
		mm_struct*saved_mm=caller->mm;
		perm_cred looked={0};
		task_ptrace_creds identity={0};
		caller->mm=subject->mm;
		VERIFY(perm_cred_lookup(caller->pid,caller->start_ns,&looked,&identity)&&
			identity.valid&&identity.mm_id==subject->mm->id,
			"ptrace lookup publishes the memory-space identity");
		caller->mm=saved_mm;
	}
	VERIFY(!task_ptrace_may_access(subject,TASK_PTRACE_FSCREDS),
		"CAP_SYS_PTRACE cannot bypass a service role for file access");
	VERIFY(!task_ptrace_may_access(subject,TASK_PTRACE_REALCREDS),
		"CAP_SYS_PTRACE cannot bypass a service role for process access");
	{
		task_ptrace_creds bounded;
		mm_struct*held=NULL;
		task_ptrace_creds_current(&bounded);
		bounded.effective=bounded.permitted=NS_CAP_FULL;
		bounded.role=AUX_ROLE_NONE;
		bounded.unit[0]=0;
		bounded.invalid=PERM_CRED_UID_INVALID|PERM_CRED_GID_INVALID|
			PERM_CRED_RUID_INVALID|PERM_CRED_RGID_INVALID;
		VERIFY(task_ptrace_mm_get_as(subject,TASK_PTRACE_REALCREDS,&bounded,&held)==EACCES,
			"invalid bounded ids cannot bypass a target role");
		if(held)mm_unref(held);
		bounded.invalid=PERM_CRED_UID_INVALID|PERM_CRED_GID_INVALID;
		VERIFY(task_ptrace_mm_get_as(subject,TASK_PTRACE_FSCREDS,&bounded,&held)==EACCES,
			"invalid effective ids cannot bypass a target role");
		if(held)mm_unref(held);
	}
	caller->aux_role=AUX_ROLE_SERVICE;
	strlcpy(caller->aux_role_unit,"different-unit",sizeof(caller->aux_role_unit));
	VERIFY(!task_ptrace_may_access(subject,TASK_PTRACE_FSCREDS),
		"service units retain distinct ptrace labels");
	strlcpy(caller->aux_role_unit,"ptrace-test",sizeof(caller->aux_role_unit));
	VERIFY(task_ptrace_may_access(subject,TASK_PTRACE_FSCREDS),
		"a matching role still follows ordinary ptrace capability checks");
	mm_struct*old_mm=caller->mm;
	caller->mm=subject->mm;
	VERIFY(syscall_dispatch(SYS_prctl,4,1,0,0,0,0)==-EPERM,
		"a role holder cannot make its image dumpable");
	caller->mm=old_mm;
	task_aux_role_install(subject,AUX_ROLE_NONE,NULL,0);
	VERIFY(task_ptrace_may_access(subject,TASK_PTRACE_FSCREDS),
		"role holders retain ordinary access to unlabelled tasks");
	caller->aux_role=AUX_ROLE_NONE;
	VERIFY(task_ptrace_may_access(subject,TASK_PTRACE_FSCREDS),
		"unlabelled tasks retain ordinary ptrace access rules");
	subject->aux_app=app+1;
	caller->aux_app=0;
	VERIFY(!task_ptrace_may_access(subject,TASK_PTRACE_FSCREDS),
		"CAP_SYS_PTRACE cannot bypass an application identity for file access");
	VERIFY(!task_ptrace_may_access(subject,TASK_PTRACE_REALCREDS),
		"CAP_SYS_PTRACE cannot bypass an application identity for process access");
	caller->aux_app=app+2;
	VERIFY(!task_ptrace_may_access(subject,TASK_PTRACE_FSCREDS),
		"application identities stay distinct");
	caller->aux_app=app+1;
	VERIFY(task_ptrace_may_access(subject,TASK_PTRACE_FSCREDS)&&
		task_ptrace_may_access(subject,TASK_PTRACE_REALCREDS),
		"a task of the same application follows ordinary ptrace capability checks");
	caller->aux_app=0;
	subject->aux_app_role=AUX_ROLE_SERVICE;
	strlcpy(subject->aux_app_unit,"launcher-unit",sizeof(subject->aux_app_unit));
	caller->aux_role=AUX_ROLE_NONE;
	VERIFY(!task_ptrace_may_access(subject,TASK_PTRACE_FSCREDS),
		"a task without a role does not launch an application");
	caller->aux_role=AUX_ROLE_MANAGER;
	VERIFY(!task_ptrace_may_access(subject,TASK_PTRACE_FSCREDS),
		"a manager does not launch an application a service launched");
	caller->aux_role=AUX_ROLE_SERVICE;
	strlcpy(caller->aux_role_unit,"different-unit",sizeof(caller->aux_role_unit));
	VERIFY(!task_ptrace_may_access(subject,TASK_PTRACE_FSCREDS),
		"another service does not launch the application");
	strlcpy(caller->aux_role_unit,"launcher-unit",sizeof(caller->aux_role_unit));
	VERIFY(task_ptrace_may_access(subject,TASK_PTRACE_FSCREDS)&&
		task_ptrace_may_access(subject,TASK_PTRACE_REALCREDS),
		"the service that launched an application follows ordinary ptrace capability checks");
	subject->aux_app_role=AUX_ROLE_MANAGER;
	subject->aux_app_unit[0]=0;
	caller->aux_role=AUX_ROLE_MANAGER;
	VERIFY(task_ptrace_may_access(subject,TASK_PTRACE_FSCREDS),
		"the manager that launched an application follows ordinary ptrace capability checks");
	caller->aux_role=AUX_ROLE_NONE;
	VERIFY(!task_ptrace_may_access(subject,TASK_PTRACE_FSCREDS),
		"a task without a role is no manager launching the application");
	subject->aux_app=0;
	caller->aux_app=app+2;
	VERIFY(task_ptrace_may_access(subject,TASK_PTRACE_FSCREDS),
		"an application keeps ordinary access to tasks without an identity");
	subject->aux_app=app+1;
	subject->aux_app_role=AUX_ROLE_SERVICE;
	strlcpy(subject->aux_app_unit,"launcher-unit",sizeof(subject->aux_app_unit));
	caller->aux_app=0;
	VERIFY(signal_check_permission(caller,subject,SIGKILL)==EPERM,
		"a root task without an application identity cannot signal an application");
	caller->aux_app=app+2;
	VERIFY(signal_check_permission(caller,subject,SIGKILL)==EPERM,
		"another application cannot signal an application");
	caller->aux_app=app+1;
	VERIFY(signal_check_permission(caller,subject,SIGKILL)==0,
		"a task of the same application may signal it");
	caller->aux_app=0;
	caller->aux_role=AUX_ROLE_SERVICE;
	strlcpy(caller->aux_role_unit,"launcher-unit",sizeof(caller->aux_role_unit));
	VERIFY(signal_check_permission(caller,subject,SIGKILL)==0,
		"the service that launched an application may signal it");
	strlcpy(caller->aux_role_unit,"different-unit",sizeof(caller->aux_role_unit));
	VERIFY(signal_check_permission(caller,subject,SIGKILL)==EPERM,
		"another service cannot signal the application");
	caller->aux_role=AUX_ROLE_ADMIN;
	VERIFY(signal_check_permission(caller,subject,SIGKILL)==EPERM,
		"an admin role cannot signal an application");
	caller->aux_role=AUX_ROLE_MANAGER;
	VERIFY(signal_check_permission(caller,subject,SIGKILL)==0,
		"the manager may signal an application whoever launched it");
	caller->aux_role=AUX_ROLE_NONE;
	subject->aux_app=0;
	caller->aux_app=app+2;
	VERIFY(signal_check_permission(caller,subject,SIGKILL)==0,
		"an application may signal a task without an identity");
	VERIFY(task_app_reaches_current(subject),
		"an application's user id counts towards a task without an identity");
	subject->aux_app=app+1;
	VERIFY(!task_app_reaches_current(subject),
		"an application's user id does not count towards another application");
	caller->aux_app=0;
	VERIFY(!task_app_reaches_current(subject),
		"a user id without an identity does not count towards an application");
	caller->aux_role=AUX_ROLE_SERVICE;
	strlcpy(caller->aux_role_unit,"launcher-unit",sizeof(caller->aux_role_unit));
	VERIFY(task_app_reaches_current(subject),
		"the user id of the service that launched an application counts towards it");
	caller->aux_role=AUX_ROLE_NONE;
	caller->aux_app=app+1;
	VERIFY(task_app_reaches_current(subject),
		"an application's user id counts towards its own tasks");
	subject->aux_app=0;
	old_mm=caller->mm;
	caller->mm=subject->mm;
	caller->aux_app=0;
	caller->aux_role=AUX_ROLE_NONE;
	VERIFY(syscall_dispatch(SYS_prctl,0x415802,0,0,0,0,0)==-EPERM&&!caller->aux_app,
		"a task without a role cannot give itself an application identity even with every capability");
	caller->aux_role=AUX_ROLE_ADMIN;
	VERIFY(syscall_dispatch(SYS_prctl,0x415802,0,0,0,0,0)==-EPERM&&!caller->aux_app,
		"an admin role is no launcher of applications");
	caller->aux_role=AUX_ROLE_MANAGER;
	caller->cap_effective=0;
	VERIFY(syscall_dispatch(SYS_prctl,0x415802,0,0,0,0,0)==-EPERM&&!caller->aux_app,
		"the launcher needs CAP_SETUID to give an application identity");
	caller->cap_effective=NS_CAP_FULL;
	caller->aux_role=AUX_ROLE_SERVICE;
	strlcpy(caller->aux_role_unit,"launcher-unit",sizeof(caller->aux_role_unit));
	VERIFY(syscall_dispatch(SYS_prctl,0x415802,1,0,0,0,0)==-EINVAL&&!caller->aux_app,
		"an application identity is never chosen by the caller");
	VERIFY(syscall_dispatch(SYS_prctl,0x415802,0,0,0,0,0)==0&&caller->aux_app&&
		caller->aux_app_role==AUX_ROLE_SERVICE&&!strcmp(caller->aux_app_unit,"launcher-unit"),
		"a service gives itself an application identity that records the launcher");
	app_set=caller->aux_app;
	VERIFY(syscall_dispatch(SYS_prctl,0x415802,0,0,0,0,0)==-EPERM&&caller->aux_app==app_set,
		"an application identity cannot be replaced");
	VERIFY(syscall_dispatch(SYS_prctl,0x415802,app_set+1,0,0,0,0)==-EPERM&&caller->aux_app==app_set,
		"an application identity cannot be changed to another");
	VERIFY(syscall_dispatch(SYS_prctl,0x415802,0,0,0,0,0)==-EPERM&&
		syscall_dispatch(SYS_prctl,0x415801,AUX_ROLE_NONE,0,0,0,0)==0&&caller->aux_app==app_set&&
		syscall_dispatch(SYS_prctl,0x415802,0,0,0,0,0)==-EPERM,
		"dropping the role neither clears nor re-opens the application identity");
	caller->mm=old_mm;
	caller->aux_app=0;
	caller->aux_app_role=AUX_ROLE_NONE;
	caller->aux_app_unit[0]=0;
	caller->aux_role=AUX_ROLE_NONE;
	caller->cap_effective=caller->cap_permitted=0;
	subject->instance=caller->instance+1;
	subject->tgid=caller->tgid+1;
	subject->uid=subject->euid=subject->suid=caller->euid;
	subject->gid=subject->egid=subject->sgid=caller->egid;
	subject->aux_app=0;
	subject->aux_app_role=AUX_ROLE_NONE;
	subject->aux_app_unit[0]=0;
	subject->aux_role=AUX_ROLE_SERVICE;
	VERIFY(tombstone_trace(subject)==EACCES,
		"a service-role target rejects an ANR trace");
	subject->aux_role=AUX_ROLE_NONE;
	subject->cap_permitted=1ULL<<31;
	VERIFY(tombstone_trace(subject)==EACCES,
		"an extra target capability rejects an ANR trace");
	subject->cap_permitted=0;
	subject->mm->nondumpable=true;
	VERIFY(tombstone_trace(subject)==EACCES,
		"a nondumpable target rejects an ANR trace");
	VERIFY(!task_find_vpid_get(999999),
		"a PID outside the active namespace is not visible");
	{
		uid_t uid=caller->uid,euid=caller->euid;
		task_aux_role_install(subject,AUX_ROLE_SERVICE,"ptrace-test",0);
		subject->uid=subject->euid=subject->suid=1000;
		subject->gid=subject->egid=subject->sgid=1000;
		caller->uid=caller->euid=0;
		caller->cap_effective=caller->cap_permitted=NS_CAP_FULL;
		caller->aux_role=AUX_ROLE_ADMIN;
		VERIFY(task_ptrace_may_access(subject,TASK_PTRACE_REALCREDS),
			"admin root with CAP_SYS_PTRACE reaches another uid's service");
		caller->cap_effective=NS_CAP_FULL&~(1ULL<<NS_CAP_SYS_PTRACE);
		VERIFY(!task_ptrace_may_access(subject,TASK_PTRACE_REALCREDS),
			"admin without CAP_SYS_PTRACE is refused");
		caller->cap_effective=NS_CAP_FULL;
		caller->aux_role=AUX_ROLE_NONE;
		caller->uid=caller->euid=2000;
		caller->cap_effective=0;
		VERIFY(!task_ptrace_may_access(subject,TASK_PTRACE_REALCREDS),
			"an ordinary shell is refused");
		caller->cap_effective=NS_CAP_FULL;
		caller->uid=caller->euid=0;
		caller->aux_role=AUX_ROLE_SERVICE;
		strlcpy(caller->aux_role_unit,"different-unit",sizeof(caller->aux_role_unit));
		VERIFY(!task_ptrace_may_access(subject,TASK_PTRACE_REALCREDS),
			"another service is refused despite root and capabilities");
		caller->uid=uid;caller->euid=euid;
	}
#undef VERIFY
	caller->aux_app=app;
	caller->aux_app_role=app_role;
	strlcpy(caller->aux_app_unit,app_unit,sizeof(caller->aux_app_unit));
	caller->aux_role=role;
	strlcpy(caller->aux_role_unit,unit,sizeof(caller->aux_role_unit));
	caller->cap_effective=effective;
	caller->cap_permitted=permitted;
	mm_unref(subject->mm);
	struct security_cred cred=security_cred_read(subject);
	security_cred_abort(&cred);
	free(subject);
	log_info("role ptrace self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(role_ptrace,"role-ptrace","role ptrace labels and dumpability",role_ptrace_selftest,SELFTEST_DEFAULT);
