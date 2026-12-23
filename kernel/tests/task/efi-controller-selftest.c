/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-controller-test"
#include"../../uefi/domain/domain-private.h"
#include"../../uefi/execution/execution-private.h"
#include"../../uefi/execution/controller-private.h"
#include"../../uefi/providers/call-private.h"
#include<kernel/firmware/efi-protocol.h>
#include<kernel/core/log.h>
#include<kernel/task/exec.h>
#include<kernel/tests/selftest.h>
#include<efi/protocols/driver_supported_efi_version.h>
#include<efi/protocols/device_path.h>
#include<efi/protocols/hii_package_list.h>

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

static void remove_handle_alias_test(void){
	static const efi_guid owner_guid={
		0x9FB909C1,0x271C,0x49C4,{0xA0,0xA9,0xFA,0x10,0x84,0xC6,0xE2,0x11}
	};
	static const efi_guid alias_guid={
		0x9FB909C2,0x271C,0x49C4,{0xA0,0xA9,0xFA,0x10,0x84,0xC6,0xE2,0x11}
	};
	efi_domain*domain=efi_domain_create(4,EFI_EXECUTION_EL0);
	uintn_t owner=0,alias=0,observed=0;
	check(domain!=NULL,"create a remove-handle alias Runtime");
	if(!domain)return;
	check(efi_protocol_install(domain,&owner,&owner_guid,0,true)==EFI_SUCCESS,
		"publish an owned handle for remove-handle alias protection");
	check(efi_protocol_install(domain,&alias,&alias_guid,owner,true)==EFI_SUCCESS,
		"publish a cross-handle interface alias");
	efi_protocol_remove_handle(domain,owner);
	check(efi_protocol_handle_valid(domain,owner)&&
		efi_domain_protect_owned(domain,owner,1,efi_bs_data,VM_READ|VM_WRITE)==EFI_SUCCESS,
		"remove-handle retains owned backing while a cross-handle alias exists");
	check(efi_protocol_lookup(domain,alias,&alias_guid,&observed)==EFI_SUCCESS&&observed==owner,
		"remove-handle leaves the alias entry valid while backing is retained");
	efi_protocol_binding binding={alias_guid,owner};
	(void)efi_protocol_uninstall_many(domain,alias,&binding,1);
	efi_protocol_remove_handle(domain,alias);
	efi_protocol_remove_handle(domain,owner);
	check(efi_domain_protect_owned(domain,owner,1,efi_bs_data,VM_READ|VM_WRITE)==EFI_NOT_FOUND,
		"remove-handle frees backing after the alias is removed");
	check(!efi_domain_destroy(domain),"destroy the remove-handle alias Runtime");
	efi_domain_unref(domain);
}

