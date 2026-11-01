/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-image-test"
#include"../../uefi/execution/execution-private.h"
#include"../../uefi/providers/provider-private.h"
#include<kernel/tests/selftest.h>
#include<efi/guids/debug_image_info.h>

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static int load_fixture(efi_domain*domain,file*f,const pe_image*pe,efi_image_record**record){
	size_t size=0;
	CHKRET(file_get_size(f,&size));
	pe_reader reader={.read=efi_image_file_read,.context=f,.size=size};
	int r=efi_image_materialize(domain,&reader,pe,0,record);
	if(!r)r=efi_image_publish(*record,NULL,0,NULL,0);
	return r;
}

static void debug_table_tests(file*source,const pe_image*pe){
	efi_domain*domain=efi_domain_create(8,EFI_EXECUTION_EL0);
	efi_image_record*records[4]={0};
	if(!domain)return;
	if(efi_execution_tables_create(domain))goto done;
	for(size_t index=0;index<3;index++)if(load_fixture(domain,source,pe,&records[index]))goto done;
	efi_debug_image_info_table_header*table=(void*)mm_phys_to_virt(domain->debug_image_table);
	check(table->table_size==3&&(table->update_status&EFI_DEBUG_IMAGE_INFO_TABLE_MODIFIED)&&
		!(table->update_status&EFI_DEBUG_IMAGE_INFO_UPDATE_IN_PROGRESS),"three loaded images publish completed debug records");
	efi_image_detach(records[1]);
	efi_image_unref(records[1]);
	records[1]=NULL;
	check(table->table_size==2,"unloading a middle image removes its debug record");
	if(load_fixture(domain,source,pe,&records[3]))goto done;
	efi_debug_image_info*entries=(void*)mm_phys_to_virt(table->efi_debug_image_info_table);
	bool valid=table->table_size==3;
	for(size_t index=0;valid&&index<table->table_size;index++){
		efi_debug_image_info_normal*normal=(void*)mm_phys_to_virt(entries[index].normal_image);
		uintn_t interface=0;
		valid=normal->image_info_type==EFI_DEBUG_IMAGE_INFO_TYPE_NORMAL&&
			efi_protocol_lookup(domain,normal->image_handle,&gEfiLoadedImageProtocolGuid,&interface)==EFI_SUCCESS&&
			interface==normal->loaded_image_protocol_instance&&interface!=normal->image_handle;
		for(size_t prior=0;valid&&prior<index;prior++)valid=entries[prior].normal_image!=entries[index].normal_image;
	}
	check(valid,"load after middle removal keeps unique records and exact HandleProtocol interfaces");
done:
	for(size_t index=0;index<ARRAY_SIZE(records);index++)if(records[index])
		efi_image_detach(records[index]),efi_image_unref(records[index]);
	if(domain->debug_image_table){
		efi_debug_image_info_table_header*table=(void*)mm_phys_to_virt(domain->debug_image_table);
		check(!table->table_size&&!(table->update_status&EFI_DEBUG_IMAGE_INFO_UPDATE_IN_PROGRESS),
			"image cleanup leaves no stale debug records or update-in-progress flag");
	}
	efi_domain_destroy(domain);
	efi_domain_unref(domain);
}

typedef struct image_map_check{
	uintn_t start;
	uintn_t end;
	efi_memory_type type;
	bool covered;
}image_map_check;

static int image_map_emit(const efi_memory_descriptor*descriptor,size_t index,void*data){
	(void)index;
	image_map_check*check=data;
	uintn_t start=descriptor->physical_start.uintn,end=start+descriptor->pages*PAGE_SIZE;
	if(start>check->start||end<check->end)return 0;
	uint64_t restrictive=EFI_MEMORY_RO|EFI_MEMORY_XP|EFI_MEMORY_RP;
	check->covered=descriptor->type==check->type&&!(descriptor->attribute&restrictive);
	return 0;
}

