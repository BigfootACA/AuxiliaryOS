/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ns/capable.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/task/handoff.h>
#include<kernel/task/exec.h>
#include<kernel/tests/selftest.h>
#include<kernel/security/commoncap.h>
#include"../../drivers/usb/gadget/adb/adb.h"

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

static bool role_exec_manager_probe(
	const char*operation,const char*output,const char*expected,bool nonroot
){
	char*argv[]={"role-probe",(char*)operation,"/proc/self/status",(char*)output,NULL};
	char*envp[]={"PATH=/bin",NULL};
	task*child=user_task_create_args("role-exec-manager","/bin/role-probe",argv,envp);
	if(!child)return false;
	if(nonroot){
		struct security_cred old=security_cred_read(child),cred=old;
		if(security_cred_duplicate(&cred,&old)){
			user_task_discard(child);
			return false;
		}
		cred.uid=cred.euid=cred.suid=1000;
		cred.gid=cred.egid=cred.sgid=1000;
		security_cred_commit(child,&cred);
	}
	file*fixture=NULL;
	if(file_open_mode(NULL,&fixture,output,
		FILE_READ|FILE_WRITE|FILE_CREATE|FILE_EXCL,0666)){
		user_task_discard(child);
		return false;
	}
	file_unref(fixture);
	child->aux_role_pending=AUX_ROLE_MANAGER;
	task*pin=task_get(child);
	int code=-1,r=task_start(child);
	if(r){user_task_discard(child);task_put(pin);return false;}
	r=task_join_handoff(child,&code);
	file*fo=NULL;
	char text[256]={0};
	size_t length=0;
	int read_r=file_open(NULL,&fo,output,FILE_READ);
	if(!read_r){
		while(length<sizeof(text)-1){
			size_t count=0;
			read_r=file_read(fo,text+length,sizeof(text)-1-length,&count);
			if(read_r||!count)break;
			length+=count;
		}
		file_unref(fo);
	}
	task_put(pin);
	if(r||code||read_r){
		log_error("role manager fixture: join=%d exit=%d read=%d text=%s",
			r,code,read_r,text);
		return false;
	}
	if(expected&&strstr(text,expected)==NULL){
		log_error("role manager fixture: expected %s in %s",expected,text);
		return false;
	}
	return true;
}

static bool adb_exec_probe(bool root,const char*operation,const char*output,const char*expected){
	char*argv[]={"role-probe",(char*)operation,"/proc/self/status",(char*)output,NULL};
	char*envp[]={"PATH=/bin",NULL};
	task*child=user_task_create_args(
		root?"adb-root":"adb-shell","/bin/role-probe",argv,envp
	);
	if(!child)return false;
	int r;
	if(root)r=adb_shell_apply_role(child,true);
	else if(!(r=adb_set_shell_identity(child)))r=adb_shell_apply_role(child,false);
	if(r){user_task_discard(child);return false;}
	task*pin=task_get(child);
	int code=-1;
	r=task_start(child);
	if(r){user_task_discard(child);task_put(pin);return false;}
	r=task_join_handoff(child,&code);
	task_put(pin);
	if(r||code){log_error("adb role exec fixture: join=%d exit=%d",r,code);return false;}
	if(!expected)return true;
	file*fo=NULL;
	char text[512]={0};
	size_t length=0;
	if((r=file_open(NULL,&fo,output,FILE_READ))){log_error("adb role exec fixture: open=%d",r);return false;}
	r=file_read(fo,text,sizeof(text)-1,&length);
	file_unref(fo);
	if(!r)log_debug("adb role exec report: %s",text);
	return !r&&strstr(text,expected)!=NULL;
}

