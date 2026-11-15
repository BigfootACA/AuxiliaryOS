/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-controller-test"
#include"../../uefi/domain/domain-private.h"
#include"../../uefi/execution/execution-private.h"
#include"../../uefi/execution/controller-private.h"
#include<kernel/firmware/efi-protocol.h>
#include<kernel/core/log.h>
#include<kernel/task/exec.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static efi_status capture(uintn_t interface,void*context){
	*(uintn_t*)context=interface;
	return EFI_SUCCESS;
}

static bool contains(const uintn_t*handles,size_t count,uintn_t handle){
	for(size_t i=0;i<count;i++)if(handles[i]==handle)return true;
	return false;
}

static void registry_tests(void){
	static const efi_guid protocols[]={
		{0x9FB909BA,0x271C,0x49C4,{0xA0,0xA9,0xFA,0x10,0x84,0xC6,0xE2,0x11}},
		{0x9FB909BB,0x271C,0x49C4,{0xA0,0xA9,0xFA,0x10,0x84,0xC6,0xE2,0x11}},
		{0x9FB909BC,0x271C,0x49C4,{0xA0,0xA9,0xFA,0x10,0x84,0xC6,0xE2,0x11}},
		{0x9FB909BD,0x271C,0x49C4,{0xA0,0xA9,0xFA,0x10,0x84,0xC6,0xE2,0x11}},
	};
	efi_domain*domain=efi_domain_create(6,EFI_EXECUTION_EL0),*foreign=efi_domain_create(4,EFI_EXECUTION_EL0);
	uintn_t controller=0,drivers[2]={0},children[2]={0},output=0,handles[4]={0};
	size_t count=0;
	check(domain&&foreign,"create separate Runtime controller registries");
	if(!domain||!foreign)goto done;
	check(!efi_protocol_install(domain,&controller,&protocols[0],0,true),"create a controller handle");
	check(
		!efi_protocol_install(domain,&controller,&protocols[1],0,true)&&!efi_protocol_install(domain,&controller,&protocols[2],0,true),
		"install distinct controller interfaces for relationship deduplication"
	);
	for(unsigned i=0;i<2;i++){
		check(!efi_protocol_install(domain,&drivers[i],&protocols[0],0,true),"create an agent handle");
		check(!efi_protocol_install(domain,&children[i],&protocols[0],0,true),"create a child handle");
	}
	if(!controller||!drivers[0]||!drivers[1]||!children[0]||!children[1])goto done;
	uint64_t key=efi_protocol_sequence_get(domain);
	check(!efi_protocol_install(domain,&controller,&protocols[3],0,false),"publish another interface on an existing handle");
	check(efi_protocol_handles_after(domain,key,handles,ARRAY_SIZE(handles))==1&&handles[0]==controller,"changed-handle snapshots include new interfaces");
	key=efi_protocol_sequence_get(domain);
	efi_protocol_binding removed={.guid=protocols[3],.interface=0};
	check(!efi_protocol_uninstall_many(domain,controller,&removed,1),"remove an interface while retaining its controller handle");
	check(
		efi_protocol_handles_after(domain,key,handles,ARRAY_SIZE(handles))==1&&handles[0]==controller,
		"interface removal also advances the surviving handle key"
	);
	check(efi_protocol_handle_valid(domain,controller)&&!efi_protocol_handle_valid(foreign,controller),"handle validation is scoped to its Runtime");
	check(
		!efi_protocol_open(domain,controller,&protocols[0],drivers[0],controller,EFI_OPEN_PROTOCOL_BY_DRIVER,capture,&output)&&
		!efi_protocol_open(domain,controller,&protocols[1],drivers[1],controller,EFI_OPEN_PROTOCOL_BY_DRIVER,capture,&output)&&
		!efi_protocol_open(domain,controller,&protocols[2],drivers[0],controller,EFI_OPEN_PROTOCOL_BY_DRIVER,capture,&output),
		"drivers consume multiple interfaces on one controller"
	);
	check(
		!efi_protocol_controller_handles(domain,controller,0,EFI_CONTROLLER_DRIVERS,handles,ARRAY_SIZE(handles),&count)&&
		count==2&&contains(handles,count,drivers[0])&&contains(handles,count,drivers[1]),
		"controller driver snapshots deduplicate agents across interfaces"
	);
	check(
		!efi_protocol_controller_handles(domain,controller,drivers[1],EFI_CONTROLLER_DRIVERS,handles,ARRAY_SIZE(handles),&count)&&
		count==1&&handles[0]==drivers[1],"controller snapshots can select one driver"
	);
	handles[0]=0;
	check(
		efi_protocol_controller_handles(domain,controller,0,EFI_CONTROLLER_DRIVERS,handles,1,&count)==EFI_BUFFER_TOO_SMALL&&count==2&&!handles[0],
		"a short relationship buffer reports the complete required count without partial output"
	);
	check(
		efi_protocol_controller_handles(domain,controller,0,EFI_CONTROLLER_DRIVERS,NULL,0,&count)==EFI_BUFFER_TOO_SMALL&&count==2,
		"size-only controller queries report the unique full count"
	);
	check(
		!efi_protocol_open(domain,controller,&protocols[0],drivers[0],children[0],EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER,capture,&output)&&
		!efi_protocol_open(domain,controller,&protocols[1],drivers[1],children[1],EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER,capture,&output)&&
		!efi_protocol_open(domain,controller,&protocols[2],drivers[0],children[0],EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER,capture,&output),
		"bus drivers publish child relationships across multiple interfaces"
	);
	check(
		!efi_protocol_controller_handles(domain,controller,0,EFI_CONTROLLER_CHILDREN,handles,ARRAY_SIZE(handles),&count)&&
		count==2&&contains(handles,count,children[0])&&contains(handles,count,children[1]),
		"recursive discovery deduplicates all child controllers"
	);
	check(
		!efi_protocol_controller_handles(domain,controller,drivers[0],EFI_CONTROLLER_CHILDREN,handles,ARRAY_SIZE(handles),&count)&&
		count==1&&handles[0]==children[0],"child Stop snapshots include only the selected driver's children"
	);
	check(
		!efi_protocol_exclusive_drivers(domain,controller,&protocols[0],handles,ARRAY_SIZE(handles),&count)&&count==1&&handles[0]==drivers[0],
		"exclusive takeover identifies the managing agent for the requested protocol"
	);
	check(!efi_protocol_close(domain,controller,&protocols[0],drivers[0],controller),"close the incumbent protocol driver");
	check(!efi_protocol_open(domain,controller,&protocols[0],drivers[1],0,EFI_OPEN_PROTOCOL_EXCLUSIVE,capture,&output),"create exclusive ownership");
	check(
		efi_protocol_exclusive_drivers(domain,controller,&protocols[0],handles,ARRAY_SIZE(handles),&count)==EFI_ACCESS_DENIED,
		"an existing exclusive owner cannot be forcibly disconnected"
	);
	efi_protocol_remove_handle(domain,children[0]);
	check(
		!efi_protocol_controller_handles(domain,controller,0,EFI_CONTROLLER_CHILDREN,handles,ARRAY_SIZE(handles),&count)&&
		count==1&&handles[0]==children[1],"removed child handles leave no stale graph edges"
	);
	efi_protocol_remove_handle(domain,drivers[1]);
	check(
		!efi_protocol_controller_handles(domain,controller,0,EFI_CONTROLLER_DRIVERS,handles,ARRAY_SIZE(handles),&count)&&
		count==1&&handles[0]==drivers[0],"removed driver handles leave no stale management rows"
	);
done:
	if(domain)efi_domain_destroy(domain),efi_domain_unref(domain);
	if(foreign)efi_domain_destroy(foreign),efi_domain_unref(foreign);
}

