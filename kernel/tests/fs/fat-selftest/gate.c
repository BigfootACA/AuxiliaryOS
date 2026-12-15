/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"fat-selftest-private.h"
#include<kernel/tests/selftest.h>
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
	ok&=fat_gate_check(filesystem_umount(folder)==0,"unmount read-only FAT12");
	if(folder)file_unref(folder);
	folder=NULL;
	r=ok?0:EIO;
out:
	if(fo)file_unref(fo);
	if(folder)file_unref(folder);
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
	ok&=fat_gate_check(r==EROFS&&!fs,"FAT12 rejects an explicit writable mount");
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
	r=ok?0:EIO;
out:
	if(folder)file_unref(folder);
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
	r=fat_gate_mount(td,"fat-gate-poison","volatile",0,&folder,&fs);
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
	r=ok?0:EIO;
out:
	if(fo)file_unref(fo);
	if(folder){
		if(fs&&filesystem_umount(folder))ok=false;
		file_unref(folder);
	}
	return r;
}

static int fat_gate_selftest(void){
	int r=0,e;
	if((e=fat_gate_readonly_fallback())&&!r)r=e;
	if((e=fat_gate_forced_write())&&!r)r=e;
	if((e=fat_gate_poison())&&!r)r=e;
	if((e=fat_gate_nongated())&&!r)r=e;
	log_info("FAT write gate self test: %s",r?"failed":"passed");
	return r;
}

REGISTER_DRIVER_SELFTEST(fat_gate,"fat-gate",
	"FAT read-only fallback, forced-write rejection and write poisoning",
	fat_gate_selftest,SELFTEST_DEFAULT);