static void image_detach_alias_test(void){
	static const efi_guid owner_guid={
		0x9FB909C7,0x271C,0x49C4,{0xA0,0xA9,0xFA,0x10,0x84,0xC6,0xE2,0x11}
	};
	static const efi_guid metadata_alias_guid={
		0x9FB909C6,0x271C,0x49C4,{0xA0,0xA9,0xFA,0x10,0x84,0xC6,0xE2,0x11}
	};
	static const efi_guid details_alias_guid={
		0x9FB909C8,0x271C,0x49C4,{0xA0,0xA9,0xFA,0x10,0x84,0xC6,0xE2,0x11}
	};
	static const efi_guid allocation_alias_guid={
		0x9FB909C9,0x271C,0x49C4,{0xA0,0xA9,0xFA,0x10,0x84,0xC6,0xE2,0x11}
	};
	efi_domain*domain=efi_domain_create(4,EFI_EXECUTION_EL0);
	efi_image_record*record=NULL;
	uintn_t metadata=0,details=0,allocation=0,handle=0;
	uintn_t metadata_alias=0,details_alias=0,allocation_alias=0,observed=0;
	check(domain!=NULL,"create image metadata teardown Runtime");
	if(!domain)goto done;
	check(efi_protocol_install(domain,&metadata,&owner_guid,0,true)==EFI_SUCCESS,
		"allocate image metadata handle for production detach teardown");
	if(!metadata)goto done;
	check(efi_domain_allocate_image(domain,efi_loader_code,1,&allocation)==EFI_SUCCESS&&
		allocation,"allocate image code backing for production detach teardown");
	check(efi_domain_allocate_owned(domain,efi_rs_data,1,VM_READ|VM_WRITE,&details)==EFI_SUCCESS&&
		details,"allocate image detail backing for production detach teardown");
	if(!allocation||!details)goto done;
	record=zalloc(sizeof(*record));
	check(record!=NULL,"allocate an image record for production detach teardown");
	if(!record)goto done;
	record->domain=domain;
	record->refs=1;
	record->state=EFI_IMAGE_RESIDENT;
	record->metadata=metadata;
	record->allocation=allocation;
	record->pages=1;
	record->details=details;
	record->detail_pages=1;
	record->hii_resource=allocation;
	record->registered=true;
	mutex_lock_uninterruptible(&domain->lock);
	list_obj_add(&domain->loaded_images,&record->node);
	domain->image_count++;
	mutex_unlock(&domain->lock);
	handle=metadata;
	check(efi_protocol_install(
		domain,&handle,&gEfiLoadedImageProtocolGuid,metadata+8,false
	)==EFI_SUCCESS,"publish the loaded-image protocol before detach");
	efi_loaded_image_protocol loaded={
		.revision=EFI_LOADED_IMAGE_PROTOCOL_REVISION1
	};
	memcpy((void*)mm_phys_to_virt(metadata+8),&loaded,sizeof(loaded));
	efi_device_path end={
		.type=DEVICE_PATH_TYPE_END,
		.sub_type=DEVICE_PATH_SUB_TYPE_END,
		.length=sizeof(end),
	};
	memcpy((void*)mm_phys_to_virt(details),&end,sizeof(end));
	check(efi_protocol_install(
		domain,&handle,&gEfiLoadedImageDevicePathProtocolGuid,details,false
	)==EFI_SUCCESS,"publish the image file path before detach");
	check(efi_protocol_install(
		domain,&handle,&gEfiDevicePathProtocolGuid,details,false
	)==EFI_SUCCESS,"publish the image device path before detach");
	check(efi_protocol_install(
		domain,&handle,&gEfiHiiPackageListProtocolGuid,allocation,false
	)==EFI_SUCCESS,"publish the image HII package list before detach");
	check(efi_protocol_install(
		domain,&metadata_alias,&metadata_alias_guid,metadata,true
	)==EFI_SUCCESS,"publish a cross-handle alias to image metadata");
	check(efi_protocol_install(
		domain,&details_alias,&details_alias_guid,details,true
	)==EFI_SUCCESS,"publish a cross-handle alias to image details");
	check(efi_protocol_install(
		domain,&allocation_alias,&allocation_alias_guid,allocation,true
	)==EFI_SUCCESS,"publish a cross-handle alias to image allocation");
	efi_image_detach(record);
	record=NULL;
	bool metadata_retained=efi_domain_protect_owned(
		domain,metadata,1,efi_bs_data,VM_READ|VM_WRITE
	)==EFI_SUCCESS;
	bool details_retained=efi_domain_protect_owned(
		domain,details,1,efi_rs_data,VM_READ|VM_WRITE
	)==EFI_SUCCESS;
	bool allocation_retained=efi_domain_protect_owned(
		domain,allocation,1,efi_loader_code,VM_READ|VM_WRITE|VM_EXEC
	)==EFI_SUCCESS;
	check(efi_protocol_lookup(domain,metadata_alias,&metadata_alias_guid,&observed)==EFI_SUCCESS&&
		observed==metadata&&metadata_retained&&details_retained&&allocation_retained,
		"image detach retains all backing pages while aliases remain installed");
	loaded=(efi_loaded_image_protocol){0};
	bool loaded_valid=efi_protocol_lookup(
		domain,handle,&gEfiLoadedImageProtocolGuid,&observed
	)==EFI_SUCCESS&&observed==metadata+8;
	if(loaded_valid&&metadata_retained)memcpy(
		&loaded,(void*)mm_phys_to_virt(observed),sizeof(loaded)
	);
	uintn_t path_interface=0,hii_interface=0;
	bool paths_valid=efi_protocol_lookup(
		domain,handle,&gEfiDevicePathProtocolGuid,&path_interface
	)==EFI_SUCCESS&&path_interface==details&&efi_protocol_lookup(
		domain,handle,&gEfiHiiPackageListProtocolGuid,&hii_interface
	)==EFI_SUCCESS&&hii_interface==allocation;
	check(loaded_valid&&metadata_retained&&paths_valid&&
		loaded.revision==EFI_LOADED_IMAGE_PROTOCOL_REVISION1,
		"image metadata keeps DevicePath and HII interfaces readable");
	(void)efi_protocol_remove_handle(domain,details_alias);
	(void)efi_protocol_remove_handle(domain,allocation_alias);
	check(efi_domain_protect_owned(domain,details,1,efi_rs_data,VM_READ|VM_WRITE)==EFI_SUCCESS&&
		efi_domain_protect_owned(domain,allocation,1,efi_loader_code,VM_READ|VM_WRITE|VM_EXEC)==EFI_SUCCESS,
		"image details and allocation remain while the metadata handle publishes them");
	(void)efi_protocol_remove_handle(domain,metadata_alias);
	(void)efi_protocol_remove_handle(domain,metadata);
	check(efi_domain_protect_owned(domain,metadata,1,efi_bs_data,VM_READ|VM_WRITE)==EFI_NOT_FOUND&&
		efi_domain_protect_owned(domain,details,1,efi_rs_data,VM_READ|VM_WRITE)==EFI_NOT_FOUND&&
		efi_domain_protect_owned(domain,allocation,1,efi_loader_code,VM_READ|VM_WRITE|VM_EXEC)==EFI_NOT_FOUND,
		"image backing pages retire after every published alias is removed");
done:
	if(record){
		mutex_lock_uninterruptible(&domain->lock);
		if(record->registered){
			list_obj_strip(&domain->loaded_images,&record->node);
			domain->image_count--;
		}
		mutex_unlock(&domain->lock);
		efi_image_unref(record);
	}
	if(metadata_alias)efi_protocol_remove_handle(domain,metadata_alias);
	if(details_alias)efi_protocol_remove_handle(domain,details_alias);
	if(allocation_alias)efi_protocol_remove_handle(domain,allocation_alias);
	if(handle)efi_protocol_remove_handle(domain,handle);
	if(metadata)efi_protocol_remove_handle(domain,metadata);
	if(details)efi_protocol_free_owned_guarded(domain,details,1);
	if(allocation)efi_protocol_free_owned_guarded(domain,allocation,1);
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
}

