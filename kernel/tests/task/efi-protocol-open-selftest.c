/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-protocol-open-test"
#include"../../uefi/protocols/protocol-private.h"
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

typedef struct interface_capture{
	uintn_t value;
	efi_status failure;
}interface_capture;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static efi_status capture(uintn_t interface,void*context){
	interface_capture*result=context;
	if(result->failure)return result->failure;
	result->value=interface;
	return EFI_SUCCESS;
}

static efi_status reject_handle(uintn_t handle,void*context){
	(void)handle;
	(void)context;
	return EFI_INVALID_PARAMETER;
}

typedef struct open_worker{
	efi_domain*domain;
	uintn_t target,agent;
	const efi_guid*guid;
	completion*start;
	efi_status status;
}open_worker;

static int open_worker_entry(void*argument){
	open_worker*worker=argument;
	interface_capture result={0};
	if(wait_for_completion(worker->start))return EIO;
	worker->status=efi_protocol_open(
		worker->domain,worker->target,worker->guid,worker->agent,worker->target,EFI_OPEN_PROTOCOL_BY_DRIVER,capture,&result
	);
	return 0;
}

static void concurrent_test(efi_domain*domain,uintn_t target,const efi_guid*guid,uintn_t agent,uintn_t rival){
	completion start;
	completion_init(&start,"efi-protocol-open-start");
	open_worker workers[2]={
		{domain,target,agent,guid,&start,EFI_NOT_READY},
		{domain,target,rival,guid,&start,EFI_NOT_READY},
	};
	task*children[2]={0};
	for(size_t i=0;i<ARRAY_SIZE(children);i++){
		children[i]=task_create_kernel_ex("efi-open-racer",open_worker_entry,&workers[i],TASK_PRIORITY_DEFAULT,false);
		if(children[i]&&task_start(children[i]))task_free(children[i]),children[i]=NULL;
		check(children[i]!=NULL,"start a competing protocol opener");
	}
	complete_all(&start);
	for(size_t i=0;i<ARRAY_SIZE(children);i++)if(children[i]){
		int code=-1;
		check(!task_join(children[i],&code)&&!code,"the competing opener exits");
	}
	if(children[0]&&children[1])check(
		(workers[0].status==EFI_SUCCESS&&workers[1].status==EFI_ACCESS_DENIED)||
		(workers[1].status==EFI_SUCCESS&&workers[0].status==EFI_ACCESS_DENIED),
		"competing driver opens permit exactly one winner"
	);
	for(size_t i=0;i<ARRAY_SIZE(workers);i++)if(workers[i].status==EFI_SUCCESS)
		check(!efi_protocol_close(domain,target,guid,workers[i].agent,target),"release the winner's driver reference");
}

static void quota_test(efi_domain*domain,uintn_t target,const efi_guid*guid,uintn_t interface){
	char agents[EFI_PROTOCOL_OPEN_LIMIT+1];
	interface_capture result={0};
	size_t made=0,count=0;
	for(;made<EFI_PROTOCOL_OPEN_LIMIT;made++)
		if(efi_protocol_open(domain,target,guid,(uintn_t)&agents[made],0,EFI_OPEN_PROTOCOL_GET_PROTOCOL,capture,&result))break;
	check(made==EFI_PROTOCOL_OPEN_LIMIT,"open accounting enforces its advertised bounded capacity");
	check(
		efi_protocol_open(domain,target,guid,(uintn_t)&agents[EFI_PROTOCOL_OPEN_LIMIT],0,EFI_OPEN_PROTOCOL_GET_PROTOCOL,capture,&result)
			==EFI_OUT_OF_RESOURCES,
		"a full consuming-reference list rejects another record"
	);
	check(
		efi_protocol_open_information(domain,target,guid,NULL,0,&count)==EFI_BUFFER_TOO_SMALL&&count==EFI_PROTOCOL_OPEN_LIMIT,
		"capacity failure does not change the open-information count"
	);
	check(!efi_protocol_modify(domain,target,guid,interface,interface,false),"reinstall cleans low-mode quota fixtures");
	check(!efi_protocol_open_information(domain,target,guid,NULL,0,&count)&&!count,"quota cleanup returns every open record");
}

