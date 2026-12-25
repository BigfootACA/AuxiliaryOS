/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/tests/selftest.h>
#include"efi-block-selftest-private.h"
#include"../fs/fat-selftest/fat-selftest-private.h"
#include<kernel/fs/block-volume.h>
#include<kernel/storage/block-registry.h>
#include<kernel/task/handoff.h>
#include"../../uefi/providers/discovery.h"
#undef TAG
#define TAG "efi-block-filesystem-test"

static efi_status file_call(efi_domain*domain,efi_file_method method,const uint64_t*args){
	return efi_provider_invoke(domain,EFI_PROVIDER_FILESYSTEM,method,args);
}

static uintn_t open_root(efi_domain*domain,uintn_t interface,uintn_t scratch){
	uint64_t args[8]={interface,scratch};
	efi_status status=file_call(domain,EFI_FILE_OPEN_VOLUME,args);
	if(status){
		log_error("OpenVolume 0x%"FMT_HN" returned 0x%"FMT_HN,interface,(uintn_t)status);
		return 0;
	}
	uintn_t root=0;
	(void)mm_copy_from_user(domain->mm,&root,scratch,sizeof(root));
	return root;
}

static uintn_t create_file(efi_domain*domain,uintn_t root,uintn_t scratch){
	const char16 name[]=L"bridge.bin";
	if(mm_copy_to_user(domain->mm,scratch+128,name,sizeof(name)))return 0;
	uint64_t args[8]={root,scratch+8,scratch+128,EFI_FILE_MODE_READ|EFI_FILE_MODE_WRITE|EFI_FILE_MODE_CREATE,EFI_FILE_ARCHIVE};
	if(file_call(domain,EFI_FILE_OPEN,args))return 0;
	uintn_t file=0;
	(void)mm_copy_from_user(domain->mm,&file,scratch+8,sizeof(file));
	return file;
}

