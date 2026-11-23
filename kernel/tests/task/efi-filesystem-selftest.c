/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-filesystem-test"
#include"../../uefi/providers/filesystem/filesystem-private.h"
#include"../../uefi/providers/call-private.h"
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static file*mount_fixture(const char*path,const char*marker,bool readonly){
	file*folder=NULL,*f=NULL;
	if(file_mkdir(filesystem_get_root(),&folder,path,0755))return NULL;
	if(filesystem_mount(folder,"tmpfs","efi-file-test",NULL,NULL))goto fail;
	if(file_create(folder,&f,marker,FILE_RW,0644))goto fail;
	file_unref(f);
	/* Populate the test medium before publishing its read-only mount. */
	if(readonly)folder->fs->mount_flags|=MS_RDONLY;
	return folder;
fail:
	file_unref(folder);
	return NULL;
}

static void unmount_fixture(file*folder){
	if(!folder)return;
	check(!filesystem_umount(folder),"fixture volume unmounts after EFI handles are released");
	file_unref(folder);
}

static uintn_t volume_interface_locked(efi_file_state*state,const char*path){
	for(list*l=list_first(state->volumes);l;l=list_next(l)){
		container_val(volume,l,efi_file_volume,node);
		if(volume->present&&!strcmp(volume->target,path))return volume->backing;
	}
	return 0;
}

static uintn_t volume_interface(efi_domain*domain,const char*path){
	efi_provider_instance*instance=efi_provider_call_get(domain,EFI_PROVIDER_FILESYSTEM,EFI_PROVIDER_CALL_INVOKE);
	if(!instance)return 0;
	uintn_t result=volume_interface_locked(instance->state,path);
	efi_provider_call_put(domain,instance);
	return result;
}

