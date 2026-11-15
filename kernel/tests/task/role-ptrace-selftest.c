/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/mm/vma.h>
#include<kernel/ns/capable.h>
#include<kernel/security/security.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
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
	VERIFY(!task_ptrace_may_access(subject,TASK_PTRACE_FSCREDS),
		"CAP_SYS_PTRACE cannot bypass a service role for file access");
	VERIFY(!task_ptrace_may_access(subject,TASK_PTRACE_REALCREDS),
		"CAP_SYS_PTRACE cannot bypass a service role for process access");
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
#undef VERIFY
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