static void remove_binding_alias_test(void){
	static const efi_guid owner_guid={0x9FB909C5,0x271C,0x49C4,{0xA0,0xA9,0xFA,0x10,0x84,0xC6,0xE2,0x11}};
	static const efi_guid alias_guid={0x9FB909C6,0x271C,0x49C4,{0xA0,0xA9,0xFA,0x10,0x84,0xC6,0xE2,0x11}};
	efi_domain*domain=efi_domain_create(4,EFI_EXECUTION_EL0);
	uintn_t owner=0,alias=0;
	check(domain!=NULL,"create a remove-binding alias Runtime");
	if(!domain)return;
	check(efi_protocol_install(domain,&owner,&owner_guid,0,true)==EFI_SUCCESS&&
		efi_protocol_install(domain,&alias,&alias_guid,owner,true)==EFI_SUCCESS,
		"publish an interface inside another handle's page");
	efi_protocol_binding pair={owner_guid,0},alias_pair={alias_guid,owner};
	check(efi_protocol_remove_binding(domain,owner,&pair)==EFI_SUCCESS&&
		!efi_protocol_handle_valid(domain,owner),
		"removing a binding succeeds while its handle page waits for an alias");
	check(efi_domain_protect_owned(domain,owner,1,efi_bs_data,VM_READ|VM_WRITE)==EFI_SUCCESS,
		"the aliased handle page stays allocated");
	check(efi_protocol_remove_binding(domain,alias,&alias_pair)==EFI_SUCCESS&&
		efi_domain_protect_owned(domain,owner,1,efi_bs_data,VM_READ|VM_WRITE)==EFI_NOT_FOUND,
		"removing the alias frees the waiting handle page");
	check(!efi_domain_destroy(domain),"destroy the remove-binding alias Runtime");
	efi_domain_unref(domain);
}

