/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"fat-selftest-private.h"
#include<kernel/mm/shmem.h>
#include<kernel/mm/vma.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>
#include<stdio.h>
#include<sys/statfs.h>
#include"../../../drivers/storage/block/loop-private.h"

extern void file_write_access_drop(file*fo);

typedef struct fat_gate_remount_test_state{
	gendisk*disk;
	bool exclusive;
	unsigned close_calls;
}fat_gate_remount_test_state;

static fs_driver fat_gate_remount_test_driver;

static int fat_gate_remount_test_close(filesystem*fs){
	fat_gate_remount_test_state*state=fs?fs->source:NULL;
	if(!state)return EINVAL;
	state->close_calls++;
	return EIO;
}

static int fat_gate_remount_test_fallback(filesystem*fs){
	fat_gate_remount_test_state*state=fs?fs->source:NULL;
	int r;
	if(!state||!state->disk)return EINVAL;
	if(!state->exclusive)return 0;
	r=blk_convert_range(state->disk,state,0,state->disk->capacity,true);
	if(!r)state->exclusive=false;
	return r;
}

static const fs_write_gate fat_gate_remount_test_write_gate={
	.fallback=fat_gate_remount_test_fallback,
	.remount_readonly=fat_gate_remount_test_close,
};

static bool fat_gate_check(bool ok,const char*what){
	if(!ok)log_error("FAT write gate: FAIL: %s",what);
	return ok;
}

/* A volume left mounted still uses the fixture, so it is kept, not freed. */
static void fat_gate_disk_free(fat_test_disk*td){
	if(!td)return;
	if(blk_claimed(&td->disk)){
		(void)fat_gate_check(false,"keep the disk of a volume that did not unmount");
		return;
	}
	fat_test_disk_destroy(td);
	free(td);
}

typedef enum fat_gate_loop_operation{
	FAT_GATE_LOOP_CONFIGURE_SLOT,
	FAT_GATE_LOOP_CONFIGURE_DIRECT,
	FAT_GATE_LOOP_DETACH,
}fat_gate_loop_operation;

typedef struct fat_gate_loop_copy{
	file*backing;
	char name[LO_NAME_SIZE];
	int result;
	completion done;
	fat_gate_loop_operation operation;
}fat_gate_loop_copy;

static void fat_gate_stop_probe(const char*name){
	gendisk*disk=blk_disk_get_by_name(name);
	if(!disk)return;
	blk_disk_probe_stop(disk);
	blk_disk_put(disk);
}

/* A loop disk outlives its binding: nothing else reopens it to probes. */
static void fat_gate_resume_probe(const char*name){
	gendisk*disk=blk_disk_get_by_name(name);
	if(!disk)return;
	uintn_t flags=spinlock_lock_irqsave(&disk->lifetime_lock);
	if(disk->probe_stopped){
		disk->probe_stopped=false;
		completion_reinit(&disk->probe_idle);
	}
	spinlock_unlock_irqrestore(&disk->lifetime_lock,flags);
	blk_disk_put(disk);
}

static int fat_gate_loop_copy_worker(void*arg){
	fat_gate_loop_copy*copy=arg;
	if(copy->operation==FAT_GATE_LOOP_DETACH){
		fat_gate_stop_probe(copy->name);
		if(!strcmp(copy->name,"loop1"))fat_gate_stop_probe("loop0");
		copy->result=loop_detach(copy->name);
	}else{
		struct loop_device_config config={
			.backing=copy->backing,
			.private_copy=true,
		};
		if(copy->operation==FAT_GATE_LOOP_CONFIGURE_SLOT)
			copy->result=loop_configure_slot(
				1,&config,copy->name,sizeof(copy->name)
			);
		else copy->result=loop_configure(
			&config,copy->name,sizeof(copy->name)
		);
	}
	complete(&copy->done);
	return 0;
}

static int fat_gate_loop_run_worker(fat_gate_loop_copy*copy,const char*name){
	task*worker;
	int r;
	completion_init(&copy->done,name);
	if(!(worker=task_create_kernel_ex(
		"fat-loop-private-operation",fat_gate_loop_copy_worker,copy,
		TASK_PRIORITY_DEFAULT,false
	)))return ENOMEM;
	if((r=task_start(worker)))return r;
	return wait_for_completion_timeout(&copy->done,5000);
}

