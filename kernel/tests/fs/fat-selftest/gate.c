/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"fat-selftest-private.h"
#include<kernel/tests/selftest.h>
#include<stdio.h>
#include<sys/statfs.h>

static bool fat_gate_check(bool ok,const char*what){
	if(!ok)log_error("FAT write gate: FAIL: %s",what);
	return ok;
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

static int fat_gate_readonly_fallback(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	file*folder=NULL,*fo=NULL;
	filesystem*fs=NULL;
	struct statfs st;
	bool ok=true;
	int r=ENOMEM;
	if(!td)return ENOMEM;
	r=fat_test_disk_init(td,FAT_KIND_12);
	if(r)goto out;
	r=fat_gate_mount(td,"fat-gate-ro",NULL,0,&folder,&fs);
	if(r)goto out;
	ok&=fat_gate_check(fs&&(fs->mount_flags&MS_RDONLY)&&
		(fs->fixed_flags&MS_RDONLY)&&!fs->write_admitted,
		"FAT12 mounts read-only by default");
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
	if(folder)file_unref(folder);
	folder=NULL;
	r=ok?0:EIO;
out:
	if(fo)file_unref(fo);
	if(folder){
		if(fs)(void)filesystem_umount(folder);
		(void)file_remove(folder);
		file_unref(folder);
	}
	fat_test_disk_destroy(td);
	free(td);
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
	td->disk.read_only=true;
	r=fat_gate_mount(td,"fat-gate-media-rw","rw",0,&folder,&fs);
	ok&=fat_gate_check(r==EROFS&&!fs,
		"FAT rejects a writable mount on a read-only block device");
	td->disk.private_copy=false;
	r=fat_gate_mount(td,"fat-gate-user-volatile","volatile",MS_RDONLY,
		&folder,&fs);
	ok&=fat_gate_check(r==EINVAL&&!fs,
		"user volatile option is rejected for non-private media");
	ok&=fat_gate_check(!blk_claimed(&td->disk),
		"rejected volatile option acquires no media claim");
	r=ok?0:EIO;
out:
	if(folder){
		if(fs)(void)filesystem_umount(folder);
		(void)file_remove(folder);
		file_unref(folder);
	}
	fat_test_disk_destroy(td);
	free(td);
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
	fat_test_disk_destroy(td);
	free(td);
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
	r=fat_gate_mount(td,"fat-gate-poison",NULL,0,&folder,&fs);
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
	fat_test_disk_destroy(td);
	free(td);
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
	fat_test_disk_destroy(td);
	free(td);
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
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int fat_gate_selftest(void){
	int r=0,e;
	if((e=fat_gate_readonly_fallback())&&!r)r=e;
	if((e=fat_gate_forced_write())&&!r)r=e;
	if((e=fat_gate_dirty_volume(FAT_KIND_16,"fat-gate-dirty16"))&&!r)r=e;
	if((e=fat_gate_dirty_volume(FAT_KIND_32,"fat-gate-dirty32"))&&!r)r=e;
	if((e=fat_gate_remount_readonly())&&!r)r=e;
	if((e=fat_gate_remount_claim_failure())&&!r)r=e;
	if((e=fat_gate_poison())&&!r)r=e;
	if((e=fat_gate_nongated())&&!r)r=e;
	log_info("FAT write gate self test: %s",r?"failed":"passed");
	return r;
}

REGISTER_DRIVER_SELFTEST(fat_gate,"fat-gate",
	"FAT read-only fallback, forced-write rejection and write poisoning",
	fat_gate_selftest,SELFTEST_DEFAULT);