static void retired_alias_install_test(void){
	static const efi_guid owner_guid={0x9FB909C3,0x271C,0x49C4,{0xA0,0xA9,0xFA,0x10,0x84,0xC6,0xE2,0x11}};
	static const efi_guid alias_guid={0x9FB909C4,0x271C,0x49C4,{0xA0,0xA9,0xFA,0x10,0x84,0xC6,0xE2,0x11}};
	efi_domain*domain=efi_domain_create(4,EFI_EXECUTION_EL0);
	uintn_t backing=0,holder=0,alias=0;
	check(domain&&efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&backing)==EFI_SUCCESS,
		"create a backing page for the retirement race fixture");
	if(!domain||!backing)goto done;
	check(efi_protocol_install(domain,&holder,&owner_guid,0,true)==EFI_SUCCESS,
		"create a holder handle beside the retiring page");
	check(efi_protocol_install(domain,&holder,&alias_guid,backing,true)==EFI_SUCCESS,
		"install the guarded binding that owns the retiring interface");
	efi_protocol_binding pair={alias_guid,backing};
	check(efi_protocol_uninstall_many_guarded(domain,holder,&pair,1,backing,1)==EFI_SUCCESS,
		"publish a retirement barrier before the guarded backing free");
	check(efi_protocol_install(domain,&alias,&alias_guid,backing,true)==EFI_ACCESS_DENIED,
		"reject an alias installed during the guarded check/free window");
	check(efi_protocol_free_owned_guarded(domain,backing,1)==EFI_SUCCESS&&
		efi_domain_protect_owned(domain,backing,1,efi_bs_data,VM_READ|VM_WRITE)==EFI_NOT_FOUND,
		"release the retired backing after the blocked alias attempt");
done:
	if(alias)efi_protocol_remove_handle(domain,alias);
	if(holder)efi_protocol_remove_handle(domain,holder);
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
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

static void supported_version_runtime_isolation(void){
	efi_domain*domain=efi_domain_create(4,EFI_EXECUTION_EL0),*foreign=efi_domain_create(4,EFI_EXECUTION_EL0);
	uintn_t handle=0,interface=0;
	check(domain&&foreign,"create independent Supported EFI Version registries");
	if(!domain||!foreign)goto done;
	check(
		!efi_protocol_install(domain,&handle,&gEfiDriverSupportedEfiVersionProtocolGuid,0,true),
		"publish Supported EFI Version on one Runtime image handle"
	);
	check(
		efi_protocol_first(domain,&gEfiDriverSupportedEfiVersionProtocolGuid,&interface)==EFI_SUCCESS,
		"the declaring Runtime can locate its Supported EFI Version"
	);
	check(
		efi_protocol_first(foreign,&gEfiDriverSupportedEfiVersionProtocolGuid,&interface)==EFI_NOT_FOUND,
		"another Runtime cannot observe the Supported EFI Version"
	);
	efi_protocol_remove_handle(domain,handle);
	check(
		efi_protocol_first(domain,&gEfiDriverSupportedEfiVersionProtocolGuid,&interface)==EFI_NOT_FOUND,
		"removing an image handle removes its Supported EFI Version"
	);
done:
	if(domain)efi_domain_destroy(domain),efi_domain_unref(domain);
	if(foreign)efi_domain_destroy(foreign),efi_domain_unref(foreign);
}

static void binding_snapshot_tests(void){
	efi_domain*domain=efi_domain_create(4,EFI_EXECUTION_EL0);
	efi_controller_operation*operation=zalloc(sizeof(*operation));
	uintn_t first=0,second=0,unrelated=0;
	static const efi_guid other={0x9FB909BE,0x271C,0x49C4,{0xA0,0xA9,0xFA,0x10,0x84,0xC6,0xE2,0x11}};
	check(domain&&operation,"create binding snapshot fixture");
	if(!domain||!operation)goto out;
	operation->domain=domain;
	check(!efi_protocol_install(domain,&first,&gEfiDriverBindingProtocolGuid,0,true),"install first binding");
	check(!efi_controller_candidates_load(operation),"capture binding snapshot");
	check(!efi_protocol_install(domain,&unrelated,&other,0,true)&&!efi_controller_candidates_added(operation),
		"unrelated protocol mutation does not restart binding selection");
	efi_protocol_remove_handle(domain,first);
	check(!efi_protocol_install(domain,&second,&gEfiDriverBindingProtocolGuid,0,true),"replace binding at the same count");
	check(efi_controller_candidates_added(operation),"same-count binding replacement refreshes candidates");
	check(!efi_controller_candidates_load(operation),"capture replacement binding snapshot");
	check(!efi_protocol_modify(domain,second,&gEfiDriverBindingProtocolGuid,0,0,false),
		"reinstall binding on the same handle");
	check(efi_controller_candidates_added(operation),"same-handle binding reinstall refreshes candidates");
out:
	if(operation){efi_controller_candidates_clear(operation);free(operation);}
	if(domain){efi_domain_destroy(domain);efi_domain_unref(domain);}
}

