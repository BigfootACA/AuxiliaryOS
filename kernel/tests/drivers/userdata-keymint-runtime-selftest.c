/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "userdata-keymint-runtime-test"
#include"../../ipc/ipcbus/ipcbus-private.h"
#include<kernel/storage/userdata-keymint-runtime.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<errno.h>
#include<string.h>

typedef struct metadata_attempt{
	unsigned calls;
	uint32_t os_version,os_patch_level,vendor_patch_level;
}metadata_attempt;

static int require_upgrade(void*data,const userdata_metadata_request*request,
	uint8_t wrapped[USERDATA_METADATA_WRAPPED_SIZE],bool*converted){
	metadata_attempt*attempt=data;
	(void)wrapped;(void)converted;
	attempt->calls++;
	attempt->os_version=request->os_version;
	attempt->os_patch_level=request->os_patch_level;
	attempt->vendor_patch_level=request->vendor_patch_level;
	return EKEYREJECTED;
}

static int unexpected_install(void*data,const userdata_metadata_request*request,
	const uint8_t wrapped[USERDATA_METADATA_WRAPPED_SIZE],char*disk,size_t size){
	metadata_attempt*attempt=data;
	(void)request;(void)wrapped;(void)disk;(void)size;
	attempt->calls++;
	return EIO;
}

static int unexpected_remove(void*data){
	metadata_attempt*attempt=data;
	attempt->calls++;
	return EIO;
}

static int call_open(ipcbus_method*method,userdata_metadata_runtime*runtime,
	const userdata_metadata_request*request,uid_t uid,bool version,const char*unit){
	ipcbus_writer writer;
	const void*payload;
	size_t size;
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	if(version){ipcbus_write_key(&writer,"os_version");ipcbus_write_int(&writer,request->os_version);}
	ipcbus_write_key(&writer,"os_patch_level");ipcbus_write_int(&writer,request->os_patch_level);
	ipcbus_write_key(&writer,"vendor_patch_level");ipcbus_write_int(&writer,request->vendor_patch_level);
	ipcbus_write_key(&writer,"userdata_partuuid");ipcbus_write_string(&writer,request->userdata_partuuid);
	ipcbus_write_key(&writer,"metadata_partuuid");ipcbus_write_string(&writer,request->metadata_partuuid);
	ipcbus_write_key(&writer,"dm_params");ipcbus_write_string(&writer,request->dm_params);
	ipcbus_write_key(&writer,"boot_patch_level");ipcbus_write_string(&writer,request->boot_patch_level);
	ipcbus_write_key(&writer,"android_patch_level");ipcbus_write_string(&writer,request->android_patch_level);
	ipcbus_write_map_end(&writer);
	if(!(r=ipcbus_writer_finish(&writer,&payload,&size))){
		ipcbus_kcall call={.req=payload,.req_len=size,.who={.uid=uid}};
		if(unit){
			call.who.role=AUX_ROLE_SERVICE;
			strncpy(call.who.role_unit,unit,sizeof(call.who.role_unit)-1);
		}
		/* Exercise the registered handler with an isolated provider. */
		r=-method->fn(&call,runtime);
	}
	ipcbus_writer_fini(&writer);
	return r;
}

