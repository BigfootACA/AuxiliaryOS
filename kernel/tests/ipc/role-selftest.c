#include"../../ipc/ipcbus/ipcbus-private.h"
#include"role-creds.h"
#include<kernel/core/boot.h>
#include"../../drivers/usb/gadget/adb/adb.h"
#include<kernel/task/exec.h>
#include<kernel/tests/selftest.h>

static int sender_role_selftest(void){
	task*caller=task_current();
	uint8_t original=caller->aux_role;
	ipcbus_kcall call={0};
	caller->aux_role=AUX_ROLE_MANAGER;
	ipcbus_sender_current(&call.who,NULL);
	caller->aux_role=AUX_ROLE_NONE;
	bool manager=ipcbus_kcall_role(&call)==AUX_ROLE_MANAGER;
	ipcbus_sender_current(&call.who,NULL);
	bool ordinary=ipcbus_kcall_role(&call)==AUX_ROLE_NONE;
	caller->aux_role=original;
	log_info("sender role snapshot self test: %s",manager&&ordinary?"PASS":"FAIL");
	return manager&&ordinary?0:EIO;
}
#define ROLE_TEST_PATH "/kernel/role-test"

static int role_test_method(ipcbus_kcall*call,void*priv){
	(void)call;(void)priv;
	return 0;
}

/* A service-restricted method looked up by the current task, as a call would. */
static bool method_allows_current(void){
	ipcbus_method*method=NULL;
	perm_cred cred;
	perm_cred_current(&cred);
	int r=ipcbus_call_lookup(ROLE_TEST_PATH,"Owned",&cred,&method);
	if(method)ipcbus_method_put(method);
	return !r;
}

static int call_core_ready(int*status){
	ipcbus_method*method=NULL;
	ipcbus_kcall call={0};
	int r=ipcbus_call_lookup("/kernel/boot","CoreReady",NULL,&method);
	if(r)return r;
	ipcbus_sender_current(&call.who,NULL);
	call.who.pid=call.who.pid?:1;
	int32_t value=0;
	r=ipcbus_kmethod_invoke(method,&call,&value);
	ipcbus_method_put(method);
	*status=value;
	return r;
}

/* One pass over the method gates, whatever state core ready was left in. */
static bool method_role_pass(void){
	static const bool allowed[ROLE_CREDS_KINDS]={true,false,false,false,false,false,false};
	static const char*const names[ROLE_CREDS_KINDS]={"admin root","none root",
		"admin with real uid","admin with effective uid","ordinary shell",
		"other service","admin without CAP_SYS_ADMIN"};
	ipcbus_kmethod*owned=NULL;
	role_creds_saved saved;
	bool ok=true;
	int status;
	kernel_core_ready_test_set(false);
#define VERIFY(expr,text) do{if(!(expr)){ok=false;log_error("FAIL: %s",text);}}while(0)
	if(ipcbus_kmethod_create_service(ROLE_TEST_PATH,"Owned","owner-service",
		role_test_method,NULL,&owned)){log_error("FAIL: create the restricted method");return false;}
	for(unsigned kind=0;kind<ROLE_CREDS_KINDS;kind++){
		role_creds_enter_kind(&saved,kind,NS_CAP_SYS_ADMIN);
		if(method_allows_current()!=allowed[kind])
			{ok=false;log_error("FAIL: service-restricted method for %s",names[kind]);}
		role_creds_leave(&saved);
	}
	role_creds_enter(&saved,AUX_ROLE_SERVICE,"owner-service",0,0,0);
	VERIFY(method_allows_current(),"the owning service keeps its method");
	role_creds_leave(&saved);
	ipcbus_kmethod_destroy(owned);
	/* CoreReady: not ready yet, admin may only repeat, only init may report. */
	for(unsigned kind=0;kind<ROLE_CREDS_KINDS;kind++){
		role_creds_enter_kind(&saved,kind,NS_CAP_SYS_ADMIN);
		VERIFY(!call_core_ready(&status),"CoreReady is called");
		if(allowed[kind])VERIFY(status==-EBUSY,"admin root cannot declare core ready early");
		else VERIFY(status==-EPERM,names[kind]);
		role_creds_leave(&saved);
	}
	role_creds_enter(&saved,AUX_ROLE_MANAGER,NULL,0,0,NS_CAP_FULL);
	VERIFY(!call_core_ready(&status)&&!status,"init reports core ready");
	VERIFY(!call_core_ready(&status)&&!status,"init may report core ready again");
	role_creds_leave(&saved);
	role_creds_enter_kind(&saved,ROLE_CREDS_ADMIN_ROOT,NS_CAP_SYS_ADMIN);
	VERIFY(!call_core_ready(&status)&&!status,"admin root repeats a report once ready");
	role_creds_leave(&saved);
#undef VERIFY
	return ok;
}

