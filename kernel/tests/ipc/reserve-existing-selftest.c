/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../ipc/ipcbus/ipcbus-private.h"
#include<kernel/mm/vma.h>
#include<kernel/tests/selftest.h>
#include<sys/mman.h>

static int reserve_existing_map_service(task*caller,ipcbus_conn*conn,
	const char*unit){
	file bus={.ops=&ipcbus_bus_ops,.private=conn};
	mm_struct*mm=mm_new();
	uint8_t role=caller->aux_role;
	char old_unit[sizeof(caller->aux_role_unit)];
	int r;
	if(!mm)return ENOMEM;
	strlcpy(old_unit,caller->aux_role_unit,sizeof(old_unit));
	caller->aux_role=AUX_ROLE_SERVICE;
	strlcpy(caller->aux_role_unit,unit,sizeof(caller->aux_role_unit));
	r=ipcbus_bus_ops.map_user(&bus,mm,0x56000000U,0,PAGE_SIZE,
		VM_READ,VM_SHARED);
	if(!r)mm_unmap_area(mm,0x56000000U,PAGE_SIZE);
	caller->aux_role=role;
	strlcpy(caller->aux_role_unit,old_unit,sizeof(caller->aux_role_unit));
	mm_unref(mm);
	return r;
}

static int reserve_existing_selftest(void){
	const char*path="/system/test-reserve-existing";
	task*caller=task_current();
	uint8_t role=caller->aux_role;
	char unit[64];
	strlcpy(unit,caller->aux_role_unit,sizeof(unit));
	unsigned int passed=0,failed=0;
	int r=0;
	uint64_t generation=0;
	ipcbus_conn*manager=ipcbus_conn_new(0,true,&r);
	ipcbus_conn*old=ipcbus_conn_new(0,true,&r);
	ipcbus_conn*owner=ipcbus_conn_new(0,true,&r);
	ipcbus_conn*nested=ipcbus_conn_new(0,true,&r);
	file*bus=file_new();
	ipcbus_method*method=NULL,*queued=NULL,*outside=NULL,*replacement=NULL;
	ipcbus_channel*channel=NULL,*new_channel=NULL;
	ipcbus_property*property=NULL;
	ipcbus_method*nested_method=NULL;
#define CHECK(expr,text) do{if(expr)passed++;else{failed++;log_error("FAIL: %s",text);}}while(0)
	if(!manager||!old||!owner||!nested||!bus){CHECK(false,"reservation fixture allocation");goto out;}
	old->kernel=false;
	owner->kernel=false;
	nested->kernel=false;
	bus->ops=&ipcbus_bus_ops;
	bus->private=ipcbus_conn_get(old);
	caller->aux_role=AUX_ROLE_MANAGER;
	uint64_t nested_generation=0;
	CHECK(ipcbus_path_reserve(manager,"/","reserve-test",&nested_generation)==EACCES,
		"a root reservation cannot cover the kernel namespace");
	const char*nested_path="/system/test-reserve-existing/nested";
	if(ipcbus_path_reserve(manager,nested_path,"nested-test",&nested_generation)||
		ipcbus_path_bind(manager,nested,nested_path,manager->id,nested_generation)){
		CHECK(false,"create an independent nested reservation");goto out;
	}
	if(reserve_existing_map_service(caller,nested,"nested-test")){
		CHECK(false,"map the nested service bus after binding");goto out;
	}
	caller->aux_role=AUX_ROLE_SERVICE;
	strlcpy(caller->aux_role_unit,"nested-test",sizeof(caller->aux_role_unit));
	if(ipcbus_method_create(nested,NULL,nested_path,"Method",0,0,0777,0,NULL,NULL,&nested_method)){
		CHECK(false,"publish under a nested reservation");goto out;
	}
	caller->aux_role=AUX_ROLE_NONE;
	if(ipcbus_method_create(old,NULL,path,"Method",0,IPCBUS_REG_ALLOW_REPLACE,0777,0,NULL,NULL,&method)||
		ipcbus_method_create(old,NULL,path,"Method",0,IPCBUS_REG_QUEUE,0777,0,NULL,NULL,&queued)||
		ipcbus_method_create(old,NULL,"/system/test-reserve-neighbor","Method",0,0,0777,0,NULL,NULL,&outside)||
		ipcbus_channel_create(bus,path,"Event",0777,&channel)){
		CHECK(false,"create existing providers");goto out;
	}
	ipcbus_src src={0};
	ipcbus_sender who={0};
	ipcbus_pvalue*value=NULL;
	if(ipcbus_pvalue_new(&src,&who,&value)||
		ipcbus_property_create(old,NULL,"/system/test-reserve-existing/child","Value",0,0,0777,value,NULL,NULL,&property)){
		CHECK(false,"create an existing descendant property");goto out;
	}
	caller->aux_role=AUX_ROLE_MANAGER;
	if(ipcbus_path_reserve(manager,path,"reserve-test",&generation)){
		CHECK(false,"reserve the populated subtree");goto out;
	}
	CHECK(!ipcbus_method_owns(method)&&!queued->waiting&&method->dead&&queued->dead,
		"reservation evicts active and queued methods");
	CHECK(channel->entry->ch!=channel&&property->entry->prop!=property,
		"reservation evicts channels and descendant properties");
	CHECK(!old->closed&&ipcbus_method_owns(outside),
		"reservation preserves unrelated names on the same connection");
	CHECK(ipcbus_method_owns(nested_method),"a more specific reservation retains its provider");
	CHECK((method->nbits&IPCBUS_NAME_LOST)&&(queued->nbits&IPCBUS_NAME_LOST),
		"evicted active and queued providers receive name-loss notifications");
	CHECK(!ipcbus_path_bind(manager,owner,path,manager->id,generation),
		"bind the intended replacement provider");
	if(reserve_existing_map_service(caller,owner,"reserve-test")){
		CHECK(false,"map the replacement service bus after binding");goto out;
	}
	caller->aux_role=AUX_ROLE_SERVICE;
	strlcpy(caller->aux_role_unit,"reserve-test",sizeof(caller->aux_role_unit));
	CHECK(!ipcbus_method_create(owner,NULL,path,"Method",0,0,0777,0,NULL,NULL,&replacement),
		"the bound provider can replace an existing registration");
	file*new_bus=file_new();
	if(new_bus){
		new_bus->ops=&ipcbus_bus_ops;
		new_bus->private=ipcbus_conn_get(owner);
		CHECK(!ipcbus_channel_create(new_bus,path,"Event",0777,&new_channel),
			"the bound provider can replace an existing channel");
		file_unref(new_bus);
	}else CHECK(false,"replacement channel fixture allocation");
	ipcbus_msg msg={.type=IPCBUS_MSG_EVENT};
	CHECK(ipcbus_channel_send(channel,&msg)==ENOENT,
		"a revoked channel handle cannot publish through the replacement");
	ipcbus_channel_destroy(channel);
	channel=NULL;
	CHECK(new_channel&&new_channel->entry->ch==new_channel,
		"closing a revoked channel preserves its replacement");
	caller->aux_role=AUX_ROLE_MANAGER;
	CHECK(!ipcbus_path_reserve(manager,path,"reserve-test",&generation)&&
		replacement&&ipcbus_method_owns(replacement)&&new_channel&&new_channel->entry->ch==new_channel,
		"an idempotent reservation preserves its bound provider");
	caller->aux_role=AUX_ROLE_SERVICE;
	ipcbus_method*denied=NULL;
	CHECK(ipcbus_method_create(old,NULL,path,"Late",0,0,0777,0,NULL,NULL,&denied)==EACCES,
		"publication rechecks the reservation at its commit point");
	if(denied)ipcbus_method_destroy(denied);
	ipcbus_conn_shutdown(owner);
	CHECK(new_channel&&ipcbus_channel_send(new_channel,&msg)==ECONNRESET,
		"a closed lifetime connection cannot publish through an old handle");
	caller->aux_role=AUX_ROLE_MANAGER;
	CHECK(!ipcbus_path_reserve(manager,path,"reserve-test",&generation)&&
		replacement&&replacement->dead&&new_channel&&new_channel->entry->ch!=new_channel,
		"reusing an unbound reservation evicts the previous owner's registrations");
out:
	if(nested_method)ipcbus_method_destroy(nested_method);
	if(replacement)ipcbus_method_destroy(replacement);
	if(new_channel)ipcbus_channel_destroy(new_channel);
	if(method)ipcbus_method_destroy(method);
	if(queued)ipcbus_method_destroy(queued);
	if(outside)ipcbus_method_destroy(outside);
	if(channel)ipcbus_channel_destroy(channel);
	if(property)ipcbus_property_destroy(property);
	if(bus)file_unref(bus);
	ipcbus_conn*connections[]={manager,old,owner,nested};
	for(size_t i=0;i<ARRAY_SIZE(connections);i++)if(connections[i]){
		ipcbus_conn_shutdown(connections[i]);
		ipcbus_conn_put(connections[i]);
	}
	caller->aux_role=role;
	strlcpy(caller->aux_role_unit,unit,sizeof(caller->aux_role_unit));
#undef CHECK
	log_info("existing reservation self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(reserve_existing,"reserve-existing","reservation of populated paths",reserve_existing_selftest,SELFTEST_DEFAULT);