static int fat_gate_loop_backed_private_copy(void){
	static uint8_t contents[4096];
	static uint8_t chunk[4096];
	fat_test_disk*td=NULL;
	fat_test_mount mount={0};
	static fat_gate_loop_copy copy;
	struct loop_device_config raw_config={0};
	struct loop_backing_info info;
	file*source_file=NULL,*image=NULL,*folder=NULL;
	filesystem*fs=NULL;
	gendisk*disk=NULL;
	char raw_loop[LO_NAME_SIZE]={0};
	size_t done;
	uint64_t image_bytes;
	bool raw_loop_configured=false,private_loop_configured=false;
	bool ok=true;
	int r=ENOMEM;
	memset(&copy,0,sizeof(copy));
	if(!(td=zalloc(sizeof(*td))))return ENOMEM;
	if(loop_backing_info("loop0",&info)||info.configured||
		loop_backing_info("loop1",&info)||info.configured){
		ok&=fat_gate_check(false,"loop0 and loop1 are free for the nested read test");
		r=EBUSY;
		goto out;
	}
	if((r=fat_test_disk_init(td,FAT_KIND_16)))goto out;
	if((r=fat_test_mount_open_options(td,&mount,"rw")))goto out;
	if((r=fat_test_create(mount.root,"loop-page.bin",&source_file)))goto close_seed;
	for(size_t i=0;i<sizeof(contents);i++)contents[i]=(uint8_t)(i*29U+7U);
	r=file_write(source_file,contents,sizeof(contents),&done);
	ok&=fat_gate_check(!r&&done==sizeof(contents),
		"write an unread FAT source file before the loop-backed mount");
	file_unref(source_file),source_file=NULL;
	if(!ok){r=EIO;goto close_seed;}
	r=fat_test_mount_close(&mount);
	if(r)goto out;
	image_bytes=td->disk.capacity*BLOCK_SECTOR_SIZE;
	if(image_bytes>SIZE_MAX){r=EOVERFLOW;goto out;}
	if((r=shmem_file_create("fat-loop-private-image",(size_t)image_bytes,
		FILE_READ|FILE_WRITE,&image)))goto out;
	for(uint64_t offset=0;offset<image_bytes;offset+=sizeof(chunk)){
		size_t length=(size_t)MIN((uint64_t)sizeof(chunk),image_bytes-offset);
		if((r=fat_test_image_read(td,offset,chunk,length))||
			(r=file_pwrite(image,(off_t)offset,chunk,length)))goto out;
	}
	shmem_allow_sealing(image);
	if((r=shmem_add_seals(image,
		SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW|SHMEM_SEAL_SEAL)))goto out;
	image->flags=FILE_READ;
	raw_config.backing=image,raw_config.read_only=true;
	if((r=loop_configure_slot(0,&raw_config,raw_loop,sizeof(raw_loop))))goto out;
	raw_loop_configured=true;
	ok&=fat_gate_check(!strcmp(raw_loop,"loop0"),
		"mount the uncached source filesystem from loop0");
	if(!ok){r=EIO;goto out;}
	disk=blk_disk_get_by_name("loop0");
	if(!disk){r=ENODEV;goto out;}
	if((r=file_mkdir(filesystem_get_root(),&folder,"fat-loop-private-ro",0755)))
		goto out;
	r=filesystem_mount_ex(folder,"fat","fat-loop-private-ro",disk,
		MS_RDONLY,"ro",&fs);
	blk_disk_put(disk),disk=NULL;
	if(r)goto out;
	r=file_open(folder,&source_file,"loop-page.bin",FILE_READ);
	if(r)goto out;
	copy.backing=source_file;
	copy.operation=FAT_GATE_LOOP_CONFIGURE_SLOT;
	r=fat_gate_loop_run_worker(&copy,"fat-loop-private-copy");
	if(r==ETIMEDOUT){
		fat_gate_check(false,
			"loop1 private copy completes without a loop-lock self-deadlock");
		/* The blocked worker owns loop_lock; let this isolated guest shut down. */
		return ETIMEDOUT;
	}
	if(r){ok&=fat_gate_check(false,"start the loop1 private-copy worker");goto out;}
	r=copy.result;
	ok&=fat_gate_check(!r,
		"loop1 private copy reads an uncached file from the loop0 filesystem");
	if(r)goto out;
	private_loop_configured=true;
	ok&=fat_gate_check(!strcmp(copy.name,"loop1"),
		"configure loop1 from the loop0-backed source file");
	/* Make detach release the last source-file reference held by this test. */
	file_unref(source_file),source_file=NULL;
	copy.operation=FAT_GATE_LOOP_DETACH;
	strlcpy(copy.name,"loop1",sizeof(copy.name));
	r=fat_gate_loop_run_worker(&copy,"fat-loop-private-detach");
	if(r==ETIMEDOUT){
		fat_gate_check(false,
			"detach releases the final loop source guard without deadlocking");
		return ETIMEDOUT;
	}
	if(r){ok&=fat_gate_check(false,"start detach of the private loop");goto out;}
	r=copy.result;
	ok&=fat_gate_check(!r,"detach the private loop after nested source reads");
	if(r)goto out;
	private_loop_configured=false;

	r=file_open(folder,&source_file,"loop-page.bin",FILE_READ);
	ok&=fat_gate_check(!r,"open a source file for non-slot loop configuration");
	if(r)goto out;
	copy.backing=source_file;
	copy.name[0]=0;
	copy.operation=FAT_GATE_LOOP_CONFIGURE_DIRECT;
	r=fat_gate_loop_run_worker(&copy,"fat-loop-private-configure-direct");
	if(r==ETIMEDOUT){
		fat_gate_check(false,
			"non-slot loop_configure completes without a loop-lock deadlock");
		return ETIMEDOUT;
	}
	if(r){ok&=fat_gate_check(false,"start non-slot loop configuration");goto out;}
	r=copy.result;
	if(!r)private_loop_configured=true;
	ok&=fat_gate_check(!r&&!strcmp(copy.name,"loop1"),
		"configure a private loop copy through the non-slot path");
	if(r)goto out;
	file_unref(source_file),source_file=NULL;
	copy.operation=FAT_GATE_LOOP_DETACH;
	strlcpy(copy.name,"loop1",sizeof(copy.name));
	r=fat_gate_loop_run_worker(&copy,"fat-loop-private-detach-direct");
	if(r==ETIMEDOUT){
		fat_gate_check(false,
			"non-slot detach releases the final source guard without deadlocking");
		return ETIMEDOUT;
	}
	if(r){ok&=fat_gate_check(false,"start detach of the non-slot private loop");goto out;}
	r=copy.result;
	ok&=fat_gate_check(!r,
		"detach the non-slot private loop after its final source unref");
	if(r)goto out;
	private_loop_configured=false;
	r=ok?0:EIO;
out:
	if(disk)blk_disk_put(disk);
	if(private_loop_configured){
		fat_gate_stop_probe("loop1");
		(void)loop_detach("loop1");
	}
	if(source_file)file_unref(source_file);
	if(fs&&folder)(void)filesystem_umount(folder);
	if(folder){
		(void)file_remove(folder);
		file_unref(folder);
	}
	if(raw_loop_configured){
		fat_gate_stop_probe("loop0");
		(void)loop_detach("loop0");
	}
	fat_gate_resume_probe("loop0");
	fat_gate_resume_probe("loop1");
	if(image)file_unref(image);
	if(mount.fs)(void)fat_test_mount_close(&mount);
	fat_gate_disk_free(td);
	return r;
close_seed:
	if(source_file)file_unref(source_file),source_file=NULL;
	if(mount.fs)(void)fat_test_mount_close(&mount);
	goto out;
}

