/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-load-source-test"
#include"../../uefi/execution/execution-private.h"
#include"../../uefi/domain/memory-region.h"
#undef TAG
#include"../fs/fat-selftest/fat-selftest-private.h"
#undef TAG
#define TAG "efi-load-source-test"
#include<libfdt.h>
#include<kernel/firmware/smbios-dt.h>
#include<kernel/storage/block-registry.h>
#include<kernel/task/file-url.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void context_release(void*data){
	efi_domain_unref(data);
}

static int create_smbios_file(file*root){
	uint8_t*data=zalloc(4096);
	fdt32_t version[]={cpu_to_fdt32(3),cpu_to_fdt32(8),0};
	int smbios,unused,node,r;
	file*fo=NULL;
	size_t done=0;
	if(!data)return ENOMEM;
	if((r=fdt_create_empty_tree(data,4096))){r=EINVAL;goto out;}
	if((r=fdt_setprop_string(data,0,"compatible",
		"auxiliaryos,smbios-machine"))){r=EINVAL;goto out;}
	if((smbios=fdt_add_subnode(data,0,"smbios"))<0){r=EINVAL;goto out;}
	if((r=fdt_setprop(data,smbios,"version",version,sizeof(version)))){r=EINVAL;goto out;}
	if((unused=fdt_add_subnode(data,smbios,"table@ff"))<0){r=EINVAL;goto out;}
	if((r=fdt_setprop_u32(data,unused,"type",126))||
	   (r=fdt_setprop_u32(data,unused,"phandle",123))){r=EINVAL;goto out;}
	if((node=fdt_add_subnode(data,smbios,"table@1"))<0){r=EINVAL;goto out;}
	if((r=fdt_setprop_u32(data,node,"type",126))){r=EINVAL;goto out;}
	if((r=fdt_pack(data))){r=EINVAL;goto out;}
	if((r=fat_test_create(root,"smbios.dtb",&fo)))goto out;
	r=file_write(fo,data,fdt_totalsize(data),&done);
	file_unref(fo),fo=NULL;
	if(r)goto out;
	r=done==fdt_totalsize(data)?0:EIO;
out:
	if(fo)file_unref(fo);
	free(data);
	return r;
}

static int url_disk_create(fat_test_disk*disk){
	fat_test_mount mount={0};
	file*source=NULL,*target=NULL;
	void*image=NULL;
	size_t size=0,done=0;
	int r;
	if((r=file_open(NULL,&source,"/efi/load-source-probe.efi",FILE_READ)))goto out;
	if((r=file_read_all(source,&image,&size)))goto out;
	if((r=fat_test_disk_init(disk,FAT_KIND_16)))goto out;
	if((r=fat_test_mount_open(disk,&mount)))goto out;
	if((r=fat_test_create(mount.root,"load-source-probe.efi",&target)))goto out;
	r=file_write(target,image,size,&done);
	file_unref(target),target=NULL;
	if(r||done!=size){r=r?:EIO;goto out;}
	if((r=create_smbios_file(mount.root)))goto out;
	if((r=fat_test_mount_close(&mount)))goto out;
	disk->disk.registered=false;
	strlcpy(disk->disk.name,"efi-url-test",sizeof(disk->disk.name));
	r=add_disk(&disk->disk);
out:
	if(target)file_unref(target);
	if(mount.fs){
		int close_r=fat_test_mount_close(&mount);
		if(!r)r=close_r;
	}
	if(source)file_unref(source);
	free(image);
	return r;
}

static int url_disk_remove(fat_test_disk*disk){
	int r=0;
	if(disk->disk.registered){
		for(unsigned i=0;i<1000U;i++){
			if((r=del_disk(&disk->disk))!=EBUSY)break;
			task_yield();
		}
	}
	fat_test_disk_destroy(disk);
	return r;
}

