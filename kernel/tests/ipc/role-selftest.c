#include"../../ipc/ipcbus/ipcbus-private.h"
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
static bool method_allows_as(uint8_t role,const char*unit,uid_t uid,uint64_t caps){
	ipcbus_perm perm;
	perm_cred cred={.uid=uid,.caps=caps,.role=role};
	ipcbus_perm_init(&perm,NULL,0777);
	strlcpy(perm.service,"owner-service",sizeof(perm.service));
	if(unit)strlcpy(cred.unit,unit,sizeof(cred.unit));
	return ipcbus_perm_allows_locked(&perm,&cred,PERM_WRITE);
}

static bool kcall_admin_as(uint8_t role,uid_t uid,uint64_t caps){
	ipcbus_kcall call={.who={.pid=7,.uid=uid,.caps=caps,.role=role}};
	return ipcbus_kcall_full_admin(&call,NS_CAP_SYS_ADMIN);
}

static int method_role_selftest(void){
	uint64_t no_admin=NS_CAP_FULL&~(1ULL<<NS_CAP_SYS_ADMIN);
	bool ok=true;
#define VERIFY(expr,text) do{if(!(expr)){ok=false;log_error("FAIL: %s",text);}}while(0)
	VERIFY(method_allows_as(AUX_ROLE_ADMIN,NULL,0,NS_CAP_FULL),
		"admin root passes a service-restricted method");
	VERIFY(!method_allows_as(AUX_ROLE_NONE,NULL,2000,0),
		"an ordinary shell fails a service-restricted method");
	VERIFY(!method_allows_as(AUX_ROLE_SERVICE,"other-service",0,NS_CAP_FULL),
		"another service fails a service-restricted method");
	VERIFY(!method_allows_as(AUX_ROLE_ADMIN,NULL,0,no_admin),
		"admin without CAP_SYS_ADMIN fails a service-restricted method");
	VERIFY(method_allows_as(AUX_ROLE_SERVICE,"owner-service",0,0),
		"the owning service keeps its method");
	VERIFY(kcall_admin_as(AUX_ROLE_ADMIN,0,NS_CAP_FULL),"kcall: admin root");
	VERIFY(!kcall_admin_as(AUX_ROLE_NONE,2000,0),"kcall: ordinary shell");
	VERIFY(!kcall_admin_as(AUX_ROLE_SERVICE,0,NS_CAP_FULL),"kcall: service");
	VERIFY(!kcall_admin_as(AUX_ROLE_ADMIN,0,no_admin),"kcall: capability dropped");
#undef VERIFY
	log_info("method role self test: %s",ok?"PASS":"FAIL");
	return ok?0:EIO;
}
REGISTER_DRIVER_SELFTEST(method_role,"method-role","admin override of role-restricted methods",method_role_selftest,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(sender_role,"sender-role","send-time role snapshots",sender_role_selftest,SELFTEST_DEFAULT);