static int fat_gate_mount(
	fat_test_disk*td,const char*name,const char*options,uint64_t flags,
	file**folder_out,filesystem**fs_out
){
	file*folder=NULL;
	int r=file_mkdir(filesystem_get_root(),&folder,name,0755);
	if(r)return r;
	r=filesystem_mount_ex(folder,"fat",name,&td->disk,flags,options,fs_out);
	if(r){
		(void)file_remove(folder);
		file_unref(folder);
		return r;
	}
	*folder_out=folder;
	return 0;
}

static int fat_gate_default_readonly(fat_kind kind,const char*name){
	fat_test_disk*td=zalloc(sizeof(*td));
	file*folder=NULL,*fo=NULL;
	filesystem*fs=NULL;
	struct statfs st;
	unsigned writes_before;
	bool ok=true;
	int r=ENOMEM;
	if(!td)return ENOMEM;
	r=fat_test_disk_init(td,kind);
	if(r)goto out;
	writes_before=td->submits-td->reads;
	r=fat_gate_mount(td,name,NULL,0,&folder,&fs);
	if(r)goto out;
	ok&=fat_gate_check((fs->mount_flags&MS_RDONLY)&&!fs->write_admitted,
		"clean FAT block mounts are read-only without rw consent");
	ok&=fat_gate_check(!file_statfs(folder,&st)&&(st.f_flags&ST_RDONLY),
		"default read-only FAT statfs reports ST_RDONLY");
	r=file_create(folder,&fo,"blocked",FILE_RW,0600);
	ok&=fat_gate_check(r==EROFS&&!fo,
		"default read-only FAT refuses metadata creation");
	if(fo)file_unref(fo),fo=NULL;
	ok&=fat_gate_check(td->submits-td->reads==writes_before,
		"default read-only FAT mount and blocked create do not write media");
	ok&=fat_gate_check(!filesystem_umount(folder),
		"unmount default read-only FAT");
	(void)file_remove(folder);
	file_unref(folder),folder=NULL,fs=NULL;
	r=ok?0:EIO;
out:
	if(fo)file_unref(fo);
	if(folder){
		if(fs)(void)filesystem_umount(folder);
		(void)file_remove(folder);
		file_unref(folder);
	}
	fat_gate_disk_free(td);
	return r;
}