static void parameter_bounds(void){
	size_t capacity=(PAGE_SIZE-EFI_CONTROLLER_CHILD_BUFFER_OFFSET)/sizeof(uintn_t);
	check(efi_controller_child_buffer_fits(capacity),"the controller parameter buffer bounds fit its page");
	check(!efi_controller_child_buffer_fits(capacity+1),"one additional child handle exceeds the parameter buffer");
	check(!efi_controller_child_buffer_fits(SIZE_MAX),"child handle byte counts are checked for arithmetic overflow");
}

#if defined(HAVE_cpu_context_aarch64)
static void management_complete(efi_execution *image, task *owner, cpu_context *context,
				void *data, efi_status status)
{
	(void) image;
	(void) owner;
	(void) context;
	(void) data;
	(void) status;
}

static void management_isolation(void)
{
	efi_domain *domain = efi_domain_create(4, EFI_EXECUTION_EL0);
	efi_domain *foreign = efi_domain_create(4, EFI_EXECUTION_EL0);
	efi_execution *execution = zalloc(sizeof(*execution));
	const efi_guest_call_ops ops = { .complete = management_complete };
	uintn_t args[1] = { 0 };
	task *owner = task_current();
	cpu_context context = {0};
	efi_image_record local = { .domain = domain }, other = { .domain = foreign };

	check(domain && foreign && execution, "create two Runtimes for guest management isolation");
	if (!domain || !foreign || !execution)
		goto done;
	execution->domain = domain;
	execution->call_depth = EFI_IMAGE_CALL_DEPTH;
	check(efi_guest_upcall_begin_arguments(execution, owner, &context, &local, 0,
		args, 1, &ops, NULL) ==
		EFI_OUT_OF_RESOURCES,
		"a same-Runtime guest call observes the call-depth limit");
	check(efi_guest_upcall_begin_arguments(execution, owner, &context, &other, 0,
		args, 1, &ops, NULL) ==
		EFI_INVALID_PARAMETER,
		"a foreign image is rejected before guest-call execution");
	check(efi_guest_upcall_begin_arguments(execution, owner, &context, NULL, 0,
		args, 1, &ops, NULL) ==
		EFI_INVALID_PARAMETER,
		"a missing image is rejected before guest-call execution");
	check(efi_guest_upcall_begin_arguments(execution, NULL, &context, &local, 0,
		args, 1, &ops, NULL) == EFI_INVALID_PARAMETER,
		"a missing guest-call owner is rejected before execution");
done:
	free(execution);
	if (domain) {
		efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	if (foreign) {
		efi_domain_destroy(foreign);
		efi_domain_unref(foreign);
	}
}
#endif

static void native_test(void){
	efi_domain*domain=efi_domain_default_get();
	efi_domain_info before={0},after={0};
	if(domain){
		efi_execution_tables_create(domain);
		efi_domain_query(domain,&before);
	}
	task*child=user_task_create("efi-binding-probe","/efi/binding-parent.efi");
	check(child!=NULL,"create the native DriverBinding regression");
	if(!child){
		if(domain)efi_domain_unref(domain);
		return;
	}
	task*pin=task_get(child);
	int code=-1,r=task_start(child);
	check(!r,"start the native DriverBinding regression");
	if(r)task_free(child);
	else check(!task_join(child,&code)&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,"DriverBinding services pass native UEFI calls");
	task_put(pin);
	check(
		domain&&!efi_domain_query(domain,&after)&&efi_domain_info_used_pages(&before)==efi_domain_info_used_pages(&after),
		"override, mutation and guest upcalls return every Runtime page"
	);
	if(domain)efi_domain_unref(domain);
}

static int efi_controller_selftest(void){
	passed=failed=0;
#if defined(HAVE_cpu_context_aarch64)
	management_isolation();
#endif
	parameter_bounds();
	if(failed)goto done;
	registry_tests();
	file*f=NULL;
	if(!file_open(NULL,&f,"/efi/binding-parent.efi",FILE_ROX)){
		file_unref(f);
		native_test();
	}else log_info("native DriverBinding regression skipped: fixture unavailable");
done:
	log_info("EFI controller self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_controller,"efi-controller","EFI controller binding self test",efi_controller_selftest,SELFTEST_ALLOW_ENODEV);