static uintn_t mount_interface(efi_domain*domain,file*folder,uintn_t*handle){
	uintn_t interface=0;
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when found",__FILE__,__LINE__);
		do{
			void*path=NULL;
			size_t size=0,matched=0;
			efi_status status=efi_provider_file_path(domain,folder,&path,&size,handle,&matched);
			bool found=!status&&!efi_protocol_lookup(domain,*handle,&gEfiSimpleFileSystemProtocolGuid,&interface);
			if(found){
				efi_device_path_protocol node={0};
				char16 root[2]={0};
				bool valid=matched<size&&size-matched>=sizeof(node)+sizeof(root);
				if(valid){
					memcpy(&node,(uint8_t*)path+matched,sizeof(node));
					memcpy(root,(uint8_t*)path+matched+sizeof(node),sizeof(root));
				}
				efi_block_test_check(
					valid&&node.type==MEDIA_DEVICE_PATH&&node.sub_type==MEDIA_FILEPATH_DP&&root[0]=='\\'&&!root[1],
					"the mounted filesystem root has a valid relative root FilePath on its real device"
				);
				uint64_t id=0;
				status=efi_provider_handle_disk(domain,*handle,&id);
				gendisk*disk=status?NULL:blk_disk_get_by_id(id);
				efi_block_test_check(disk&&folder->fs&&disk->dev==folder->fs->dev,
					"the handle of a mounted filesystem names the disk it is on");
				blk_disk_put(disk);
			}
			free(path);
			if(found)break;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return interface;
}

static int remove_disk(gendisk*disk){
	int r;
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when r!=EBUSY",__FILE__,__LINE__);
		do{
			r=del_disk(disk);
			if(r!=EBUSY)return r;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return r;
}

static bool wait_filesystem(efi_domain*domain,uintn_t handle,uintn_t previous,uintn_t*interface){
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit: if(!efi_protocol_lookup(domain,handle,&gEfiSimpleFileSystemProtocolGuid,&current)&&current&&current!=previous){",__FILE__,__LINE__);
		do{
			uintn_t current=0;
			if(!efi_protocol_lookup(domain,handle,&gEfiSimpleFileSystemProtocolGuid,&current)&&current&&current!=previous){
				*interface=current;
				return true;
			}
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

static void shared_runtime_test(fat_test_disk*disk,efi_domain*first,uintn_t first_file,uintn_t first_scratch){
	efi_domain*peer=efi_domain_create(9,EFI_EXECUTION_EL0);
	efi_media_test_interfaces interfaces;
	uintn_t scratch=0,filesystem=0,root=0,file_handle=0;
	if(!efi_block_test_check(peer&&!efi_execution_tables_create(peer),"discover FAT in a second Runtime while the first keeps writable files open"))goto done;
	bool media_found=efi_block_test_interfaces(peer,disk->disk.registry_id,&interfaces);
	efi_status filesystem_status=media_found?
		efi_protocol_lookup(peer,interfaces.handle,&gEfiSimpleFileSystemProtocolGuid,&filesystem):EFI_NOT_FOUND;
	if(media_found&&filesystem_status!=EFI_SUCCESS){
		int refresh=efi_providers_refresh(peer);
		efi_status after=efi_protocol_lookup(peer,interfaces.handle,&gEfiSimpleFileSystemProtocolGuid,&filesystem);
		bool fat_match=false;
		int fat_status=fat_probe(&disk->disk,&fat_match);
		file*probe_root=NULL;
		int open_status=file_open_block_volume(&fat_driver,disk->disk.registry_id,true,&probe_root);
		if(probe_root)file_unref(probe_root);
		uintn_t filesystem_handles[32]={0};
		size_t handle_count=efi_protocol_handles(peer,&gEfiSimpleFileSystemProtocolGuid,
			filesystem_handles,ARRAY_SIZE(filesystem_handles));
		log_error("peer Runtime block handle 0x%llx; rediscovery %d; FAT probe %d/%u; read-only volume open %d; SimpleFilesystem count %zu; lookup 0x%llx",
			(unsigned long long)interfaces.handle,refresh,fat_status,(unsigned)fat_match,open_status,
			efi_protocol_count(peer,&gEfiSimpleFileSystemProtocolGuid),(unsigned long long)after);
		for(size_t i=0;i<handle_count;i++)log_error("peer Runtime SimpleFilesystem handle %zu: 0x%llx%s",
			i,(unsigned long long)filesystem_handles[i],filesystem_handles[i]==interfaces.handle?" (block media)":"");
	}
	if(!media_found)log_error("peer Runtime cannot find the block media interfaces");
	else if(filesystem_status!=EFI_SUCCESS)
		log_error("peer Runtime SimpleFilesystem lookup returned 0x%llx",
			(unsigned long long)filesystem_status);
	if(!efi_block_test_check(media_found&&filesystem_status==EFI_SUCCESS,
		"a shared live anonymous superblock remains discoverable to other Runtime views"))goto done;
	if(efi_domain_allocate_owned(peer,efi_bs_data,2,VM_READ|VM_WRITE,&scratch))goto done;
	root=open_root(peer,filesystem,scratch);
	if(!efi_block_test_check(root!=0,"another Runtime opens FAT without fighting the first Runtime's exclusive claim"))goto done;
	file_handle=create_file(peer,root,scratch);
	if(!efi_block_test_check(file_handle!=0,"independent Runtime File handles share a coherent FAT inode"))goto done;
	const char payload[]="EFI FAT peer";
	uintn_t bytes=sizeof(payload);
	(void)mm_copy_to_user(peer->mm,scratch+64,&bytes,sizeof(bytes));
	(void)mm_copy_to_user(peer->mm,scratch+PAGE_SIZE,payload,sizeof(payload));
	uint64_t args[8]={file_handle,scratch+64,scratch+PAGE_SIZE};
	efi_block_test_check(!file_call(peer,EFI_FILE_WRITE,args),"a second Runtime writes through the shared anonymous FAT superblock");
	args[0]=first_file,args[1]=0;
	efi_block_test_check(!file_call(first,EFI_FILE_SET_POSITION,args),"shared inode handles preserve independent file positions");
	(void)mm_copy_to_user(first->mm,first_scratch+64,&bytes,sizeof(bytes));
	args[0]=first_file,args[1]=first_scratch+64,args[2]=first_scratch+PAGE_SIZE;
	char actual[sizeof(payload)]={0};
	efi_status status=file_call(first,EFI_FILE_READ,args);
	efi_block_test_check(
		!status&&!mm_copy_from_user(first->mm,actual,first_scratch+PAGE_SIZE,sizeof(actual))&&!memcmp(actual,payload,sizeof(payload)),
		"a live File in the first Runtime reads the second Runtime's completed write"
	);
done:
	if(peer){
		uint64_t args[8]={file_handle};
			if(file_handle)(void)file_call(peer,EFI_FILE_CLOSE,args);
		args[0]=root;
		if(root)(void)file_call(peer,EFI_FILE_CLOSE,args);
		if(scratch)(void)efi_domain_free_owned(peer,scratch,2);
		efi_block_test_check(!efi_domain_destroy(peer),"peer Runtime releases its File handles without closing the first Runtime's superblock");
		efi_domain_unref(peer);
	}
}

static void mounted_tests(fat_test_disk*disk,efi_domain*domain){
	file*folder=NULL;
	uintn_t handle=0,interface=0,block=0;
	if(!efi_block_test_check(!file_mkdir(filesystem_get_root(),&folder,"efi-fat-mount",0755),"create a host mount point for the real FAT medium"))return;
	if(!efi_block_test_check(!filesystem_mount(folder,"fat","efi-fat-mount",&disk->disk,NULL),"mount the actual block-backed FAT filesystem"))goto done;
	efi_block_test_check(!efi_providers_refresh(domain),"reconcile mounted filesystem and physical media providers");
	interface=mount_interface(domain,folder,&handle);
	efi_media_test_interfaces physical;
	if(efi_block_test_interfaces(domain,disk->disk.registry_id,&physical))block=physical.handle;
	efi_block_test_check(interface&&handle==block,"the primary mount shares the real BlockIo/DiskIo handle");
	uintn_t value=0;
	efi_block_test_check(!efi_protocol_lookup(domain,handle,&gEfiBlockIoProtocolGuid,&value),"the filesystem handle exposes its actual block interface");
	uintn_t scratch=0;
	if(!efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&scratch)){
		uintn_t root=open_root(domain,interface,scratch);
		efi_block_test_check(root!=0,"open the mounted FAT volume through SimpleFilesystem");
		efi_block_test_check(filesystem_umount(folder)==EBUSY,"open EFI files preserve the mounted volume's lifecycle");
		uint64_t args[8]={root};
		if(root)(void)file_call(domain,EFI_FILE_CLOSE,args);
		(void)efi_domain_free_owned(domain,scratch,1);
	}
	if(efi_block_test_check(!filesystem_umount(folder),"filesystem publication alone does not prevent unmount")){
		file_unref(folder);
		folder=NULL;
	}
	efi_block_test_check(!efi_providers_refresh(domain),"unmounted FAT is rediscovered as a firmware volume");
	efi_block_test_check(
		wait_filesystem(domain,block,interface,&value),
		"unmount preserves BlockIo and republishes FAT on the physical handle"
	);
done:
	file_unref(folder);
}

static void efi_rw_fallback_test(void){
	fat_test_disk*disk=zalloc(sizeof(*disk));
	efi_domain*domain=NULL;
	efi_file_volume volume={0};
	file*root=NULL;
	int r;
	if(!efi_block_test_check(disk&&!fat_test_disk_init(disk,FAT_KIND_12),
		"create a FAT12 medium for EFI rw fallback"))goto done;
	disk->disk.private_copy=true;
	disk->disk.registered=false;
	strlcpy(disk->disk.name,"efi-fat12-fallback",sizeof(disk->disk.name));
	disk->disk.dev=makedev(247,1);
	if(!efi_block_test_check(!add_disk(&disk->disk),
		"publish the FAT12 fallback medium"))goto done;
	domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!efi_block_test_check(domain&&!efi_execution_tables_create(domain),
		"initialize EFI state for the FAT12 fallback"))goto done;
	volume.kind=EFI_FILE_VOLUME_BLOCK;
	volume.driver=&fat_driver;
	volume.disk_id=disk->disk.registry_id;
	volume.media_generation=blk_disk_media_generation(&disk->disk);
	volume.present=true;
	r=efi_file_volume_root(domain,&volume,&root);
	efi_block_test_check(!r&&root&&root->fs&&
		(root->fs->mount_flags&MS_RDONLY),
		"EFI retries a gated FAT12 volume read-only after rw admission is refused");
	/* Removal waits for a probe without end, but tells an opener that it is busy. */
	if(!r&&root&&efi_block_test_check(!__atomic_load_n(&disk->disk.probe_users,__ATOMIC_ACQUIRE),
		"a read-only volume that is open is no probe of its disk")){
		efi_block_test_check(del_disk(&disk->disk)==EBUSY,"removing the disk of an open volume returns");
		file_unref(root);
		root=NULL;
		efi_block_test_check(!remove_disk(&disk->disk),"and succeeds once the volume is closed");
	}
done:
	if(root)file_unref(root);
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	if(disk){
		if(disk->disk.registry_registered)(void)remove_disk(&disk->disk);
		fat_test_disk_destroy(disk);
		free(disk);
	}
}

static void anonymous_tests(fat_test_disk*disk,efi_domain*domain){
	efi_media_test_interfaces interfaces;
	uintn_t filesystem=0,scratch=0,root=0,second=0,file=0;
	if(!efi_block_test_check(efi_block_test_interfaces(domain,disk->disk.registry_id,&interfaces),"describe the unmounted FAT media handle"))return;
	if(!efi_block_test_check(
		!efi_protocol_lookup(domain,interfaces.handle,&gEfiSimpleFileSystemProtocolGuid,&filesystem),
		"FAT is automatically available without a host mount-table entry"
	))return;
	if(efi_domain_allocate_owned(domain,efi_bs_data,3,VM_READ|VM_WRITE,&scratch))return;
	root=open_root(domain,filesystem,scratch);
	second=open_root(domain,filesystem,scratch+16);
	efi_block_test_check(root&&second&&root!=second,"independent OpenVolume handles share one live anonymous FAT superblock");
	if(!root||!second)goto done;
	file=create_file(domain,root,scratch);
	efi_block_test_check(file!=0,"create a file through the unmounted FAT protocol");
	if(!file)goto done;
	const char payload[]="EFI FAT bridge";
	uintn_t bytes=sizeof(payload);
	(void)mm_copy_to_user(domain->mm,scratch+64,&bytes,sizeof(bytes));
	(void)mm_copy_to_user(domain->mm,scratch+PAGE_SIZE,payload,sizeof(payload));
	uint64_t args[8]={file,scratch+64,scratch+PAGE_SIZE};
	efi_block_test_check(!file_call(domain,EFI_FILE_WRITE,args),"File writes persist through the real FAT block driver");
	shared_runtime_test(disk,domain,file,scratch);
	args[0]=interfaces.disk,args[1]=interfaces.media.media_id,args[2]=0,args[3]=1,args[4]=scratch+PAGE_SIZE;
	efi_block_test_check(efi_block_test_invoke(domain,EFI_DISK_WRITE,args)==EFI_WRITE_PROTECTED,"raw writes cannot bypass an open filesystem's ancestor claim");
	{
		uint8_t payload[BLOCK_SECTOR_SIZE];
		bool previous_allowed=blk_raw_write_while_mounted_allowed();
		for(size_t i=0;i<sizeof(payload);i++)payload[i]=(uint8_t)(0xa0U+i);
		(void)mm_copy_to_user(domain->mm,scratch+PAGE_SIZE,payload,sizeof(payload));
		blk_raw_write_set_while_mounted_allowed(true);
		args[0]=interfaces.block,args[1]=interfaces.media.media_id;
		args[2]=disk->disk.capacity-1,args[3]=interfaces.media.block_size,args[4]=scratch+PAGE_SIZE;
		efi_status status=efi_block_test_invoke(domain,EFI_BLOCK_WRITE,args);
		bool written=false;
		for(fat_test_sector*sector=disk->sectors;sector;sector=sector->next)
			if(sector->sector==args[2]&&!memcmp(sector->data,payload,sizeof(payload)))written=true;
		efi_block_test_check(status==EFI_SUCCESS&&written,
			"an opted-in mounted BlockIo write reaches the backend through its unprotected owner path");
		blk_raw_write_set_while_mounted_allowed(previous_allowed);
	}
	args[0]=second;
	efi_block_test_check(!file_call(domain,EFI_FILE_CLOSE,args),"closing one root preserves the remaining file references");
	second=0;
	unsigned flushes=disk->flushes;
	blk_disk_notify_change(&disk->disk);
	args[0]=file,args[1]=scratch+64,args[2]=scratch+PAGE_SIZE;
	efi_block_test_check(file_call(domain,EFI_FILE_READ,args)==EFI_MEDIA_CHANGED,"old EFI files reject a replacement with identical geometry");
	args[0]=file;
	efi_block_test_check(!file_call(domain,EFI_FILE_CLOSE,args),"stale file handles still close successfully");
	file=0;
	args[0]=root;
	efi_block_test_check(!file_call(domain,EFI_FILE_CLOSE,args),"closing the stale root releases its anonymous superblock");
	root=0;
	efi_block_test_check(disk->flushes==flushes,"stale Close and superblock teardown never flush the replacement medium");
	efi_block_test_check(!efi_providers_refresh(domain),"released old-media claims allow rediscovery of the replacement FAT volume");
	efi_media_test_interfaces after;
	efi_block_test_check(
		efi_block_test_interfaces(domain,disk->disk.registry_id,&after)&&after.media.media_id!=interfaces.media.media_id,
		"identical-geometry media replacement changes the public MediaId"
	);
	if(wait_filesystem(domain,interfaces.handle,filesystem,&filesystem))root=open_root(domain,filesystem,scratch);
	efi_block_test_check(root!=0,"OpenVolume obtains a fresh filesystem for the replacement incarnation");
done:
	uint64_t close_args[8]={file};
	if(file)(void)file_call(domain,EFI_FILE_CLOSE,close_args);
	close_args[0]=second;
	if(second)(void)file_call(domain,EFI_FILE_CLOSE,close_args);
	close_args[0]=root;
	if(root)(void)file_call(domain,EFI_FILE_CLOSE,close_args);
	(void)efi_domain_free_owned(domain,scratch,3);
}

/* No round is running and none is owed. */
static bool discovery_settled(efi_domain*domain){
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when discovery is idle",__FILE__,__LINE__);
		do{
			uintn_t flags=spinlock_lock_irqsave(&domain->discovery_lock);
			bool idle=!domain->discovery_pending&&!domain->discovery_running;
			spinlock_unlock_irqrestore(&domain->discovery_lock,flags);
			if(idle)return true;
			task_msleep(1);
		}while(selftest_wait_check(&_do_wait,true,"exit_predicate=0"));
	}
	return false;
}

static bool disk_has_filesystem(efi_domain*domain,uint64_t id){
	efi_media_test_interfaces interfaces;
	uintn_t value=0;
	return efi_block_test_interfaces(domain,id,&interfaces)&&
		!efi_protocol_lookup(domain,interfaces.handle,&gEfiSimpleFileSystemProtocolGuid,&value)&&value;
}

static bool wait_disk_filesystem(efi_domain*domain,uint64_t id){
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when the disk has a filesystem",__FILE__,__LINE__);
		do{
			if(disk_has_filesystem(domain,id))return true;
			task_msleep(1);
		}while(selftest_wait_check(&_do_wait,true,"exit_predicate=0"));
	}
	return false;
}

static fat_test_disk*discovery_disk(const char*name,unsigned minor){
	fat_test_disk*disk=zalloc(sizeof(*disk));
	if(!disk||fat_test_disk_init(disk,FAT_KIND_12)){
		free(disk);
		return NULL;
	}
	disk->disk.private_copy=true;
	disk->disk.registered=false;
	strlcpy(disk->disk.name,name,sizeof(disk->disk.name));
	disk->disk.dev=makedev(247,minor);
	if(add_disk(&disk->disk)){
		fat_test_disk_destroy(disk);
		free(disk);
		return NULL;
	}
	return disk;
}

static void discovery_disk_destroy(fat_test_disk*disk){
	if(!disk)return;
	if(disk->disk.registry_registered)(void)remove_disk(&disk->disk);
	fat_test_disk_destroy(disk);
	free(disk);
}

#ifdef CONFIG_FULL_SELFTEST
/* Whether a round that ended with error leaves the worker a wait before the next one. */
static bool discovery_waits(int error,bool pending,bool stopping){
	efi_domain*domain=zalloc(sizeof(*domain));
	if(!domain)return false;
	domain->discovery_pending=pending;
	domain->discovery_stopping=stopping;
	(void)efi_provider_discovery_test_retry(domain,error);
	bool waits=domain->discovery_retry_ms!=0;
	free(domain);
	return waits;
}
#endif

/* A disk that takes no probes must not keep discovery running, nor a handoff waiting. */
static void discovery_retry_tests(void){
	fat_test_disk*stopped=discovery_disk("efi-fat-stopped",8),*late=NULL;
	gendisk*held=NULL;
	efi_domain*domain=NULL;
	sched_handoff*handoff=NULL;
	if(!efi_block_test_check(stopped!=NULL,"publish a disk that is about to stop taking probes"))return;
	blk_disk_probe_stop(&stopped->disk);
	held=blk_disk_get_by_name("efi-fat-stopped");
	domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!efi_block_test_check(
		held&&domain&&!efi_execution_tables_create(domain)&&!efi_providers_refresh(domain),
		"discovery finishes a round with a disk it cannot probe"
	))goto done;
	efi_block_test_check(
		discovery_settled(domain)&&!domain->discovery_retries,"a disk closed to probes asks for no further round"
	);
	efi_block_test_check(!disk_has_filesystem(domain,stopped->disk.registry_id),"the closed disk was not read");
	int removal=del_disk(&stopped->disk);
	if(removal==EBUSY)
		blk_disk_probe_resume(&stopped->disk);
	efi_block_test_check(
		removal==EBUSY&&wait_disk_filesystem(domain,stopped->disk.registry_id),
		"the disk is discovered once it takes probes again"
	);
#ifdef CONFIG_FULL_SELFTEST
	efi_block_test_check(discovery_waits(EINTR,false,false),"an interrupted round is retried after a wait");
#endif
	handoff=sched_handoff_prepare();
	if(!efi_block_test_check(
		handoff&&discovery_settled(domain)&&!sched_handoff_begin(handoff,selftest_wait_budget()),
		"reserve a machine handoff"
	))goto done;
#ifdef CONFIG_FULL_SELFTEST
	efi_block_test_check(discovery_waits(EINTR,true,false),"a cut round an event followed still waits during a handoff");
	efi_block_test_check(discovery_waits(EINTR,false,false),"a cut round waits during a handoff");
	efi_block_test_check(!discovery_waits(EINTR,true,true),"a stopping worker asks for no wait");
#endif
	late=discovery_disk("efi-fat-late",9);
	task_msleep(300);
	efi_block_test_check(
		late&&!disk_has_filesystem(domain,late->disk.registry_id),"discovery leaves disks unread while a handoff is pending"
	);
	efi_block_test_check(!sched_handoff_freeze(handoff,selftest_wait_budget()),"the discovery thread parks for the handoff");
	efi_block_test_check(!sched_handoff_cancel(handoff),"cancel the handoff");
	efi_block_test_check(
		late&&wait_disk_filesystem(domain,late->disk.registry_id),"the cut round runs again after the cancellation"
	);
done:
	if(handoff){
		(void)sched_handoff_cancel(handoff);
		(void)sched_handoff_destroy(handoff);
	}
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	if(held)blk_disk_put(held);
	discovery_disk_destroy(late);
	discovery_disk_destroy(stopped);
}