static bool role_exec_pending_gid_probe(void){
	char*argv[]={"role-probe","--exit",NULL};
	char*envp[]={"PATH=/bin",NULL};
	task*child=user_task_create_args(
		"role-exec-pending-gid","/kifs/bin/role-probe",argv,envp
	);
	if(!child)return false;
	struct security_cred old=security_cred_read(child),cred=old;
	if(security_cred_duplicate(&cred,&old)){
		user_task_discard(child);
		return false;
	}
	cred.gid=1234;
	cred.egid=0;
	cred.sgid=1234;
	security_cred_commit(child,&cred);
	task_aux_role_install(child,AUX_ROLE_SERVICE,"role-probe",false);
	child->aux_role_pending=AUX_ROLE_SERVICE;
	task*pin=task_get(child);
	int code=-1,r=task_start(child);
	if(r){user_task_discard(child);task_put(pin);return false;}
	r=task_join_handoff(child,&code);
	if(r){
		log_error("pending GID role fixture: join=%d exit=%d",r,code);
		task_put(pin);
		return false;
	}
	if(code)log_debug("pending GID role fixture: probe exited %d after exec",code);
	struct security_cred result=security_cred_read(pin);
	sched_lock_acquire();
	uint8_t role=pin->aux_role,pending=pin->aux_role_pending;
	sched_lock_release();
	bool valid=result.gid==1234&&result.egid==0&&result.sgid==0&&
		role==AUX_ROLE_NONE&&pending==AUX_ROLE_NONE;
	if(!valid)log_error("pending GID role fixture: gid=%u egid=%u sgid=%u role=%u pending=%u",
		result.gid,result.egid,result.sgid,role,pending);
	task_put(pin);
	return valid;
}

/* What the shell's first image runs as, the report of the probe: role, ids, groups and capabilities. */
static void shell_status(char*out,size_t size,bool root){
	unsigned long long caps=root?(unsigned long long)NS_CAP_FULL:0;
	snprintf(out,size,"AuxRole:\t%s\nUid:\t%u\t%u\t%u\t%u\nGid:\t%u\t%u\t%u\t%u\nGroups:\t \n"
		"CapPrm:\t%016llx\nCapEff:\t%016llx\nCapBnd:\t%016llx\nNoNewPrivs:\t%d\n",root?"admin":"none",
		root?0U:ADB_SHELL_UID,root?0U:ADB_SHELL_UID,root?0U:ADB_SHELL_UID,root?0U:ADB_SHELL_UID,
		root?0U:ADB_SHELL_GID,root?0U:ADB_SHELL_GID,root?0U:ADB_SHELL_GID,root?0U:ADB_SHELL_GID,
		caps,caps,caps,root?0:1);
}

static int role_exec_selftest(void){
	unsigned int passed=0,failed=0;
	char root_status[256],shell_text[256];
	shell_status(root_status,sizeof(root_status),true);
	shell_status(shell_text,sizeof(shell_text),false);
#define CHECK(expr,text) do{if(expr)passed++;else{failed++;log_error("FAIL: %s",text);}}while(0)
	CHECK(role_exec_probe(AUX_ROLE_ADMIN,"--exec","/tmp/role-admin-exec","AuxRole:\tadmin"),
		"a root admin shell stays admin through an implicit exec");
	CHECK(adb_exec_probe(true,"--exec","/tmp/role-adb-root",root_status),
		"the adb root shell is admin with the root ids and every capability after exec");
	CHECK(adb_exec_probe(true,"--secure","/tmp/role-adb-root-secure","AT_SECURE:\t1"),
		"the adb root shell's pending admin makes its first exec secure");
	CHECK(adb_exec_probe(false,"--exec","/tmp/role-adb-shell",shell_text),
		"the ordinary adb shell is uid and gid 2000 with no role, group or capability after exec");
	CHECK(adb_exec_probe(false,"--secure","/tmp/role-adb-shell-secure","AT_SECURE:\t0"),
		"the ordinary adb shell's first exec is not secure");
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
	CHECK(role_exec_manager_probe("--service-accessibility","/tmp/role-service-accessibility",
		"AuxRole:\taccessibility",true),
		"a non-root service keeps its manager-granted accessibility role across exec");
	CHECK(role_exec_manager_probe("--service-no-accessibility","/tmp/role-service-no-accessibility",
		NULL,true),"a non-root service without the accessibility grant gets EPERM");
	CHECK(role_exec_manager_probe("--service-admin","/tmp/role-service-admin",NULL,true),
		"a non-root service cannot acquire the admin role");
	CHECK(role_exec_manager_probe("--service-accessibility-uid-drop",
		"/tmp/role-service-accessibility-uid-drop",NULL,false),
		"changing uid after service exec clears the accessibility grant");
	CHECK(role_exec_pending_gid_probe(),
		"exec clears a service role when the real GID differs from its authorized identity");
#undef CHECK
	log_info("role exec self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(role_exec,"role-exec","role transitions across image replacement",role_exec_selftest,SELFTEST_DEFAULT);
