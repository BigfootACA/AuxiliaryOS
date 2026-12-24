/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "fbe-unlock-test"
#include"../../drivers/soc/firmware/qcom-qtee/fbe.h"
#include<aux/permissions.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/task/task-api.h>
#include<errno.h>
#include<string.h>
#include"../../ipc/ipcbus/ipcbus-private.h"

/*
 * /system/storage/AndroidData Unlock: who may call it, and what it does with a
 * PIN before any TEE work. Without a mounted Android userdata (as in QEMU)
 * the State is "uninitialized" and a well-formed PIN finds nothing to unlock.
 */
#define CHECK(cond,what) do{ \
	if(cond)passed++; \
	else{failed++;log_error("FAIL: %s",what);} \
}while(0)

/*
 * A real call of /system/storage/AndroidData Unlock: the method lookup the
 * kernel does for any caller, then the handler, as uid with gid and groups
 * and no capabilities. Returns the lookup error, or 0 and the handler's status.
 */
static int call_unlock(uint32_t uid,uint32_t gid,const uint32_t*groups,uint32_t ngroups,int32_t*status){
	perm_cred cred={.uid=uid,.gid=gid,.ngroups=ngroups,.caps=0};
	ipcbus_kread read={.uid=uid,.gid=gid,.pid=42,.tgid=42,.ngroups=ngroups};
	ipcbus_method*method=NULL;
	ipcbus_writer w;
	const void*data;
	size_t length;
	ipcbus_kcall call;
	for(uint32_t i=0;i<ngroups;i++)cred.groups[i]=read.groups[i]=groups[i];
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"pin");
	ipcbus_write_string(&w,"1234");
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_call_lookup("/system/storage/AndroidData","Unlock",&cred,&method);
	if(!r){
		call=(ipcbus_kcall){.req=data,.req_len=length,.cred=&cred,.read=&read,
			.who={.uid=uid,.gid=gid,.pid=42,.tgid=42}};
		r=ipcbus_kmethod_invoke(method,&call,status);
	}
	if(method)ipcbus_method_put(method);
	ipcbus_writer_fini(&w);
	return r;
}

static task*unlock_task;
/* A worker is named after its queue: kworker/<queue>:<n>. */
static char unlock_worker[64];
static void record_unlock_task(void){
	unlock_task=task_current();
	strlcpy(unlock_worker,unlock_task&&unlock_task->name?unlock_task->name:"",sizeof(unlock_worker));
}

static int fbe_unlock_selftest(void){
	unsigned passed=0,failed=0;
	ipcbus_kread caller;
	char long_pin[40];

	memset(&caller,0,sizeof(caller));
	CHECK(qcom_fbe_unlock_allowed(&caller),"root may unlock");
	caller.uid=989;caller.gid=989;
	CHECK(!qcom_fbe_unlock_allowed(&caller),"a desktop app without the mount group may not");
	caller.ngroups=2;caller.groups[0]=100;caller.groups[1]=AUX_MOUNT_GID;
	CHECK(qcom_fbe_unlock_allowed(&caller),"the mount manager, a desktop app in the mount group, may");
	caller.ngroups=0;caller.uid=1000;caller.gid=AUX_MOUNT_GID;
	CHECK(qcom_fbe_unlock_allowed(&caller),"a primary mount group counts too");
	caller.gid=1000;
	CHECK(!qcom_fbe_unlock_allowed(&caller),"any other user may not");
	caller.kernel=true;
	CHECK(qcom_fbe_unlock_allowed(&caller),"the kernel itself may");
	CHECK(!qcom_fbe_unlock_allowed(NULL),"no caller, no unlock");

	CHECK(qcom_fbe_unlock("12a4")==EINVAL&&qcom_fbe_unlock(NULL)==EINVAL,
		"a missing or non-decimal PIN is refused before any TEE work");
	CHECK(qcom_fbe_unlock("")==ENODEV,"an empty PIN, for a user without a screen lock, is not refused as malformed");
	memset(long_pin,'7',sizeof(long_pin)-1U);
	long_pin[sizeof(long_pin)-1U]=0;
	CHECK(qcom_fbe_unlock(long_pin)==EINVAL,"a PIN too long for the protector is refused");
	unlock_task=NULL;
	unlock_worker[0]=0;
	qcom_fbe_test_unlock_enter=record_unlock_task;
	CHECK(!strcmp(qcom_fbe_state(),"uninitialized")&&qcom_fbe_unlock("1234")==ENODEV,
		"with no Android userdata mounted there is nothing to unlock");
	CHECK(unlock_task&&unlock_task!=task_current(),
		"the unlock runs on a kernel worker, not on the caller's thread");
	CHECK(!strncmp(unlock_worker,"kworker/fbe-unlock:",strlen("kworker/fbe-unlock:")),
		"the unlock runs on a worker of its own queue, never a shared system_wq worker");

	/* Through ipcbus as the mount manager really calls it: uid 989, the mount group, no capabilities. */
	int r=qcom_fbe_test_bus(true);
	CHECK(!r,"publish /system/storage/AndroidData for the test");
	if(!r){
		const uint32_t mount_groups[2]={989,AUX_MOUNT_GID},other_groups[1]={1000};
		perm_cred root={0};
		ipcbus_kconn*monitor=NULL;
		ipcbus_ksub*watch=NULL;
		ipcbus_method*method=NULL;
		int32_t status=0;
		/* A monitor over the whole interface, as a root debugging tool would open one. */
		int m=ipcbus_kconn_create(0,&monitor);
		if(!m)m=ipcbus_kconn_subscribe_ex(monitor,"/system/storage/AndroidData",NULL,IPCBUS_REG_MONITOR,0,&watch);
		CHECK(!m&&watch,"subscribe a monitor to /system/storage/AndroidData");
		CHECK(!ipcbus_call_lookup("/system/storage/AndroidData","Unlock",&root,&method)&&method&&
			(method->flags&IPCBUS_REG_SECRET),"Unlock is a secret method");
		if(method)ipcbus_method_put(method);
		r=call_unlock(989,989,mount_groups,2,&status);
		CHECK(!r&&status==-ENODEV,"the mount manager's call passes the method lookup and reaches the unlock");
		status=0;
		r=call_unlock(1000,1000,other_groups,1,&status);
		CHECK(!r&&status==-EACCES,"another user's call reaches the handler and is refused there");
		status=0;
		r=call_unlock(0,0,NULL,0,&status);
		CHECK(!r&&status==-ENODEV,"root's call reaches the unlock too");
		if(watch){
			struct ipcbus_recv_ent event;
			bool saw=false;
			for(unsigned i=0;i<16;i++){
				size_t got=0;
				if(ipcbus_kconn_recv(monitor,NULL,0,&event,1,0,&got)||!got)break;
				if(event.type==IPCBUS_MSG_CALL||event.type==IPCBUS_MSG_REPLY)saw=true;
				if(event.off!=IPCBUS_OFF_NONE)(void)ipcbus_kconn_recv(monitor,&event.handle,1,NULL,0,0,&got);
			}
			CHECK(!saw,"no monitor sees an Unlock request or its answer");
			ipcbus_ksub_destroy(watch);
		}
		if(monitor)ipcbus_kconn_destroy(monitor);
		(void)qcom_fbe_test_bus(false);
	}
	qcom_fbe_test_unlock_enter=NULL;
	log_info("Android CE unlock interface: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_fbe_unlock,"qcom-fbe-unlock","Android CE unlock through the storage interface",
	fbe_unlock_selftest,SELFTEST_DEFAULT);