static int fat_gate_volatile_media(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	file*folder=NULL,*fo=NULL;
	filesystem*fs=NULL;
	struct statfs st;
	size_t done=0;
	bool published=false,ok=true;
	int r=ENOMEM;
	if(!td)return ENOMEM;
	r=fat_test_disk_init(td,FAT_KIND_16);
	if(r)goto out;
	td->disk.private_copy=false;
	td->disk.registered=false;
	r=blk_disk_test_publish(&td->disk);
	if(r)goto out;
	published=true;
	blk_disk_probe_stop(&td->disk);
	r=fat_gate_mount(td,"fat-gate-user-volatile","volatile",MS_RDONLY,
		&folder,&fs);
	ok&=fat_gate_check(r==EINVAL&&!fs,
		"non-private block media rejects user volatile without a claim");
	ok&=fat_gate_check(!blk_claimed(&td->disk),
		"rejected volatile media acquires no block claim");
	if(folder){
		if(fs)(void)filesystem_umount(folder);
		(void)file_remove(folder);
		file_unref(folder),folder=NULL,fs=NULL;
	}
	r=blk_disk_test_unpublish(&td->disk);
	ok&=fat_gate_check(!r,"unpublish non-private volatile fixture");
	if(r)goto out;
	published=false;
	if(blk_claimed(&td->disk))goto out;
	fat_test_disk_destroy(td);
	r=fat_test_disk_init(td,FAT_KIND_16);
	if(r)goto out;
	td->disk.registered=false;
	r=blk_disk_test_publish(&td->disk);
	if(r)goto out;
	published=true;
	blk_disk_probe_stop(&td->disk);
	r=fat_gate_mount(td,"fat-gate-private-volatile","rw,volatile",0,
		&folder,&fs);
	if(r)goto out;
	ok&=fat_gate_check(fs->volatile_media&&fs->write_admitted&&
		filesystem_mount_has_option(fs,"volatile"),
		"registered private media accepts the kernel volatile mount option");
	ok&=fat_gate_check(!file_statfs(folder,&st)&&(st.f_flags&ST_VOLATILE),
		"private volatile media is reported through statfs");
	ok&=fat_gate_check(!file_create(folder,&fo,"volatile",FILE_RW,0600)&&
		!file_write_at(fo,0,"volatile",8,&done)&&done==8,
		"private volatile FAT accepts an admitted write");
	if(fo)file_unref(fo),fo=NULL;
	ok&=fat_gate_check(!filesystem_umount(folder),
		"unmount private volatile FAT");
	(void)file_remove(folder);
	file_unref(folder),folder=NULL,fs=NULL;
	r=ok?0:EIO;
out:
	if(fo)file_unref(fo);
	if(folder){
		if(fs)(void)filesystem_umount(folder);
		(void)file_remove(folder);
		file_unref(folder);
	}
	if(published){
		blk_disk_probe_stop(&td->disk);
		int unpublish=blk_disk_test_unpublish(&td->disk);
		if(unpublish){
			log_error("FAT volatile test disk unpublish failed: %d",unpublish);
			r=unpublish;
		}
	}
	fat_gate_disk_free(td);
	return r;
}

static int fat_gate_readonly_fallback(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	file*folder=NULL,*fo=NULL;
	filesystem*fs=NULL;
	struct statfs st;
	unsigned writes_before;
	bool ok=true;
	int r=ENOMEM;
	if(!td)return ENOMEM;
	r=fat_test_disk_init(td,FAT_KIND_12);
	if(r)goto out;
	writes_before=td->submits-td->reads;
	r=fat_gate_mount(td,"fat-gate-ro",NULL,0,&folder,&fs);
	if(r)goto out;
	ok&=fat_gate_check(fs&&(fs->mount_flags&MS_RDONLY)&&!fs->write_admitted,
		"FAT12 mounts read-only by default");
	ok&=fat_gate_check(td->submits-td->reads==writes_before,
		"default read-only FAT12 mount does not write media");
	ok&=fat_gate_check(!file_statfs(folder,&st)&&(st.f_flags&ST_RDONLY),
		"FAT12 statfs reports read-only");
	ok&=fat_gate_check(filesystem_remount(folder,MS_REMOUNT)==EROFS,
		"FAT12 fallback cannot be remounted writable");
	ok&=fat_gate_check(file_create(folder,&fo,"blocked",FILE_RW,0600)==EROFS,
		"FAT12 refuses file creation");
	ok&=fat_gate_check(fs->drv->write_gate->fallback(fs)==0&&
		blk_claimed(&td->disk),
		"repeated FAT12 fallback keeps the already-shared claim intact");
	ok&=fat_gate_check(filesystem_umount(folder)==0,"unmount read-only FAT12");
	(void)file_remove(folder);
	if(folder)file_unref(folder),folder=NULL;
	fs=NULL;
	writes_before=td->submits-td->reads;
	r=fat_gate_mount(td,"fat-gate-rw12","rw",0,&folder,&fs);
	ok&=fat_gate_check(r==EROFS&&!fs,
		"FAT12 rejects explicit rw until its write branch lands");
	ok&=fat_gate_check(td->submits-td->reads==writes_before&&
		!blk_claimed(&td->disk),
		"FAT12 explicit rw rejection leaves media and claims untouched");
	r=ok?0:EIO;
out:
	if(fo)file_unref(fo);
	if(folder){
		if(fs)(void)filesystem_umount(folder);
		(void)file_remove(folder);
		file_unref(folder);
	}
	fat_gate_disk_free(td);
	return r;
}

