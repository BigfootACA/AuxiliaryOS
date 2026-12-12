/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/mm/vma.h>
#include<kernel/ns/pid.h>
#include<kernel/ns/capable.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/task/signal.h>
#include<kernel/task/perm.h>
#include<kernel/task/tombstone.h>
#include<kernel/task/syscall.h>
#include<kernel/tests/selftest.h>

static int role_ptrace_selftest(void){
	task*caller=task_current(),*subject=zalloc(sizeof(*subject));
	char unit[64];
	uint8_t role=caller->aux_role;
	uint64_t effective=caller->cap_effective,permitted=caller->cap_permitted;
	unsigned int passed=0,failed=0;
	if(!subject)return ENOMEM;
	if(!(subject->mm=mm_new())){free(subject);return ENOMEM;}
	strlcpy(unit,caller->aux_role_unit,sizeof(unit));
	task_creds_copy(subject,caller);
	subject->tgid=caller->tgid+123;
	caller->cap_effective=caller->cap_permitted=NS_CAP_FULL;
	caller->aux_role=AUX_ROLE_NONE;
	task_aux_role_install(subject,AUX_ROLE_SERVICE,"ptrace-test",false);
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
	task_aux_role_install(subject,AUX_ROLE_NONE,NULL,false);
	VERIFY(task_ptrace_may_access(subject,TASK_PTRACE_FSCREDS),
		"role holders retain ordinary access to unlabelled tasks");
	caller->aux_role=AUX_ROLE_NONE;
	VERIFY(task_ptrace_may_access(subject,TASK_PTRACE_FSCREDS),
		"unlabelled tasks retain ordinary ptrace access rules");
	caller->cap_effective=caller->cap_permitted=0;
	subject->instance=caller->instance+1;
	subject->tgid=caller->tgid+1;
	subject->uid=subject->euid=subject->suid=caller->euid;
	subject->gid=subject->egid=subject->sgid=caller->egid;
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
	caller->aux_role=role;
	strlcpy(caller->aux_role_unit,unit,sizeof(caller->aux_role_unit));
	caller->cap_effective=effective;
	caller->cap_permitted=permitted;
	mm_unref(subject->mm);
	free(subject);
	log_info("role ptrace self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(role_ptrace,"role-ptrace","role ptrace labels and dumpability",role_ptrace_selftest,SELFTEST_DEFAULT);