static void backend_tests(void){
	static const efi_guid guid={0xc4c3b8e4,0x0202,0x4bc5,{0x89,0xc1,0x32,0x1e,0x7b,0xa3,0x9d,0x20}};
	static const efi_guid marker={0xc4c3b8e4,0x0202,0x4bc5,{0x89,0xc1,0x32,0x1e,0x7b,0xa3,0x9d,0x21}};
	efi_domain*domain=efi_domain_create(7,EFI_EXECUTION_EL0),*foreign=efi_domain_create(3,EFI_EXECUTION_EL0);
	uintn_t target=0,agent=0,rival=0,child=0,interface=0;
	efi_open_proto_info info[8];
	size_t count=0;
	interface_capture result={0};
	check(domain&&foreign,"create protocol accounting domains");
	if(!domain||!foreign)goto done;
	check(!efi_domain_allocate_pool(domain,efi_bs_data,64,&interface),"allocate the protocol's interface storage");
	check(!efi_protocol_install(domain,&target,&guid,interface,true),"create the target handle");
	check(!efi_protocol_install(domain,&agent,&marker,0,true),"create an agent handle");
	check(!efi_protocol_install(domain,&rival,&marker,0,true),"create a competing driver handle");
	check(!efi_protocol_install(domain,&child,&marker,0,true),"create a child controller handle");
	if(!target||!agent||!rival||!child||!interface)goto done;
	check(
		!efi_protocol_open(domain,target,&guid,0,0,EFI_OPEN_PROTOCOL_GET_PROTOCOL,capture,&result)&&result.value==interface,
		"anonymous opens return the interface without recording an agent"
	);
	check(!efi_protocol_open_information(domain,target,&guid,info,ARRAY_SIZE(info),&count)&&!count,"anonymous opens leave information empty");
	result.failure=EFI_DEVICE_ERROR;
	check(
		efi_protocol_open(domain,target,&guid,agent,0,EFI_OPEN_PROTOCOL_GET_PROTOCOL,capture,&result)==EFI_DEVICE_ERROR,
		"failed output delivery fails the open transaction"
	);
	check(!efi_protocol_open_information(domain,target,&guid,info,ARRAY_SIZE(info),&count)&&!count,"failed output does not consume an open record");
	result.failure=EFI_SUCCESS;
	check(
		!efi_protocol_open(domain,target,&guid,agent,0,EFI_OPEN_PROTOCOL_GET_PROTOCOL,capture,&result)&&
		!efi_protocol_open(domain,target,&guid,agent,0,EFI_OPEN_PROTOCOL_GET_PROTOCOL,capture,&result),"repeat a GET open"
	);
	check(!efi_protocol_open(domain,target,&guid,agent,0,EFI_OPEN_PROTOCOL_TEST_PROTOCOL,NULL,NULL),"TEST ignores the interface output");
	check(
		!efi_protocol_open_information(domain,target,&guid,info,ARRAY_SIZE(info),&count)&&count==2&&info[0].count==2,
		"repeated opens aggregate counts but preserve distinct attributes"
	);
	check(!efi_protocol_close(domain,target,&guid,agent,0),"one CloseProtocol removes every matching attribute and count");
	check(efi_protocol_close(domain,target,&guid,agent,0)==EFI_NOT_FOUND,"closing removed references returns not found");
	check(!efi_protocol_open(domain,target,&guid,agent,target,EFI_OPEN_PROTOCOL_BY_DRIVER,capture,&result),"open by driver");
	result.value=0;
	check(
		efi_protocol_open(domain,target,&guid,agent,child,EFI_OPEN_PROTOCOL_BY_DRIVER,capture,&result)==EFI_ALREADY_STARTED&&result.value==interface,
		"the same driver is already started even when a valid controller argument differs"
	);
	result.value=~(uintn_t)0;
	check(
		efi_protocol_open(domain,target,&guid,rival,target,EFI_OPEN_PROTOCOL_BY_DRIVER,capture,&result)==EFI_ACCESS_DENIED&&result.value==~(uintn_t)0,
		"a rival driver cannot open or overwrite its failed output"
	);
	check(
		efi_protocol_modify(domain,target,&guid,interface,interface,false)==EFI_ACCESS_DENIED,
		"reinstall preserves a driver-managed protocol until it is disconnected"
	);
	check(!efi_protocol_close(domain,target,&guid,agent,target),"close driver management");
	check(!efi_protocol_open(domain,target,&guid,agent,0,EFI_OPEN_PROTOCOL_EXCLUSIVE,capture,&result),"open exclusively");
	check(
		efi_protocol_open(domain,target,&guid,rival,0,EFI_OPEN_PROTOCOL_EXCLUSIVE,capture,&result)==EFI_ACCESS_DENIED,
		"exclusive access blocks another exclusive opener"
	);
	check(!efi_protocol_open(domain,target,&guid,rival,0,EFI_OPEN_PROTOCOL_GET_PROTOCOL,capture,&result),"exclusive ownership does not block GET");
	check(
		!efi_protocol_open(domain,target,&guid,rival,child,EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER,capture,&result),
		"exclusive ownership does not block child tracking"
	);
	check(efi_protocol_modify(domain,target,&guid,interface,0,true)==EFI_ACCESS_DENIED,"mutation cannot invalidate exclusive or child consumers");
	check(!efi_protocol_close(domain,target,&guid,agent,0)&&!efi_protocol_close(domain,target,&guid,rival,child),"close exclusive and child consumers");
	check(!efi_protocol_modify(domain,target,&guid,interface,interface,false),"reinstall discards read-only GET references");
	check(!efi_protocol_open_information(domain,target,&guid,info,ARRAY_SIZE(info),&count)&&count==0,"reinstall clears stale low-mode open information");
	check(
		efi_protocol_open(foreign,target,&guid,agent,0,EFI_OPEN_PROTOCOL_GET_PROTOCOL,capture,&result)==EFI_INVALID_PARAMETER,
		"a foreign runtime cannot open the target handle"
	);
	check(
		efi_protocol_open(domain,target,&guid,agent,target,EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER,capture,&result)==EFI_INVALID_PARAMETER,
		"a child cannot be the target parent handle"
	);
	check(efi_protocol_open(domain,target,&guid,agent,0,0,capture,&result)==EFI_INVALID_PARAMETER,"zero open attributes are invalid");
	check(efi_protocol_open(domain,target,&guid,agent,0,UINT32_MAX,capture,&result)==EFI_INVALID_PARAMETER,"unknown open attributes are invalid");
	check(
		efi_protocol_open(domain,target,&marker,agent,0,EFI_OPEN_PROTOCOL_GET_PROTOCOL,capture,&result)==EFI_UNSUPPORTED&&result.value==0,
		"unsupported protocol returns a NULL interface"
	);
	concurrent_test(domain,target,&guid,agent,rival);
	quota_test(domain,target,&guid,interface);
	check(!efi_protocol_open(domain,target,&guid,agent,child,EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER,capture,&result),"record a child relationship before teardown");
	efi_protocol_remove_handle(domain,child);
	child=0;
	check(!efi_protocol_open_information(domain,target,&guid,info,ARRAY_SIZE(info),&count)&&!count,"handle teardown clears dangling controller references");
	efi_protocol_binding pairs[2]={{.guid=marker,.interface=0},{.guid=guid,.interface=interface}};
	uintn_t transaction=0;
	efi_domain_info before={0},after={0};
	efi_domain_query(domain,&before);
	check(
		efi_protocol_install_many(domain,&transaction,pairs,2,true,false,reject_handle,NULL)==EFI_INVALID_PARAMETER&&!transaction,
		"failed handle delivery cannot publish any part of an install transaction"
	);
	check(
		!efi_domain_query(domain,&after)&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before),
		"failed install restores its handle backing quota"
	);
	check(!efi_protocol_install_many(domain,&transaction,pairs,2,true,false,NULL,NULL)&&transaction,"install a two-interface transaction");
	efi_protocol_binding wrong[2]={pairs[0],pairs[1]};
	wrong[1].interface=0;
	check(efi_protocol_uninstall_many(domain,transaction,wrong,2)==EFI_NOT_FOUND,"prevalidate every pair before uninstall");
	uintn_t found=~(uintn_t)0;
	check(!efi_protocol_lookup(domain,transaction,&marker,&found)&&!found,"failed uninstall retains the earlier marker interface");
	check(!efi_protocol_uninstall_many(domain,transaction,pairs,2),"uninstall the complete transaction");
	check(efi_protocol_lookup(domain,transaction,&guid,&found)==EFI_INVALID_PARAMETER,"the final interface removal releases its handle");
	check(!efi_protocol_open(domain,target,&guid,agent,0,EFI_OPEN_PROTOCOL_GET_PROTOCOL,capture,&result),"open before agent teardown");
	efi_protocol_remove_handle(domain,agent);
	agent=0;
	check(!efi_protocol_open_information(domain,target,&guid,info,ARRAY_SIZE(info),&count)&&!count,"agent teardown removes consuming references");
done:
	if(domain){
		efi_protocol_remove_handle(domain,0);
		if(interface)efi_domain_free_pool(domain,interface);
		check(efi_domain_destroy(domain)==0,"destroy the protocol accounting domain without leaked consumers");
		efi_domain_unref(domain);
	}
	if(foreign){
		(void)efi_domain_destroy(foreign);
		efi_domain_unref(foreign);
	}
}

static void native_tests(void){
	task*child=user_task_create("efi-protocol-test","/efi/protocol.efi");
	check(child!=NULL,"create the native protocol service fixture");
	if(!child)return;
	task*pin=task_get(child);
	int code=-1;
	if(task_start(child)){
		check(false,"start the native protocol service fixture");
		task_free(child);
	}else check(
		!task_join(child,&code)&&code==0&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
		"native protocol service calls pass their argument, ownership and transaction checks"
	);
	task_put(pin);
}

static int efi_protocol_open_selftest(void){
	passed=failed=0;
	backend_tests();
	native_tests();
	log_info("EFI protocol open self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_protocol_open,"efi-protocol-open","EFI protocol open and transaction self test",efi_protocol_open_selftest,SELFTEST_DEFAULT);