static void execute(bool fault){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create independent protocol image-loading Runtime"))return;
	if(!check(!efi_execution_tables_create(domain),"create real service tables and provider protocols"))goto done;
	efi_domain_info before={0},after={0};
	(void)efi_domain_query(domain,&before);
	list*original_regions=domain->regions;
	size_t original_count=0,original_bytes=0;
	for(list*l=list_first(domain->regions);l;l=list_next(l)){
		container_val(region,l,efi_memory_region,node);
		original_count++;
		original_bytes+=mm_pinned_size(region->memory);
	}
	char*argv[]={fault?"/efi/load-source-fault.efi":"/efi/load-source-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-load-source-probe",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),context_release);
	if(!check(child!=NULL,"load actual native SFS/LoadFile/LoadFile2 fixture"))goto done;
	task*pin=task_get(child);
	int code=-1;
	if(task_start(child)){
		check(false,"start protocol image-loading fixture");
		user_task_discard(child);
	}else{
		int r=task_join(child,&code);
		if(fault)check(!r&&code!=0,"guest LoadFile fault kills its EFI execution without killing the host");
		else check(!r&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
			"native protocol sources, boot policy, fifth argument, partial reads and cleanup pass");
	}
	task_put(pin);
	if(fault){
		{
			selftest_wait _do_wait=selftest_wait_begin("loop exit when after.state==EFI_DOMAIN_DEAD",__FILE__,__LINE__);
			do{
				(void)efi_domain_query(domain,&after);
				if(after.state==EFI_DOMAIN_DEAD)break;
				task_msleep(1);
			}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
		}
		check(after.state==EFI_DOMAIN_DEAD&&after.free_pages==after.pages&&!domain->regions,
			"fault unwind reclaims all source buffers, path, stack, images and interface parameters");
	}else{
		(void)efi_domain_query(domain,&after);
		size_t count=0,bytes=0;
		for(list*l=list_first(domain->regions);l;l=list_next(l)){
			container_val(region,l,efi_memory_region,node);
			count++;
			bytes+=mm_pinned_size(region->memory);
		}
		check(
			after.state==EFI_DOMAIN_LIVE&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before)&&domain->regions==original_regions&&
			count==original_count&&bytes==original_bytes,
			"successful and rejected protocol loads return exactly their private temporary allocations");
	}
done:
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static void execute_url(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	fat_test_disk*disk=NULL;
	bool disk_ready=false;
	if(!check(domain!=NULL,"create URL-backed EFI image-loading Runtime"))return;
	if(!check(!efi_execution_tables_create(domain),
		"create URL-backed EFI provider tables"))goto done;
	disk=zalloc(sizeof(*disk));
	if(!check(disk!=NULL,"allocate URL-backed EFI fixtures"))goto done;
	disk_ready=true;
	if(!check(!url_disk_create(disk),"publish a FAT image and SMBIOS table by URL"))goto done;
	const char*smbios_path=
		"vfat://[block:kernel:efi-url-test]/smbios.dtb";
	int r=smbios_description_load(smbios_path);
	check(!r,"load the SMBIOS description through a filesystem URL");
	check(!smbios_description_clear(),"restore the original SMBIOS description");
	char path[]="fat://[block:kernel:efi-url-test]/load-source-probe.efi";
	char*argv[]={path,NULL};
	check(!syscall_file_url_authorize(path),
		"the initial root namespace authorizes the EFI fixture URL");
	task*denied=user_task_create_format_args(
		"efi-load-source-unflagged",path,argv,NULL,"efi-arm64",
		efi_domain_ref(domain),context_release
	);
	if(!check(denied!=NULL,"prepare an unflagged EFI URL load"))goto done;
	task*denied_pin=task_get(denied);
	int denied_code=-1;
	if(task_start(denied)){
		check(false,"start an unflagged EFI URL load");
		user_task_discard(denied);
	}else{
		r=task_join(denied,&denied_code);
		check(!r&&denied_pin->exec_error==ENOENT,
			"unflagged in-kernel EFI URL loads remain disabled");
	}
	task_put(denied_pin);
	task*child=user_task_create_format_args_with_flags(
		"efi-load-source-url",path,argv,NULL,"efi-arm64",
		efi_domain_ref(domain),context_release,FILE_URL,0
	);
	if(!check(child!=NULL,"prepare an EFI image from a FAT URL"))goto done;
	task*pin=task_get(child);
	int code=-1;
	if(task_start(child)){
		check(false,"start an EFI image from a FAT URL");
		user_task_discard(child);
	}else{
		r=task_join(child,&code);
		check(!r&&!code&&pin->image_status_valid&&
			pin->image_status==EFI_SUCCESS,
			"load-source EFI fixture completes from a filesystem URL");
	}
	task_put(pin);
done:
	if(disk_ready)(void)url_disk_remove(disk);
	free(disk);
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static int load_source_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/load-source-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	execute(false);
	execute(true);
	execute_url();
	log_info("EFI load source self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_load_source,"efi-load-source","Native protocol-backed image loading",load_source_selftest,SELFTEST_ALLOW_ENODEV);
