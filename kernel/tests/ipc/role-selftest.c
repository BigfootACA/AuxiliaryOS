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
REGISTER_DRIVER_SELFTEST(sender_role,"sender-role","send-time role snapshots",sender_role_selftest,SELFTEST_DEFAULT);