static int fat_gate_forced_write(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	file*folder=NULL;
	filesystem*fs=NULL;
	bool ok=true;
	int r=ENOMEM;
	if(!td)return ENOMEM;
	r=fat_test_disk_init(td,FAT_KIND_12);
	if(r)goto out;
	r=fat_gate_mount(td,"fat-gate-rw","rw,force",0,&folder,&fs);
	ok&=fat_gate_check(r==EROFS&&!fs,
		"FAT12 stays EROFS until its writer is implemented");
	ok&=fat_gate_check(!blk_claimed(&td->disk),
		"failed writable mount releases its block claim");
	if(folder){
		file_unref(folder);
		folder=NULL;
	}
	/* A read-only device must also reject an explicit writable request. */
	if(blk_claimed(&td->disk))goto out;
	fat_test_disk_destroy(td);
	r=fat_test_disk_init(td,FAT_KIND_16);
	if(r)goto out;
	td->disk.read_only=true;
	r=fat_gate_mount(td,"fat-gate-media-rw","rw",0,&folder,&fs);
	ok&=fat_gate_check(r==EROFS&&!fs,
		"FAT rejects a writable mount on a read-only block device");
	ok&=fat_gate_check(!blk_claimed(&td->disk),
		"read-only FAT16 rejection acquires no block claim");
	r=ok?0:EIO;
out:
	if(folder){
		if(fs)(void)filesystem_umount(folder);
		(void)file_remove(folder);
		file_unref(folder);
	}
	fat_gate_disk_free(td);
	return r;
}

static int fat_gate_dirty_volume(fat_kind kind,const char*tag){
	fat_test_disk*td=zalloc(sizeof(*td));
	file*folder=NULL;
	filesystem*fs=NULL;
	uint32_t dirty=kind==FAT_KIND_16?0x7fffU:0x07ffffffU;
	uint32_t clean=kind==FAT_KIND_16?0x8000U:0x08000000U;
	uint32_t state=0;
	unsigned writes_before;
	char name[FILE_NAME_MAX];
	bool ok=true;
	int r=ENOMEM;
	if(!td)return ENOMEM;
	r=fat_test_disk_init(td,kind);
	if(r)goto out;
	r=fat_test_image_entry(td,kind,1,dirty);
	if(r)goto out;
	writes_before=td->submits-td->reads;
	snprintf(name,sizeof(name),"%s-default",tag);
	r=fat_gate_mount(td,name,NULL,0,&folder,&fs);
	if(r)goto out;
	ok&=fat_gate_check(fs&&(fs->mount_flags&MS_RDONLY)&&
		!fs->write_admitted,"dirty default mount falls back read-only");
	ok&=fat_gate_check(td->submits-td->reads==writes_before,
		"dirty default mount does not repair or write the volume");
	ok&=fat_gate_check(!fat_test_image_entry_get(td,kind,0,1,&state)&&
		!(state&clean),"dirty default mount preserves the on-media dirty bit");
	int shared_token;
	int claim_result=blk_claim_range_shared(&td->disk,&shared_token,0,
		td->disk.capacity);
	ok&=fat_gate_check(!claim_result,
		"dirty fallback downgrades the exclusive claim to shared");
	if(!claim_result)blk_release_range(&td->disk,&shared_token,0,td->disk.capacity);
	ok&=fat_gate_check(!filesystem_umount(folder),
		"unmount dirty read-only FAT volume");
	(void)file_remove(folder);
	file_unref(folder),folder=NULL,fs=NULL;
	if(blk_claimed(&td->disk))goto out;
	fat_test_disk_destroy(td);
	r=fat_test_disk_init(td,kind);
	if(r)goto out;
	r=fat_test_image_entry(td,kind,1,dirty);
	if(r)goto out;
	snprintf(name,sizeof(name),"%s-explicit-rw",tag);
	r=fat_gate_mount(td,name,"rw",0,&folder,&fs);
	if(r)goto out;
	ok&=fat_gate_check(fs->write_admitted&&
		!(fs->mount_flags&MS_RDONLY),
		"explicit rw admits dirty FAT recovery");
	ok&=fat_gate_check(!fat_test_image_entry_get(td,kind,0,1,&state)&&
		!(state&clean),"explicit rw persists the dirty marker during recovery");
	ok&=fat_gate_check(!filesystem_umount(folder),
		"cleanly unmount explicit-rw FAT recovery");
	(void)file_remove(folder);
	file_unref(folder),folder=NULL,fs=NULL;
	ok&=fat_gate_check(!fat_test_image_entry_get(td,kind,0,1,&state)&&
		(state&clean),"explicit-rw recovery marks the volume clean at unmount");
	r=ok?0:EIO;
out:
	if(folder){
		if(fs)(void)filesystem_umount(folder);
		(void)file_remove(folder);
		file_unref(folder);
	}
	fat_gate_disk_free(td);
	return r;
}