static void parameter_bounds(void){
	size_t capacity=(PAGE_SIZE-EFI_CONTROLLER_CHILD_BUFFER_OFFSET)/sizeof(uintn_t);
	check(efi_controller_child_buffer_fits(capacity),"the controller parameter buffer bounds fit its page");
	check(!efi_controller_child_buffer_fits(capacity+1),"one additional child handle exceeds the parameter buffer");
	check(!efi_controller_child_buffer_fits(SIZE_MAX),"child handle byte counts are checked for arithmetic overflow");
}

#if defined(HAVE_cpu_context_aarch64)
typedef struct r3_provider_fixture{
	efi_domain*domain;
	unsigned destroyed;
	unsigned completed;
	unsigned destroyed_during_complete;
	bool cleared;
}r3_provider_fixture;

static void r3_provider_destroy(efi_domain*domain,void*state){
	(void)domain;
	r3_provider_fixture*fixture=state;
	fixture->destroyed++;
}

static unsigned r3_provider_argument_count(unsigned method){
	return method?0:1;
}

static efi_status r3_provider_invoke(
	efi_domain*domain,void*state,unsigned method,const uint64_t*args
){
	(void)domain;
	(void)state;
	(void)method;
	(void)args;
	return EFI_SUCCESS;
}

static const efi_provider_ops r3_provider_ops={
	.type=EFI_PROVIDER_FILESYSTEM,
	.destroy=r3_provider_destroy,
	.argument_count=r3_provider_argument_count,
	.invoke=r3_provider_invoke,
};

static void r3_provider_complete(
	efi_execution*image,task*owner,cpu_context*context,void*data,efi_status status
){
	(void)image;
	(void)owner;
	(void)context;
	(void)status;
	r3_provider_fixture*fixture=data;
	fixture->completed++;
	if(!fixture->cleared){
		fixture->cleared=true;
		efi_providers_clear(fixture->domain);
		fixture->destroyed_during_complete=fixture->destroyed;
	}
}

static const efi_guest_call_ops r3_provider_call_ops={
	.complete=r3_provider_complete,
};

static void r3_noop_complete(
	efi_execution*image,task*owner,cpu_context*context,void*data,efi_status status
){
	(void)image;
	(void)owner;
	(void)context;
	(void)data;
	(void)status;
}

static const efi_guest_call_ops r3_noop_call_ops={.complete=r3_noop_complete};

static bool r3_finish_guest_call(
	efi_execution*execution,task*owner,cpu_context*context,efi_status status
){
	context->arm64.x0=status;
	context->arm64.elr=efi_stub_address(
		execution->domain,EFI_SVC_IMAGE_CALL_RETURN
	)+2*sizeof(uint32_t);
	return efi_service_image(
		execution,owner,EFI_SVC_IMAGE_CALL_RETURN,context
	);
}

