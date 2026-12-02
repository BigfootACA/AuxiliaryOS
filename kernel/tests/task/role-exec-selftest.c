/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/task/handoff.h>
#include<kernel/task/exec.h>
#include<kernel/tests/selftest.h>

static bool role_exec_probe(uint8_t role,const char*operation,const char*output,const char*expected){
	char*argv[]={"role-probe",(char*)operation,"/proc/self/status",(char*)output,NULL};
	char*envp[]={"PATH=/bin",NULL};
	task*child=user_task_create_args("role-exec","/bin/role-probe",argv,envp);
	if(!child)return false;
	if(role==AUX_ROLE_ACCESSIBILITY){
		task_aux_role_install(child,AUX_ROLE_SERVICE,"role-probe",false);
		child->aux_role_pending=AUX_ROLE_SERVICE;
		child->aux_role_instance=task_instance(child);
		child->aux_role_grant_accessibility=true;
	}else child->aux_role_pending=role;
	task*pin=task_get(child);
	int code=-1,r=task_start(child);
	if(r){user_task_discard(child);task_put(pin);return false;}
	r=task_join_handoff(child,&code);
	task_put(pin);
	if(r||code){log_error("role exec fixture: join=%d exit=%d",r,code);return false;}
	if(!expected)return true;
	file*fo=NULL;
	char text[256]={0};
	size_t length=0;
	if((r=file_open(NULL,&fo,output,FILE_READ))){log_error("role exec fixture: open=%d",r);return false;}
	r=file_read(fo,text,sizeof(text)-1,&length);
	file_unref(fo);
	if(!r)log_debug("role exec report: %s",text);
	return !r&&strstr(text,expected)!=NULL;
}

static int role_exec_selftest(void){
	unsigned int passed=0,failed=0;
#define CHECK(expr,text) do{if(expr)passed++;else{failed++;log_error("FAIL: %s",text);}}while(0)
	CHECK(role_exec_probe(AUX_ROLE_ADMIN,"--exec","/tmp/role-admin-exec","AuxRole:\tnone"),
		"an admin grant ends at an implicit exec");
	CHECK(role_exec_probe(AUX_ROLE_MANAGER,"--exec","/tmp/role-manager-exec","AuxRole:\tmanager"),
		"a manager can reexecute its immutable image");
	CHECK(role_exec_probe(AUX_ROLE_MANAGER,"--exec","/tmp/role-manager-secure","AT_SECURE:\t1"),
		"manager reexecution retains secure loader semantics");
	CHECK(role_exec_probe(AUX_ROLE_MANAGER,"--exec-other","/tmp/role-manager-other",NULL),
		"another immutable executable does not retain the manager role");
	CHECK(role_exec_probe(AUX_ROLE_MANAGER,"--fork-exec","/tmp/role-manager-fork","AuxRole:\tmanager"),
		"fork preserves the manager image identity for reexecution");
	CHECK(role_exec_probe(AUX_ROLE_ACCESSIBILITY,"--accessibility","/tmp/role-accessibility-exec","AuxRole:\taccessibility"),
		"accessibility role survives reexec of the same immutable image");
	CHECK(role_exec_probe(AUX_ROLE_ACCESSIBILITY,"--accessibility-other","/tmp/role-accessibility-other","AuxRole:\tnone"),
		"accessibility role is cleared before another immutable image");
#undef CHECK
	log_info("role exec self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(role_exec,"role-exec","role transitions across image replacement",role_exec_selftest,SELFTEST_DEFAULT);