void efi_block_filesystem_tests(void){
	discovery_retry_tests();
	fat_test_disk*disk=zalloc(sizeof(*disk));
	efi_domain*domain=NULL;
	if(!efi_block_test_check(disk&&!fat_test_disk_init(disk,FAT_KIND_16),"create an actual sparse FAT16 disk image"))goto done;
	disk->disk.private_copy=true;
	disk->disk.registered=false;
	strlcpy(disk->disk.name,"efi-fat-media",sizeof(disk->disk.name));
	disk->disk.dev=makedev(247,0);
	if(!efi_block_test_check(!add_disk(&disk->disk),"publish the FAT image as a real kernel block device"))goto done;
	domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!efi_block_test_check(
		domain&&!efi_execution_tables_create(domain),"discover the unmounted FAT through the EFI provider dependency graph"
	))goto done;
	anonymous_tests(disk,domain);
	mounted_tests(disk,domain);
	efi_rw_fallback_test();
	uintn_t old=0;
	efi_media_test_interfaces old_interfaces;
	if(efi_block_test_interfaces(domain,disk->disk.registry_id,&old_interfaces))old=old_interfaces.block;
	efi_block_test_check(!remove_disk(&disk->disk),"published firmware interfaces retain no physical disk pin after outstanding probes drain");
	uint64_t args[8]={old,0,UINT64_MAX,1,1};
	efi_block_test_check(efi_block_test_invoke(domain,EFI_BLOCK_READ,args)==EFI_NO_MEDIA,"a detached This returns NO_MEDIA before invalid transfer parameters");
	efi_block_test_check(!add_disk(&disk->disk)&&!efi_providers_refresh(domain),"re-publish the same storage object under a new stable identity");
	efi_block_test_check(
		efi_block_test_invoke(domain,EFI_BLOCK_READ,args)==EFI_NO_MEDIA,
		"stale media This cannot select a re-published disk at the same kernel address"
	);
done:
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	if(disk){
		if(disk->disk.registry_registered)(void)remove_disk(&disk->disk);
		fat_test_disk_destroy(disk);
		free(disk);
	}
}