static void provider_callback_lifetime_test(void){
	efi_domain*domain=efi_domain_create(5,EFI_EXECUTION_EL0);
	efi_execution*execution=zalloc(sizeof(*execution));
	efi_provider_instance*instance=zalloc(sizeof(*instance));
	r3_provider_fixture fixture={.domain=domain};
	efi_image_record record={.domain=domain,.refs=1,.state=EFI_IMAGE_RESIDENT};
	uintn_t stubs=0,args[1]={0};
	task*owner=task_current();
	cpu_context context={0};
	efi_status status=EFI_ABORTED;
	check(domain&&execution&&instance&&(!domain||!efi_execution_tables_create(domain)),
		"create provider callback lifetime fixture");
	if(!domain||!execution||!instance)goto done;
	check(efi_provider_stubs_create(domain,EFI_PROVIDER_FILESYSTEM,1,&stubs)==EFI_SUCCESS,
		"create a provider stub for the guest callback lifetime fixture");
	if(!stubs)goto done;
	instance->ops=&r3_provider_ops;
	instance->state=&fixture;
	instance->ready=true;
	instance->calls_wait=(wait_queue)wait_queue_initiator("r3-provider-calls");
	mutex_init(&instance->call_lock,"r3-provider-call");
	mutex_lock_uninterruptible(&domain->provider_lock);
	list_obj_insert(&domain->providers,&instance->node);
	mutex_unlock(&domain->provider_lock);
	instance=NULL;
	execution->domain=domain;
	status=efi_guest_upcall_begin_arguments(
		execution,owner,&context,&record,stubs,args,1,&r3_provider_call_ops,&fixture
	);
	check(status==EFI_SUCCESS,"provider stub enters the real guest callback path");
	if(status==EFI_SUCCESS){
		check(r3_finish_guest_call(execution,owner,&context,EFI_SUCCESS),
			"provider stub guest callback returns through the image service");
		check(fixture.completed==1&&fixture.destroyed_during_complete==0&&
			fixture.destroyed==1,
			"provider teardown waits until callback completion releases its stub lease");
	}
	done:
	if(instance){
		mutex_lock_uninterruptible(&domain->provider_lock);
		list_obj_strip(&domain->providers,&instance->node);
		mutex_unlock(&domain->provider_lock);
		free(instance);
	}
	if(execution){
		efi_execution_images_release(execution);
		free(execution);
	}
	if(stubs)(void)efi_domain_free_owned(domain,stubs,1);
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
}

static void stall_callback_bounds_test(void){
	efi_domain*domain=efi_domain_create(4,EFI_EXECUTION_EL0);
	efi_execution*execution=zalloc(sizeof(*execution));
	efi_image_record record={.domain=domain,.refs=1,.state=EFI_IMAGE_RESIDENT};
	task*owner=task_current();
	cpu_context context={0};
	uintn_t args[2]={1,2};
	uintn_t stall=0;
	check(domain&&execution&&(!domain||!efi_execution_tables_create(domain)),
		"create Stall callback bounds fixture");
	if(!domain||!execution)goto done;
	execution->domain=domain;
	stall=efi_stub_address(domain,EFI_SVC_STALL);
	check(efi_guest_upcall_begin_arguments(
		execution,owner,&context,&record,stall,args,1,&r3_noop_call_ops,NULL
	)==EFI_SUCCESS,"exact Runtime Stall stub enters a guest callback");
	if(execution->call_depth)
		check(r3_finish_guest_call(execution,owner,&context,EFI_SUCCESS),
			"exact Runtime Stall callback completes normally");
	check(efi_guest_upcall_begin_arguments(
		execution,owner,&context,&record,stall,args,2,&r3_noop_call_ops,NULL
	)==EFI_INVALID_PARAMETER,"Stall stub with the wrong arity is rejected");
	check(efi_guest_upcall_begin_arguments(
		execution,owner,&context,&record,stall+16,args,1,&r3_noop_call_ops,NULL
	)==EFI_INVALID_PARAMETER,"a non-exact Stall address is rejected");
done:
	if(execution){
		efi_execution_images_release(execution);
		free(execution);
	}
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
}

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