static void image_map_test(efi_domain*domain,efi_image_record*record,const pe_image*pe){
	image_map_check result={record->base,record->base+pe->size,efi_loader_code,false};
	size_t count=0;
	uintn_t key=0;
	check(
		efi_domain_walk_memory_map(domain,image_map_emit,&result,&count,&key)==EFI_SUCCESS&&result.covered,
		"one explicit Code memory-map descriptor spans the complete image including BSS"
	);
	check(efi_domain_free_pages(domain,record->allocation,record->pages)==EFI_NOT_FOUND,"AllocatePages free cannot release image ownership");
	check(efi_domain_free_pool(domain,record->allocation)==EFI_INVALID_PARAMETER,"AllocatePool free cannot release image ownership");
	check(
		efi_domain_protect_owned(domain,record->base,1,efi_loader_data,VM_READ)==EFI_INVALID_PARAMETER,
		"per-section protection cannot rewrite the explicit whole-image allocation type"
	);
	for(size_t i=0;i<pe->section_count;i++){
		const pe_section_header*section=pe->sections+i;
		uintn_t address=record->base+section->virtual_address;
		if(section->flags&PE_SCN_MEM_EXECUTE&&!(section->flags&PE_SCN_MEM_WRITE))check(
			efi_provider_user_range(domain->mm,address,1,VM_READ|VM_EXEC)&&!efi_provider_user_range(domain->mm,address,1,VM_WRITE),
			"Code descriptor does not weaken actual read-only executable section PTEs"
		);
		if(section->flags&PE_SCN_MEM_WRITE&&!(section->flags&PE_SCN_MEM_EXECUTE))check(
			efi_provider_user_range(domain->mm,address,1,VM_READ|VM_WRITE)&&!efi_provider_user_range(domain->mm,address,1,VM_EXEC),
			"whole-image Code type does not make writable data sections executable"
		);
	}
}

static void lifecycle_tests(file*f,const pe_image*pe){
	efi_domain*domain=efi_domain_create(8,EFI_EXECUTION_EL0);
	efi_domain*other=efi_domain_create(4,EFI_EXECUTION_EL0);
	efi_image_record*record=NULL,*pin=NULL,*lookup=NULL;
	efi_domain_info before={0},loaded={0},after={0};
	uintn_t handle=0,event=0,unrelated=0;
	check(domain&&other,"create separate domains for loaded image ownership");
	if(!domain||!other)goto done;
	check(!efi_execution_tables_create(domain),"create service tables before materializing images");
	check(!efi_domain_query(domain,&before),"query the image allocation baseline");
	check(!load_fixture(domain,f,pe,&record),"materialize and publish a loaded PE image");
	if(!record||!record->registered)goto done;
	image_map_test(domain,record,pe);
	handle=record->metadata;
	check(domain->image_count==1&&!domain->active,"loaded images have independent lifetime from execution threads");
	check(
		!efi_domain_query(domain,&loaded)&&efi_domain_info_used_pages(&loaded)>efi_domain_info_used_pages(&before),
		"the loaded image owns physical pages"
	);
	check(!efi_image_find_get(other,handle),"image handles cannot cross Runtime boundaries");
	check(!efi_image_callback_get(domain,handle),"unstarted images cannot acquire a guest callback pin");
	lookup=efi_image_find_get(domain,handle);
	check(lookup==record,"a loaded handle resolves to the registered image");
	efi_image_unref(lookup);
	lookup=NULL;
	efi_image_unref(record);
	record=efi_image_find_get(domain,handle);
	check(record!=NULL,"the registry keeps image backing after the loader releases its reference");
	if(!record)goto done;
	mutex_lock_uninterruptible(&domain->lock);
	efi_image_state_set(record,EFI_IMAGE_RESIDENT);
	mutex_unlock(&domain->lock);
	pin=efi_image_callback_get(domain,handle);
	check(pin==record&&record->calls==1,"resident callbacks pin the image separately from thread lifetime");
	check(!efi_event_create(domain,0,0,0,0,&event),"create an event owned by the loaded image");
	check(!efi_event_create(domain,0,0,0,0,&unrelated),"create an unrelated Runtime event");
	efi_event_image(domain,event,record);
	efi_event_creator(domain,event,(uintn_t)&record);
	efi_events_reassign_owner(domain,(uintn_t)&record,0);
	check(!efi_event_signal(domain,event)&&!efi_event_check(domain,event),"events survive releasing their creator execution");
	efi_image_detach(record);
	check(!domain->image_count&&!efi_image_find_get(domain,handle),"detachment atomically removes image lookup and accounting");
	uintn_t interface=0;
	check(efi_protocol_lookup(domain,handle,&gEfiLoadedImageProtocolGuid,&interface)==EFI_INVALID_PARAMETER,"detachment removes LoadedImage");
	check(efi_event_validate(domain,event)==EFI_INVALID_PARAMETER,"unloading removes the image's event handles");
	check(!efi_event_validate(domain,unrelated),"unloading preserves unrelated Runtime events");
	efi_domain_query(domain,&after);
	check(efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&loaded)+1,"a live callback pin retains detached image pages");
	efi_image_unref(record);
	record=NULL;
	efi_image_call_put(pin);
	pin=NULL;
	check(
		!efi_domain_query(domain,&after)&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before)+1,
		"the final pin releases image pages exactly once"
	);
	efi_event_close(domain,unrelated);
	unrelated=0;
	check(
		!efi_domain_query(domain,&after)&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before),
		"loaded image and event cleanup return all owned pages"
	);
	check(!load_fixture(domain,f,pe,&record),"load another image for Runtime teardown");
	if(record){
		check(!efi_domain_destroy(domain),"Runtime destruction cleans unstarted and resident image registries");
		check(!domain->image_count&&!domain->loaded_images,"Runtime teardown leaves no stale loaded image entries");
	}