static bool wait_volume(efi_domain*domain,const char*path,uintn_t previous,bool present){
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when present?current&&current!=previous:!current",__FILE__,__LINE__);
		do{
			uintn_t current=volume_interface(domain,path);
			if(present?current&&current!=previous:!current)return true;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

static efi_status invoke(efi_domain*domain,efi_file_method method,uint64_t*args){
	return efi_provider_invoke(domain,EFI_PROVIDER_FILESYSTEM,method,args);
}

static void ownership_test(file*mount){
	efi_domain*a=efi_domain_create(9,EFI_EXECUTION_EL0),*b=efi_domain_create(9,EFI_EXECUTION_EL0);
	uintn_t page_a=0,page_b=0;
	check(a&&b,"create two independent filesystem Runtime instances");
	if(!a||!b)goto done;
	if(efi_execution_tables_create(a)||efi_execution_tables_create(b)){
		check(false,"initialize both Runtime protocol providers");
		goto done;
	}
	efi_file_state*files=efi_provider_state(a,EFI_PROVIDER_FILESYSTEM);
	efi_provider_type provider_type=EFI_PROVIDER_COUNT;
	unsigned provider_method=UINT_MAX;
	bool stub_background=false;
	efi_provider_instance*stub=files?efi_provider_stub_call_get(
		a,efi_file_stub(files,EFI_FILE_OPEN_VOLUME),&provider_type,&provider_method,&stub_background
	):NULL;
	check(stub&&provider_type==EFI_PROVIDER_FILESYSTEM&&provider_method==EFI_FILE_OPEN_VOLUME,
		"a Runtime accepts its registered filesystem service stub");
	check(stub&&stub->calls&&efi_domain_destroy(a)==EBUSY,
		"an active provider stub lease prevents Runtime destruction");
	if(stub)efi_provider_stub_call_put(a,stub,stub_background);
	stub=files?efi_provider_stub_call_get(
		b,efi_file_stub(files,EFI_FILE_OPEN_VOLUME),&provider_type,&provider_method,&stub_background
	):NULL;
	check(!stub,"a Runtime rejects another Runtime's filesystem service stub");
	if(stub)efi_provider_stub_call_put(b,stub,stub_background);
	check(
		efi_domain_allocate_owned(a,efi_bs_data,1,VM_READ|VM_WRITE,&page_a)==EFI_SUCCESS&&
		efi_domain_allocate_owned(b,efi_bs_data,1,VM_READ|VM_WRITE,&page_b)==EFI_SUCCESS,
		"allocate identity-mapped protocol test buffers"
	);
	if(!page_a||!page_b)goto done;
	uint64_t args[8]={volume_interface(a,"/efi-file-rw"),page_a};
	check(invoke(a,EFI_FILE_OPEN_VOLUME,args)==EFI_SUCCESS,"open a volume in the first Runtime");
	uintn_t first=*(uintn_t*)mm_phys_to_virt(page_a);
	args[0]=volume_interface(b,"/efi-file-rw"),args[1]=page_b;
	check(invoke(b,EFI_FILE_OPEN_VOLUME,args)==EFI_SUCCESS,"open the same volume in an isolated Runtime");
	uintn_t second=*(uintn_t*)mm_phys_to_virt(page_b);
	args[0]=first,args[1]=page_b,args[2]=page_b+32;
	*(uintn_t*)mm_phys_to_virt(page_b)=1;
	check(invoke(b,EFI_FILE_READ,args)==EFI_INVALID_PARAMETER,"a foreign File This pointer is rejected before touching either volume");
	check(filesystem_umount(mount)==EBUSY,"open EFI root handles hold the backing mount busy");
	args[0]=first;
	check(invoke(a,EFI_FILE_CLOSE,args)==EFI_SUCCESS,"close the first Runtime's volume handle");
	check(invoke(a,EFI_FILE_CLOSE,args)==EFI_INVALID_PARAMETER,"a stale File This pointer cannot be closed twice");
	args[0]=second;
	check(invoke(b,EFI_FILE_CLOSE,args)==EFI_SUCCESS,"close the second Runtime's volume handle");
	check(!efi_domain_destroy(a)&&!efi_domain_destroy(b),"destroy providers after releasing their VFS pins");
	efi_domain_info info;
	check(!efi_domain_query(a,&info)&&info.free_pages==info.pages,"Runtime destruction reclaims protocol arenas and service stub backing");
done:
	if(a){
		(void)efi_domain_destroy(a);
		efi_domain_unref(a);
	}
	if(b){
		(void)efi_domain_destroy(b);
		efi_domain_unref(b);
	}
}

static void refresh_test(file*mount){
	efi_domain*domain=efi_domain_create(9,EFI_EXECUTION_EL0);
	check(domain&&!efi_execution_tables_create(domain),"initialize Runtime for mount identity refresh");
	if(!domain)return;
	uintn_t original=volume_interface(domain,"/efi-file-rw");
	check(original!=0,"publish a handle for the current writable mount");
	efi_provider_instance*lease=efi_provider_call_get(domain,EFI_PROVIDER_FILESYSTEM,EFI_PROVIDER_CALL_INVOKE);
	check(lease!=NULL,"hold an active filesystem provider call while the mount changes");
	check(!filesystem_umount(mount),"protocol publication alone does not pin the mounted filesystem");
	check(!efi_providers_refresh(domain),"reconciliation defers a busy provider without failing unrelated services");
	if(lease){
		check(volume_interface_locked(lease->state,"/efi-file-rw")==original,"a deferred refresh leaves the active call's provider state intact");
		efi_provider_call_put(domain,lease);
	}
	check(wait_volume(domain,"/efi-file-rw",original,false),"withdraw the detached volume after its active provider call completes");
	uintn_t ignored=0;
	check(efi_protocol_lookup(domain,original,&gEfiSimpleFileSystemProtocolGuid,&ignored)==EFI_INVALID_PARAMETER,"removed volume leaves no public handle");
	file*replacement=NULL;
	int r=file_open(NULL,&replacement,"/efi-file-rw",FILE_READ);
	if(!r)r=filesystem_mount(replacement,"tmpfs","efi-file-remount",NULL,NULL);
	check(!r,"replace a detached path with a new filesystem identity");
	if(!r){
		check(!efi_providers_refresh(domain)&&wait_volume(domain,"/efi-file-rw",original,true),"remount creates a fresh EFI volume identity");
		uintn_t scratch=0;
		check(efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&scratch)==EFI_SUCCESS,"allocate old-volume-call output");
		uint64_t args[8]={original,scratch};
		check(invoke(domain,EFI_FILE_OPEN_VOLUME,args)==EFI_MEDIA_CHANGED,"an old volume interface cannot silently access its replacement");
		check(!filesystem_umount(replacement),"the replacement mount also has no permanent EFI VFS pin");
	}
	file_unref(replacement);
	check(!efi_domain_destroy(domain),"destroy a Runtime holding volume tombstones");
	efi_domain_unref(domain);
}

static void release_context(void*data){
	efi_domain_unref(data);
}

static void native_test(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!domain){
		check(false,"create native filesystem fixture Runtime");
		return;
	}
	char*argv[]={"/efi/file-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-file-probe",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release_context);
	check(child!=NULL,"load native File2 fixture with writable and readonly volumes");
	if(child){
		task*pin=task_get(child);
		int r=task_start(child),code=-1;
		if(r){
			check(false,"start native filesystem fixture");
			user_task_discard(child);
		}else check(!task_join(child,&code)&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,"native File/SFS/File2 contract passes");
		task_put(pin);
	}
	check(!efi_domain_destroy(domain),"native fixture Runtime closes leftover resources on destruction");
	efi_domain_unref(domain);
}

static int filesystem_selftest(void){
	passed=failed=0;
	file*rw=mount_fixture("efi-file-rw","efi-file-writable.marker",false);
	file*ro=mount_fixture("efi-file-ro","efi-file-readonly.marker",true);
	check(rw&&ro,"create two isolated media for native file protocol verification");
	if(rw&&ro){
		ownership_test(rw);
		native_test();
		refresh_test(rw);
	}else if(rw)check(!filesystem_umount(rw),"release the writable fixture after setup failure");
	file_unref(rw);
	unmount_fixture(ro);
	log_info("EFI filesystem self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_filesystem,"efi-filesystem","EFI filesystem self test",filesystem_selftest,SELFTEST_DEFAULT);