static int userdata_keymint_runtime_selftest(void){
	userdata_metadata_runtime runtime;
	userdata_metadata_result result;
	userdata_metadata_state state;
	unsigned passed=0,failed=0;
	#define check(condition,message) do{if(condition)passed++;else{failed++;log_error("FAIL: %s",message);}}while(0)
	ipcbus_writer writer;
	const void*call;
	size_t size,reply_size;
	int status=0;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);ipcbus_write_map_end(&writer);
	check(!ipcbus_writer_finish(&writer,&call,&size)&&
		!ipcbus_kconn_call(NULL,USERDATA_METADATA_PATH,"Open",call,size,NULL,0,&reply_size,&status,1000)&&
		status==-EINVAL,"Open is registered and rejects missing arguments");
	ipcbus_writer_fini(&writer);
	perm_cred nonroot={.uid=1000,.gid=1000};
	ipcbus_method*method=NULL;
	check(ipcbus_call_lookup(USERDATA_METADATA_PATH,"Open",&nonroot,&method)==EACCES&&!method,
		"ipcbus denies non-root Open before dispatch");
	if(method)ipcbus_method_put(method);
	ipcbus_property*property=NULL;
	check(ipcbus_property_lookup(USERDATA_METADATA_PATH,"State",&nonroot,PERM_READ,&property,NULL)==EACCES&&!property,
		"ipcbus denies non-root State lookup");
	if(property)ipcbus_property_put(property);
	property=NULL;
	check(!ipcbus_property_lookup(USERDATA_METADATA_PATH,"State",NULL,0,&property,NULL)&&property,
		"kernel can look up the State property");
	if(property){
		ipcbus_kread read={.uid=nonroot.uid,.gid=nonroot.gid};
		ipcbus_pvalue*value=NULL;
		check(ipcbus_property_refresh(property,&value,&read)==EACCES&&!value,
			"the lazy State reader also refuses a non-root caller");
		if(value)ipcbus_pvalue_put(value);
		value=NULL;read=(ipcbus_kread){0};
		check(!ipcbus_property_refresh(property,&value,&read)&&value,
			"root can read State");
		if(value)ipcbus_pvalue_put(value);
		ipcbus_property_put(property);
	}
	check(userdata_metadata_compare_patch("2026-07",7,"2026-08-05",10)<0,
		"S0 Android security patch is compared by month");
	check(userdata_metadata_compare_patch("2026-08",7,"2026-08-05",10)==0,
		"the same Android security patch month does not disable KeyMint");
	check(userdata_metadata_compare_patch("2026-08",7,"2026-13-01",10)==EINVAL&&
		userdata_metadata_compare_patch("2026-02",7,"2026-02-29",10)==EINVAL&&
		userdata_metadata_compare_patch("2028-02",7,"2028-02-29",10)==0,
		"invalid dates fail closed and valid leap dates compare by month");
	userdata_metadata_request request={
		.os_version=170000,.os_patch_level=202607,.vendor_patch_level=20260801,
		.boot_patch_level="2026-07",.boot_patch_level_size=7,
		.android_patch_level="2026-08-05",.android_patch_level_size=10,
		.userdata_partuuid="11111111-1111-1111-1111-111111111111",
		.metadata_partuuid="22222222-2222-2222-2222-222222222222",
		.dm_params="cipher=aes-256-xts,iv_offset=0,sector_size=4096,dun_start=0,wrappedkey=1,skip=1",
	};
	request.dm_params_size=strlen(request.dm_params);
	check(!userdata_metadata_runtime_init(&runtime,NULL,true),"initialize runtime without a mapper");
	check(userdata_metadata_runtime_open(&runtime,&request,&result,false,true)==EPERM,
		"non-root cannot open metadata");
	check(userdata_metadata_runtime_open(&runtime,&request,&result,true,false)==EPERM,
		"enforcing mode requires the auxinstall credential");
	check(userdata_metadata_runtime_open(&runtime,&request,&result,true,true)==EPERM&&
		!userdata_metadata_runtime_state(&runtime,&state)&&state.patch_older&&
		!state.conversions&&!state.poisoned&&!strcmp(state.reason,"userdata.shrink.patch_older"),
		"older patch disables KeyMint and sets the UI reason before conversion");
	request.boot_patch_level="2026-08";request.os_patch_level=202608;
	check(userdata_metadata_runtime_open(&runtime,&request,&result,true,true)==EPERM&&
		!userdata_metadata_runtime_state(&runtime,&state)&&state.patch_older,
		"later input cannot unlock the patch gate on the same boot");
	check(!userdata_metadata_runtime_init(&runtime,NULL,true)&&
		userdata_metadata_runtime_open(&runtime,&request,&result,true,true)==ENOTSUP,
		"equal patch passes K4 without pretending that a mapper exists");
	request.os_patch_level=202609;
	check(userdata_metadata_runtime_open(&runtime,&request,&result,true,true)==EPROTO,
		"CONFIGURE patch cannot disagree with the decoded boot header");
	metadata_attempt attempt={0};
	userdata_metadata_provider provider={.acquire=require_upgrade,.install=unexpected_install,
		.remove=unexpected_remove,.data=&attempt};
	request.os_patch_level=202608;
	check(!userdata_metadata_runtime_init(&runtime,&provider,true)&&
		userdata_metadata_runtime_open(&runtime,&request,&result,true,true)==EKEYREJECTED&&
		!userdata_metadata_runtime_state(&runtime,&state)&&state.poisoned&&!state.conversions&&
		!strcmp(state.reason,"userdata.shrink.version_mismatch"),"upgrade-required poisons the lease");
	check(userdata_metadata_runtime_open(&runtime,&request,&result,true,true)==EROFS&&attempt.calls==1,
		"a poisoned lease never calls its provider again");
	attempt=(metadata_attempt){0};
	method=NULL;
	check(!ipcbus_call_lookup(USERDATA_METADATA_PATH,"Open",NULL,&method)&&method&&method->fn&&
		!userdata_metadata_runtime_init(&runtime,&provider,false),"bind the Open handler to a test provider");
	if(method&&method->fn){
		check(call_open(method,&runtime,&request,nonroot.uid,true,NULL)==EPERM&&!attempt.calls,
			"non-root Open with a complete request cannot reach the provider");
		check(call_open(method,&runtime,&request,0,false,NULL)==EINVAL&&!attempt.calls,
			"Open cannot fill a missing version from cmdline");
		check(call_open(method,&runtime,&request,0,true,NULL)==EKEYREJECTED&&attempt.calls==1&&
			attempt.os_version==request.os_version&&attempt.os_patch_level==request.os_patch_level&&
			attempt.vendor_patch_level==request.vendor_patch_level,"Open forwards only the three request versions");
		attempt=(metadata_attempt){0};
		check(!userdata_metadata_runtime_init(&runtime,&provider,true),
			"enforce the auxinstall unit on the Open handler");
		check(call_open(method,&runtime,&request,0,true,NULL)==EPERM&&
			call_open(method,&runtime,&request,0,true,"other")==EPERM&&!attempt.calls,
			"Open refuses callers that are not the auxinstall service unit");
		check(call_open(method,&runtime,&request,0,true,"auxinstall")==EKEYREJECTED&&attempt.calls==1,
			"Open takes the service unit from the call and not from the dispatching task");
	}
	if(method)ipcbus_method_put(method);
	log_info("=== userdata KeyMint runtime self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(userdata_keymint_runtime,"userdata-keymint-runtime",
	"runtime metadata KeyMint lease and patch gate",userdata_keymint_runtime_selftest,SELFTEST_DEFAULT);