done:
	if(unrelated)efi_event_close(domain,unrelated);
	if(record)efi_image_detach(record),efi_image_unref(record);
	if(pin)efi_image_call_put(pin);
	if(other)efi_domain_destroy(other),efi_domain_unref(other);
	if(domain)efi_domain_destroy(domain),efi_domain_unref(domain);
}

static void notification_lifetime_tests(file*f,const pe_image*pe){
	efi_domain*domain=efi_domain_create(8,EFI_EXECUTION_EL0);
	efi_image_record*record=NULL,*replacement=NULL;
	efi_event_notification notification={0};
	efi_domain_info before={0},after={0};
	uintn_t event=0,handle=0,owner=(uintn_t)&notification;
	check(domain!=NULL,"create a Runtime for image notification/unload races");
	if(!domain)return;
	efi_execution_tables_create(domain);
	efi_domain_query(domain,&before);
	check(!load_fixture(domain,f,pe,&record),"load an image for notification lifetime checks");
	if(!record||!record->registered)goto done;
	handle=record->metadata;
	check(!efi_event_create(domain,EVT_NOTIFY_SIGNAL,TPL_CALLBACK,(uintn_t)&notification_lifetime_tests,0,&event),"create a resident notification");
	if(!event)goto done;
	efi_event_image(domain,event,record);
	mutex_lock_uninterruptible(&domain->lock);
	efi_image_state_set(record,EFI_IMAGE_UNLOADING);
	mutex_unlock(&domain->lock);
	check(!efi_event_signal(domain,event)&&!efi_event_take(domain,owner,&notification),"an unloading image keeps notifications pending");
	mutex_lock_uninterruptible(&domain->lock);
	efi_image_state_set(record,EFI_IMAGE_RESIDENT);
	mutex_unlock(&domain->lock);
	check(
		efi_event_take(domain,owner,&notification)&&notification.image_record==record&&record->calls==1,
		"returning to residency dispatches the preserved notification with an atomic image pin"
	);
	if(!notification.event)goto done;
	check(efi_domain_destroy(domain)==EBUSY,"a dequeued image callback prevents Runtime teardown");
	efi_image_detach(record);
	efi_image_unref(record);
	record=NULL;
	check(!efi_image_callback_pin(notification.image_record),"a detached image cannot acquire another callback pin");
	check(
		!load_fixture(domain,f,pe,&replacement)&&replacement->metadata!=handle,
		"a running notification prevents reuse of its detached image's physical handle"
	);
	if(replacement)efi_image_detach(replacement),efi_image_unref(replacement),replacement=NULL;
	efi_event_complete(domain,notification.event);
	notification.event=NULL;
	check(
		!efi_domain_query(domain,&after)&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before),
		"callback completion releases detached image and event backing"
	);