static int fat_gate_poison(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	file*folder=NULL,*fo=NULL,*second=NULL;
	filesystem*fs=NULL;
	bool ok=true;
	size_t done=0;
	int r=ENOMEM;
	if(!td)return ENOMEM;
	r=fat_test_disk_init(td,FAT_KIND_16);
	if(r)goto out;
	r=fat_gate_mount(td,"fat-gate-poison","rw",0,&folder,&fs);
	if(r)goto out;
	ok&=fat_gate_check(!(fs->mount_flags&MS_RDONLY)&&fs->write_admitted,
		"clean FAT16 mounts writable");
	filesystem_write_failed(fs,ESTALE);
	ok&=fat_gate_check(!fs->poisoned&&!(fs->mount_flags&MS_RDONLY)&&
		fs->write_admitted,"stale media handles do not poison a mounted filesystem");
	ok&=fat_gate_check(!file_create(folder,&fo,"alive",FILE_RW,0600)&&
		!file_write_at(fo,0,"ok",2,&done)&&done==2,
		"clean FAT16 writes before the injected failure");
	td->fail_write_from=0;
	ok&=fat_gate_check(file_write_at(fo,0,"x",1,&done)==EIO,
		"injected FAT write failure returns EIO");
	ok&=fat_gate_check(fs->poisoned&&fs->write_stopped&&
		(file_mount_flags(fo)&MS_RDONLY),
		"unrecoverable FAT write error poisons the mount");
	ok&=fat_gate_check(file_create(folder,&second,"blocked",FILE_RW,0600)==EROFS,
		"poisoned FAT rejects later metadata writes");
	ok&=fat_gate_check(file_write_at(fo,0,"y",1,&done)==EROFS,
		"poisoned FAT rejects later data writes");
	if(fo){
		file_unref(fo);
		fo=NULL;
	}
	if(second){
		file_unref(second);
		second=NULL;
	}
	ok&=fat_gate_check(filesystem_umount(folder)==0,"unmount poisoned FAT16");
	(void)file_remove(folder);
	if(folder)file_unref(folder);
	folder=NULL;
	r=ok?0:EIO;
out:
	if(fo)file_unref(fo);
	if(second)file_unref(second);
	if(folder)file_unref(folder);
	fat_gate_disk_free(td);
	return r;
}

static int fat_gate_nongated(void){
	file*folder=NULL,*fo=NULL;
	filesystem*fs=NULL;
	size_t done=0;
	bool ok=true;
	int r=ENOMEM;
	r=file_mkdir(filesystem_get_root(),&folder,"fat-gate-nongated",0755);
	if(r)goto out;
	r=filesystem_mount(folder,"tmpfs","fat-gate-nongated",NULL,&fs);
	if(r)goto out;
	filesystem_write_failed(fs,EIO);
	ok&=fat_gate_check(!fs->poisoned&&!fs->write_stopped&&
		!(fs->mount_flags&MS_RDONLY)&&!(fs->fixed_flags&MS_RDONLY),
		"driver write errors do not poison non-gated mounts");
	ok&=fat_gate_check(!file_create(folder,&fo,"alive",FILE_RW,0600)&&
		!file_write_at(fo,0,"ok",2,&done)&&done==2,
		"non-gated mounts keep accepting writes");
	if(fo){file_unref(fo);fo=NULL;}
	ok&=fat_gate_check(filesystem_umount(folder)==0,
		"unmount non-gated tmpfs after write failure");
	(void)file_remove(folder);
	r=ok?0:EIO;
out:
	if(fo)file_unref(fo);
	if(folder){
		if(fs&&filesystem_umount(folder))ok=false;
		(void)file_remove(folder);
		file_unref(folder);
	}
	return r;
}