static int method_role_selftest(void){
	bool was_ready=kernel_core_ready_test_set(false);
	bool ok=method_role_pass();
	/* again with core ready, as another test or a boot stage may leave it: no outcome may depend on that */
	kernel_core_ready_test_set(true);
	ok=method_role_pass()&&ok;
	kernel_core_ready_test_set(was_ready);
	log_info("method role self test: %s",ok?"PASS":"FAIL");
	return ok?0:EIO;
}

static int adb_shell_role_selftest(void){
	char*argv[]={"adb-shell","/proc/self/status","/tmp/adb-shell-role",NULL};
	char*envp[]={"PATH=/bin",NULL};
	bool ok=true;
	task*root=user_task_create_args("adb-shell","/bin/role-probe",argv,envp);
	task*shell=user_task_create_args("adb-shell","/bin/role-probe",argv,envp);
#define VERIFY(expr,text) do{if(!(expr)){ok=false;log_error("FAIL: %s",text);}}while(0)
	if(!root||!shell){
		if(root)user_task_discard(root);
		if(shell)user_task_discard(shell);
		log_error("FAIL: create the adb shell tasks");
		return EIO;
	}
	VERIFY(!adb_shell_apply_role(root,true)&&root->aux_role==AUX_ROLE_ADMIN,
		"the adb root shell is admin");
	VERIFY(task_is_full_admin(root,NS_CAP_SYS_ADMIN)&&!root->suid&&!root->gid&&!root->egid&&!root->sgid,
		"the adb root shell is full root: uid and gid 0, every capability, admin");
	VERIFY(!adb_set_shell_identity(shell)&&!adb_shell_apply_role(shell,false)&&
		shell->aux_role==AUX_ROLE_NONE&&shell->aux_role_pending==AUX_ROLE_NONE,
		"the ordinary adb shell (uid 2000) keeps no role");
	VERIFY(shell->uid==ADB_SHELL_UID&&shell->euid==ADB_SHELL_UID&&shell->suid==ADB_SHELL_UID&&
		shell->gid==ADB_SHELL_GID&&shell->egid==ADB_SHELL_GID&&shell->sgid==ADB_SHELL_GID&&!shell->ngroups,
		"the ordinary adb shell has the user and group ids 2000 and no supplementary group");
	VERIFY(!shell->cap_permitted&&!shell->cap_effective&&!shell->cap_inheritable&&!shell->cap_bounding&&
		!shell->cap_ambient&&shell->no_new_privs,"the ordinary adb shell has no capability and no new privilege");
	VERIFY(!task_is_full_admin(shell,NS_CAP_SYS_ADMIN),"the ordinary adb shell is no full admin");
	VERIFY(adb_shell_apply_role(shell,true)==EPERM&&shell->aux_role==AUX_ROLE_NONE,
		"a shell with the shell identity cannot be made admin");
	user_task_discard(root);
	user_task_discard(shell);
#undef VERIFY
	log_info("adb shell role self test: %s",ok?"PASS":"FAIL");
	return ok?0:EIO;
}
REGISTER_DRIVER_SELFTEST(adb_shell_role,"adb-shell-role","adb root shell is admin, adb shell is not",adb_shell_role_selftest,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(method_role,"method-role","admin override of role-restricted methods",method_role_selftest,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(sender_role,"sender-role","send-time role snapshots",sender_role_selftest,SELFTEST_DEFAULT);

/* The unit a message carries is the service's: no other role is stamped with one. */
static int sender_unit_selftest(void){
	task*caller=task_current();
	uint8_t original=caller->aux_role;
	char unit[sizeof(caller->aux_role_unit)];
	ipcbus_sender who;
	bool service,others=true;
	strlcpy(unit,caller->aux_role_unit,sizeof(unit));
	strlcpy(caller->aux_role_unit,"unit-probe",sizeof(caller->aux_role_unit));
	caller->aux_role=AUX_ROLE_SERVICE;
	ipcbus_sender_current(&who,NULL);
	service=!strcmp(who.role_unit,"unit-probe");
	for(uint8_t role=AUX_ROLE_NONE;role<=AUX_ROLE_ACCESSIBILITY;role++){
		if(role==AUX_ROLE_SERVICE)continue;
		caller->aux_role=role;
		ipcbus_sender_current(&who,NULL);
		others=others&&!who.role_unit[0];
	}
	caller->aux_role=original;
	strlcpy(caller->aux_role_unit,unit,sizeof(caller->aux_role_unit));
	log_info("sender unit stamp self test: %s",service&&others?"PASS":"FAIL");
	return service&&others?0:EIO;
}
REGISTER_DRIVER_SELFTEST(sender_unit,"sender-unit","units stamped on service senders alone",sender_unit_selftest,SELFTEST_DEFAULT);