done:
	if(notification.event)efi_event_complete(domain,notification.event);
	efi_event_dispatch_idle(domain,owner);
	if(record)efi_image_detach(record),efi_image_unref(record);
	if(replacement)efi_image_detach(replacement),efi_image_unref(replacement);
	if(event)efi_event_close(domain,event);
	efi_domain_destroy(domain);
	efi_domain_unref(domain);
}

static void allocation_failure_tests(file*f,const pe_image*pe){
	efi_domain*domain=efi_domain_create(7,EFI_EXECUTION_EL0);
	efi_image_record**images=NULL;
	efi_domain_info before={0},after={0};
	size_t count=0;
	bool exhausted=false;
	check(domain!=NULL,"create a bounded Runtime for image allocation failures");
	if(!domain)return;
	images=zalloc((EFI_IMAGE_LIMIT+1)*sizeof(*images));
	check(images!=NULL,"allocate bounded image-failure bookkeeping outside the kernel stack");
	if(!images)goto done;
	efi_execution_tables_create(domain);
	efi_domain_query(domain,&before);
	for(;count<=EFI_IMAGE_LIMIT;count++){
		int r=load_fixture(domain,f,pe,&images[count]);
		if(r){
			exhausted=r==ENOMEM;
			count++;
			break;
		}
	}
	check(exhausted,"image loading reports resource exhaustion without corrupting the Runtime");
	for(size_t i=0;i<count;i++)if(images[i])efi_image_detach(images[i]),efi_image_unref(images[i]);
	check(!domain->image_count,"failed and successful load cleanup leave no registry entries");
	check(
		!efi_domain_query(domain,&after)&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before),
		"partial image construction releases every physical allocation"
	);
done:
	free(images);
	efi_domain_destroy(domain);
	efi_domain_unref(domain);
}

static void native_test(const char*path){
	task*child=user_task_create("efi-image-probe",path);
	check(child!=NULL,"create the parent/child image-services native regression");
	if(!child)return;
	task*pin=task_get(child);
	int r=task_start(child),code=-1;
	check(!r,"start the image-services native regression");
	if(r)task_free(child);
	else check(!task_join(child,&code)&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,"image services pass the native UEFI probe");
	task_put(pin);
}

static int efi_image_selftest(void){
	file*f=NULL;
	pe_image pe={0};
	size_t size=0;
	if(file_open(NULL,&f,"/efi/image-parent.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	if(file_open(NULL,&f,"/efi/image-child.efi",FILE_ROX))return ENODEV;
	passed=failed=0;
	int r=file_get_size(f,&size);
	pe_reader reader={.read=efi_image_file_read,.context=f,.size=size};
	if(!r)r=pe_image_parse(&reader,&pe);
	check(!r,"parse the real native child image for ownership regressions");
	if(!r){
		debug_table_tests(f,&pe);
		lifecycle_tests(f,&pe);
		notification_lifetime_tests(f,&pe);
		allocation_failure_tests(f,&pe);
	}
	pe_image_close(&pe);
	file_unref(f);
	native_test("/efi/image-parent.efi");
	native_test("/efi/image-persist.efi");
	native_test("/efi/image-consume.efi");
	log_info("EFI image self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_image,"efi-image","loaded EFI image service self test",efi_image_selftest,SELFTEST_ALLOW_ENODEV);