static int fat_gate_remount_readonly(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	file*folder=NULL,*fo=NULL;
	filesystem*fs=NULL;
	size_t done=0;
	uint32_t state=0;
	int shared_token;
	bool ok=true;
	int r=ENOMEM;
	if(!td)return ENOMEM;
	r=fat_test_disk_init(td,FAT_KIND_16);
	if(r)goto out;
	r=fat_gate_mount(td,"fat-gate-remount","rw",0,&folder,&fs);
	if(r)goto out;
	ok&=fat_gate_check(!file_create(folder,&fo,"roundtrip",FILE_RW,0600)&&
		!file_write_at(fo,0,"durable",7,&done)&&done==7,
		"writable FAT session writes before read-only remount");
	if(fo)file_unref(fo),fo=NULL;
	ok&=fat_gate_check(!filesystem_remount(folder,MS_REMOUNT|MS_RDONLY)&&
		(fs->mount_flags&MS_RDONLY)&&fs->write_stopped,
		"RW-to-RO remount closes the FAT write session");
	ok&=fat_gate_check(!fat_test_image_entry_get(td,FAT_KIND_16,0,1,&state)&&
		(state&0x8000U),"FAT remount persists a clean volume marker");
	int claim_result=blk_claim_range_shared(&td->disk,&shared_token,0,
		td->disk.capacity);
	ok&=fat_gate_check(!claim_result,
		"FAT remount downgrades the exclusive claim to shared");
	if(!claim_result)blk_release_range(&td->disk,&shared_token,0,td->disk.capacity);
	ok&=fat_gate_check(filesystem_remount(folder,MS_REMOUNT)==EROFS,
		"FAT does not upgrade a read-only remount to RW");
	ok&=fat_gate_check(filesystem_umount(folder)==0,
		"unmount FAT after read-only remount");
	(void)file_remove(folder);
	file_unref(folder),folder=NULL,fs=NULL;
	r=ok?0:EIO;
out:
	if(fo)file_unref(fo);
	if(folder){
		if(fs)(void)filesystem_umount(folder);
		(void)file_remove(folder);
		file_unref(folder);
	}
	fat_gate_disk_free(td);
	return r;
}

static int fat_gate_remount_close_failure(void){
	static const uintn_t map_address=0x3b100000U;
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_gate_remount_test_state state={0};
	file*folder=NULL,*fo=NULL;
	filesystem*fs=NULL;
	mm_struct*mm=NULL;
	unsigned char value=0x5a,readback=0;
	size_t done=0;
	int shared_token;
	bool claimed=false,ok=true;
	int r=ENOMEM;
	if(!td)return ENOMEM;
	r=fat_test_disk_init(td,FAT_KIND_16);
	if(r)goto out;
	state.disk=&td->disk;
	r=blk_claim_range(&td->disk,&state,0,td->disk.capacity);
	if(r)goto out;
	claimed=state.exclusive=true;
	r=file_mkdir(filesystem_get_root(),&folder,"fat-gate-remount-error",0755);
	if(r)goto out;
	r=filesystem_mount(folder,"tmpfs","fat-gate-remount-error",NULL,&fs);
	if(r)goto out;
	r=file_create(folder,&fo,"mapped",FILE_RW,0600);
	if(r)goto out;
	r=file_truncate(fo,PAGE_SIZE);
	if(!r)r=file_write_at(fo,0,&value,sizeof(value),&done);
	if(r||done!=sizeof(value))goto out;
	mm=mm_new();
	if(!mm){r=ENOMEM;goto out;}
	r=mm_map_area(mm,map_address,PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,fo,0);
	if(!r)r=mm_copy_from_user(mm,&readback,map_address,sizeof(readback));
	ok&=fat_gate_check(!r&&readback==value&&mm->mapped_pages==1,
		"populate a shared writable mapping before a failed remount");
	if(!ok){r=EIO;goto out;}
	file_write_access_drop(fo);
	fo->flags=FILE_READ;
	fs_driver*tmpfs=fs_driver_lookup("tmpfs");
	if(!tmpfs){r=ENODEV;goto out;}
	fat_gate_remount_test_driver=*tmpfs;
	strlcpy(fat_gate_remount_test_driver.name,"fat-remount-test",
		sizeof(fat_gate_remount_test_driver.name));
	fat_gate_remount_test_driver.write_gate=&fat_gate_remount_test_write_gate;
	fs->drv=&fat_gate_remount_test_driver;
	fs->source=&state;
	fs->explicit_rw=true;
	fs->write_gate_required=true;
	__atomic_store_n(&fs->write_admitted,true,__ATOMIC_RELEASE);
	r=filesystem_remount(folder,MS_REMOUNT|MS_RDONLY);
	ok&=fat_gate_check(r==EIO&&state.close_calls==1,
		"core remount propagates one gate close failure");
	ok&=fat_gate_check(fs->poisoned&&fs->write_stopped&&
		(fs->mount_flags&MS_RDONLY),
		"failed gate close commits a poisoned read-only mount");
	ok&=fat_gate_check(!state.exclusive,
		"failed gate close converts the exclusive media claim");
	ok&=fat_gate_check(mm->mapped_pages==0,
		"failed gate close revokes shared writable file mappings");
	if(mm->mapped_pages==0)
		ok&=fat_gate_check(mm_copy_to_user(mm,map_address,&value,sizeof(value))!=0,
			"revoked writable mapping cannot refault after remount failure");
	r=blk_claim_range_shared(&td->disk,&shared_token,0,td->disk.capacity);
	ok&=fat_gate_check(!r,
		"another reader can claim media after failed remount fallback");
	if(!r)blk_release_range(&td->disk,&shared_token,0,td->disk.capacity);
	r=ok?0:EIO;
out:
	if(mm){
		(void)mm_unmap_area(mm,map_address,PAGE_SIZE);
		mm_unref(mm);
	}
	if(fo)file_unref(fo);
	if(folder){
		if(fs)(void)filesystem_umount(folder);
		(void)file_remove(folder);
		file_unref(folder);
	}
	if(claimed)blk_release_range(&td->disk,&state,0,td->disk.capacity);
	fat_gate_disk_free(td);
	return r;
}