static void management_cross_image(void)
{
	efi_domain *domain = efi_domain_create(4, EFI_EXECUTION_EL0);
	efi_domain *foreign = efi_domain_create(4, EFI_EXECUTION_EL0);
	efi_execution *execution = zalloc(sizeof(*execution));
	efi_image_record producer = { .domain = domain, .refs = 1, .state = EFI_IMAGE_RESIDENT };
	efi_image_record code = { .domain = domain, .refs = 1, .state = EFI_IMAGE_RESIDENT };
	efi_image_record other = { .domain = foreign, .refs = 1, .state = EFI_IMAGE_RESIDENT };
	const efi_guest_call_ops ops = { .complete = management_complete };
	uintn_t address = 0, args[1] = { 0 };
	task *owner = task_current();
	cpu_context context = {0};
	bool registered = false;

	check(domain && foreign && execution, "create management callback Runtime fixtures");
	if (!domain || !foreign || !execution) goto out;
	if (efi_domain_allocate_owned(domain, efi_bs_code, 1, VM_READ | VM_EXEC, &address)) goto out;
	code.allocation = code.base = address;
	code.pages = 1;
	mutex_lock_uninterruptible(&domain->lock);
	list_obj_add(&domain->loaded_images, &code.node);
	mutex_unlock(&domain->lock);
	registered = true;
	execution->domain = domain;
	check(efi_guest_upcall_begin_arguments(execution, owner, &context, &other, address,
		args, 1, &ops, NULL) == EFI_INVALID_PARAMETER && !other.calls && !code.calls,
		"foreign producer cannot invoke local callback code");
	code.state = EFI_IMAGE_UNLOADING;
	check(efi_guest_upcall_begin_arguments(execution, owner, &context, &producer, address,
		args, 1, &ops, NULL) == EFI_ACCESS_DENIED && !producer.calls && !code.calls,
		"unloading callback image rejects the upcall without a producer pin leak");
	code.state = EFI_IMAGE_RESIDENT;
	efi_status status = efi_guest_upcall_begin_arguments(execution, owner, &context, &producer,
		address, args, 1, &ops, NULL);
	check(status == EFI_SUCCESS, "same-Runtime producer can use another image's callback");
	if (status == EFI_SUCCESS) {
		check(producer.calls == 1 && code.calls == 1, "cross-image upcall pins producer and callback code");
		efi_execution *attempt = zalloc(sizeof(*attempt));
		if (attempt) {
			attempt->domain = domain;
			attempt->tpl = TPL_APPLICATION;
			producer.metadata = address + 4;
			code.metadata = address + 8;
			mutex_lock_uninterruptible(&domain->lock);
			list_obj_add(&domain->loaded_images, &producer.node);
			mutex_unlock(&domain->lock);
			context.arm64.x0 = code.metadata;
			(void)efi_service_image(attempt, owner, EFI_SVC_UNLOAD_IMAGE, &context);
			bool code_blocked = context.arm64.x0 == EFI_ACCESS_DENIED;
			context.arm64.x0 = producer.metadata;
			(void)efi_service_image(attempt, owner, EFI_SVC_UNLOAD_IMAGE, &context);
			check(code_blocked && context.arm64.x0 == EFI_ACCESS_DENIED,
				"unload refuses both images during a cross-image upcall");
			mutex_lock_uninterruptible(&domain->lock);
			list_obj_strip(&domain->loaded_images, &producer.node);
			mutex_unlock(&domain->lock);
			free(attempt);
		} else check(false, "allocate concurrent unload fixture");
		efi_guest_restore(execution, owner, &context, &execution->calls[0].guest);
		efi_execution_images_release(execution);
		check(!producer.calls && !code.calls, "upcall teardown releases both image pins");
		uintn_t thunk=0;
		status=efi_domain_allocate_owned(domain,efi_bs_code,1,VM_READ|VM_EXEC,&thunk);
		check(status==EFI_SUCCESS,"allocate an executable callback thunk without an image owner");
		if(status==EFI_SUCCESS){
			status=efi_guest_upcall_begin_arguments(execution,owner,&context,&producer,
				thunk,args,1,&ops,NULL);
			check(status==EFI_SUCCESS&&producer.calls==1,
				"an unowned executable guest thunk is accepted and pins only its callback record");
			if(status==EFI_SUCCESS){
				efi_guest_restore(execution,owner,&context,&execution->calls[0].guest);
				efi_execution_images_release(execution);
			}
			(void)efi_domain_free_owned(domain,thunk,1);
		}
	}
out:
	if (registered) {
		mutex_lock_uninterruptible(&domain->lock);
		list_obj_strip(&domain->loaded_images, &code.node);
		mutex_unlock(&domain->lock);
	}
	if (address) (void)efi_domain_free_owned(domain, address, 1);
	free(execution);
	if (domain) { efi_domain_destroy(domain); efi_domain_unref(domain); }
	if (foreign) { efi_domain_destroy(foreign); efi_domain_unref(foreign); }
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
	remove_handle_alias_test();
	remove_binding_alias_test();
	image_detach_alias_test();
	retired_alias_install_test();
#if defined(HAVE_cpu_context_aarch64)
	provider_callback_lifetime_test();
	stall_callback_bounds_test();
	management_isolation();
	management_cross_image();
#endif
	parameter_bounds();
	if(failed)goto done;
	registry_tests();
	supported_version_runtime_isolation();
	binding_snapshot_tests();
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