static int fat_gate_remount_claim_failure(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	file*folder=NULL;
	filesystem*fs=NULL;
	fat_super*sb;
	uint64_t claim_start;
	uint32_t state=0;
	bool ok=true;
	int r=ENOMEM;
	if(!td)return ENOMEM;
	r=fat_test_disk_init(td,FAT_KIND_16);
	if(r)goto out;
	r=fat_gate_mount(td,"fat-gate-claim-failure","rw",0,&folder,&fs);
	if(r)goto out;
	sb=fs->userdata;
	ok&=fat_gate_check(sb&&sb->dirty,
		"writable FAT marks the volume dirty before remount");
	if(!sb)goto failed;
	r=fs->drv->fs_sync?fs->drv->fs_sync(fs):0;
	if(r)goto out;
	claim_start=sb->claim_start;
	sb->claim_start++;
	r=fs->drv->write_gate->remount_readonly(fs);
	ok&=fat_gate_check(r==EINVAL,
		"FAT remount reports a failed range-claim conversion");
	r=fat_test_image_entry_get(td,FAT_KIND_16,0,1,&state);
	ok&=fat_gate_check(!r&&sb->dirty&&!(state&0x8000U),
		"failed FAT claim conversion leaves the on-media dirty marker set");
	sb->claim_start=claim_start;
	filesystem_write_fallback(fs);
	r=fs->drv->write_gate->fallback(fs);
	ok&=fat_gate_check(!r&&sb->shared_claim&&sb->read_only,
		"restore read-only cleanup after the failed conversion");
	ok&=fat_gate_check(!filesystem_umount(folder),
		"unmount FAT after failed claim conversion");
	(void)file_remove(folder);
	file_unref(folder),folder=NULL,fs=NULL;
	r=ok?0:EIO;
	goto out;
failed:
	r=EIO;
out:
	if(folder){
		if(fs)(void)filesystem_umount(folder);
		(void)file_remove(folder);
		file_unref(folder);
	}
	fat_gate_disk_free(td);
	return r;
}

static int fat_gate_selftest(void){
	int r=0,e;
	if((e=fat_gate_readonly_fallback())&&!r)r=e;
	if((e=fat_gate_default_readonly(FAT_KIND_16,"fat-gate-default16"))&&!r)r=e;
	if((e=fat_gate_default_readonly(FAT_KIND_32,"fat-gate-default32"))&&!r)r=e;
	if((e=fat_gate_forced_write())&&!r)r=e;
	if((e=fat_gate_volatile_media())&&!r)r=e;
	if((e=fat_gate_dirty_volume(FAT_KIND_16,"fat-gate-dirty16"))&&!r)r=e;
	if((e=fat_gate_dirty_volume(FAT_KIND_32,"fat-gate-dirty32"))&&!r)r=e;
	if((e=fat_gate_remount_readonly())&&!r)r=e;
	if((e=fat_gate_remount_close_failure())&&!r)r=e;
	if((e=fat_gate_remount_claim_failure())&&!r)r=e;
	if((e=fat_gate_poison())&&!r)r=e;
	if((e=fat_gate_nongated())&&!r)r=e;
	if((e=fat_gate_loop_backed_private_copy())&&!r)r=e;
	log_info("FAT write gate self test: %s",r?"failed":"passed");
	return r;
}

REGISTER_DRIVER_SELFTEST(fat_gate,"fat-gate",
	"FAT read-only fallback, forced-write rejection and write poisoning",
	fat_gate_selftest,SELFTEST_DEFAULT);
