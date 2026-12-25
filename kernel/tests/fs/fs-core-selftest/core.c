/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Filesystem self test
 *
 * Enable with fs_selftest=1 on the kernel command line.
 *
 */

#include "fs-core-selftest-private.h"
#include <kernel/ns/mnt.h>
#include <kernel/ns/nsproxy.h>
#include <kernel/task/task.h>
#include <kernel/task/task-api.h>
#include <kernel/task/handoff.h>
#include <kernel/task/signal.h>
#include <kernel/task/sync.h>
#include <kernel/task/exec.h>
#include <kernel/task/syscall.h>
#include <kernel/task/fd.h>
#include <kernel/task/fs.h>
#include <kernel/soc/cpu.h>
#include <kernel/net/socket.h>
#include <kernel/mm/vma.h>
#include <elf.h>
#include <elf-native.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/mount.h>
#include <fcntl.h>
#ifdef CONFIG_MODULES
#include <kernel/core/module.h>
#endif
#include "../../../uefi/providers/filesystem/filesystem-private.h"

#define TEST_MS_SYNC 4

size_t passed=0,failed=0;

#define MOUNT_RESTART_TEST_COUNT_MAX 2U

typedef struct retry_deadline_observation{
	task*worker;
	uint64_t deadline,expired;
	unsigned count;
}retry_deadline_observation;

static void retry_deadline_expired(void*data,uint64_t deadline,uint64_t expired){
	retry_deadline_observation*observed=data;
	if(task_current()!=observed->worker)return;
	observed->deadline=deadline,observed->expired=expired;
	observed->count++;
}

static bool retry_deadline_valid(const retry_deadline_observation*observed){
	/* The waiting test task can resume well after the retry task gives up. */
	return observed->count==1&&observed->deadline&&observed->expired>=observed->deadline;
}

void check(bool ok,const char*what){
	if(ok){
		passed++;
		log_debug("pass: %s",what);
		return;
	}
	failed++;
	log_error("FAIL: %s",what);
}

static void check_open(const char*path,int expect,const char*what){
	int r;
	file*fo=NULL;
	r=file_open(NULL,&fo,path,FILE_READ);
	check(r==expect,what);
	if(r!=0&&fo)log_error("%s: got a handle back on failure",what);
	if(fo)file_unref(fo);
}

extern int syscall_file_stat(file*fo,struct stat*status);

static void test_arm_fstatat64(void);

void test_path(void){
	file*fo=NULL;
	file*parent=NULL,*child=NULL,*deep=NULL;
	char buff[FILE_PATH_MAX];
	// the root is the one file whose path is just the separator
	check(file_get_path(filesystem_get_root(),buff,sizeof(buff))!=NULL,"path of root");
	check(strcmp(buff,"/")==0,"root path is /");
	check(file_get_path(filesystem_get_root(),buff,1)!=NULL&&buff[0]==0,
		"root path still fits its minimum output");
	if(file_open(NULL,&fo,"/usr/lib/libc.so",FILE_READ)==0){
		/*
		 * This used to come out as ///usr/lib/libc.so: a separator was
		 * appended for every level including the unnamed root.
		 */
		file_get_path(fo,buff,sizeof(buff));
		check(strcmp(buff,"/kifs/lib/libc.so")==0,"nested path follows the kifs alias without repeated separators");
		file_unref(fo);
	}else check(false,"open /usr/lib/libc.so for the path test");
	parent=file_new(),child=file_new();
	if(!parent||!child){
		check(false,"allocate iterative path fixtures");
		goto done;
	}
	parent->parent=file_ref(parent);
	child->parent=file_ref(parent);
	check(file_get_path(child,buff,sizeof(buff))==NULL,
		"path assembly rejects a parent cycle");
	file_unref(child->parent),child->parent=NULL;
	file_unref(parent->parent),parent->parent=NULL;
	for(unsigned depth=0;depth<10000;depth++){
		deep=file_new_child(child,"a",FILE_FOLDER);
		if(!deep){
			check(false,"build a deep path fixture");
			goto done;
		}
		file_unref(child),child=deep,deep=NULL;
	}
	check(file_get_path(child,buff,sizeof(buff))==NULL,
		"long path assembly exceeds its output limit without recursion");
	test_arm_fstatat64();
done:
	if(deep)file_unref(deep);
	if(child)file_unref(child);
	if(parent)file_unref(parent);
}

#ifndef SYS_compat_arm_fstatat64
#define SYS_compat_arm_fstatat64 65600
#endif
#define ARM_STAT64_SIZE 104

static uint32_t arm_stat_u32(const uint8_t*buf,size_t offset){
	uint32_t value;
	memcpy(&value,buf+offset,sizeof(value));
	return value;
}

static uint64_t arm_stat_u64(const uint8_t*buf,size_t offset){
	uint64_t value;
	memcpy(&value,buf+offset,sizeof(value));
	return value;
}

static void test_arm_fstatat64(void){
	const uintn_t base=0x38000000;
	const uintn_t out=base+PAGE_SIZE;
	const uintn_t empty=base+64U;
	const uintn_t bad_out=base+2*PAGE_SIZE;
	const char path[]="/usr/lib/libc.so";
	task*current=task_current();
	mm_struct*mm=NULL,*old_mm=NULL;
	fd_table*files=NULL,*old_files=NULL;
	struct stat expected,got;
	file*fo=NULL;
	uint8_t raw[128];
	int fd=-1;
	bool guard=true;
	intn_t result=-ENOSYS;
	size_t i;
	if(!current||!(mm=mm_new())||!(files=fdtable_new())){
		check(false,"allocate the ARM fstatat64 fixture");
		goto done;
	}
	old_mm=current->mm,old_files=current->files;
	current->mm=mm,current->files=files;
	if(mm_map_area(mm,base,2*PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0)!=0||
		mm_write_user(mm,base,path,sizeof(path))!=0||
		mm_write_user(mm,empty,"",1)!=0||
		file_open(NULL,&fo,path,FILE_READ)!=0||
		syscall_file_stat(fo,&expected)!=0){
		check(false,"prepare the ARM fstatat64 fixture");
		goto done;
	}
	if((fd=fd_install(fo,0,0))<0){
		check(false,"install the fstatat64 descriptor fixture");
		goto done;
	}
	fo=NULL;
#define RESET_STAT_BUF(what) do{ \
	memset(raw,0xa5,sizeof(raw)); \
	if(mm_write_user(mm,out,raw,sizeof(raw))!=0){ \
		check(false,what); \
		goto done; \
	} \
}while(0)
#define READ_STAT_BUF(what) do{ \
	if(mm_copy_from_user(mm,raw,out,sizeof(raw))!=0){ \
		check(false,what); \
		goto done; \
	} \
}while(0)
	RESET_STAT_BUF("write the ARM fstatat64 output sentinel");
	result=syscall_dispatch_internal(SYS_compat_arm_fstatat64,
		(uintn_t)AT_FDCWD,base,out,0,0,0);
	check(result==0,"ARM fstatat64 compat handler reaches the native path");
	if(result!=0)goto done;
	READ_STAT_BUF("read the ARM fstatat64 result");
#define CHECK_STAT32(field,offset) \
	check(arm_stat_u32(raw,offset)==(uint32_t)expected.st_##field,\
		"ARM stat64 " #field " is at the Linux ABI offset")
#define CHECK_STAT64(field,offset) \
	check(arm_stat_u64(raw,offset)==(uint64_t)expected.st_##field,\
		"ARM stat64 " #field " is at the Linux ABI offset")
	CHECK_STAT64(dev,0);
	CHECK_STAT32(ino,12);
	CHECK_STAT32(mode,16);
	CHECK_STAT32(nlink,20);
	CHECK_STAT32(uid,24);
	CHECK_STAT32(gid,28);
	CHECK_STAT64(rdev,32);
	CHECK_STAT64(size,48);
	CHECK_STAT32(blksize,56);
	CHECK_STAT64(blocks,64);
	CHECK_STAT32(atime,72);
	CHECK_STAT32(atime_nsec,76);
	CHECK_STAT32(mtime,80);
	CHECK_STAT32(mtime_nsec,84);
	CHECK_STAT32(ctime,88);
	CHECK_STAT32(ctime_nsec,92);
	CHECK_STAT64(ino,96);
#undef CHECK_STAT32
#undef CHECK_STAT64
	for(i=ARM_STAT64_SIZE;i<sizeof(raw);i++)if(raw[i]!=0xa5)guard=false;
	check(guard,"ARM stat64 writes exactly 104 bytes");
	for(i=8;i<12;i++)check(raw[i]==0,"ARM stat64 dev padding is zero");
	for(i=40;i<48;i++)check(raw[i]==0,"ARM stat64 rdev padding is zero");
	for(i=60;i<64;i++)check(raw[i]==0,"ARM stat64 blksize padding is zero");
	RESET_STAT_BUF("reset the ARM fstatat64 output sentinel");
	result=syscall_dispatch_internal(SYS_compat_arm_fstatat64,
		(uintn_t)AT_FDCWD,base,out,AT_NO_AUTOMOUNT,0,0);
	check(result==0,"ARM fstatat64 accepts AT_NO_AUTOMOUNT");
	RESET_STAT_BUF("reset the ARM fstatat64 output sentinel");
	result=syscall_dispatch_internal(SYS_compat_arm_fstatat64,
		(uintn_t)AT_FDCWD,base,out,
		AT_SYMLINK_NOFOLLOW|AT_NO_AUTOMOUNT,0,0);
	check(result==0,"ARM fstatat64 accepts combined no-follow and no-automount flags");
	RESET_STAT_BUF("reset the ARM fstatat64 output sentinel");
	result=syscall_dispatch_internal(SYS_compat_arm_fstatat64,
		(uintn_t)fd,empty,out,AT_EMPTY_PATH,0,0);
	READ_STAT_BUF("read the ARM fstatat64 AT_EMPTY_PATH result");
	check(result==0&&arm_stat_u64(raw,0)==(uint64_t)expected.st_dev&&
		arm_stat_u64(raw,48)==(uint64_t)expected.st_size,
		"ARM fstatat64 describes a descriptor with AT_EMPTY_PATH");
	check(syscall_dispatch_internal(SYS_compat_arm_fstatat64,
		(uintn_t)FD_MAX+1U,empty,out,AT_EMPTY_PATH,0,0)==-EBADF,
		"ARM fstatat64 rejects an empty-path bad descriptor with EBADF");
	check(syscall_dispatch_internal(SYS_compat_arm_fstatat64,
		(uintn_t)AT_FDCWD,base,out,0x40000000U,0,0)==-EINVAL,
		"ARM fstatat64 rejects an unknown flag");
	check(syscall_dispatch_internal(SYS_compat_arm_fstatat64,
		(uintn_t)AT_FDCWD,base,bad_out,0,0,0)==-EFAULT,
		"ARM fstatat64 reports a bad output buffer as EFAULT");
	RESET_STAT_BUF("reset the native fstatat output sentinel");
	result=syscall_dispatch(SYS_newfstatat,(uintn_t)AT_FDCWD,base,out,
		AT_NO_AUTOMOUNT,0,0);
	READ_STAT_BUF("read the native fstatat result");
	memcpy(&got,raw,sizeof(got));
	check(result==0&&got.st_dev==expected.st_dev&&got.st_ino==expected.st_ino&&
		got.st_size==expected.st_size,
		"native fstatat accepts AT_NO_AUTOMOUNT and keeps the native layout");
	RESET_STAT_BUF("reset the native fstatat output sentinel");
	result=syscall_dispatch(SYS_newfstatat,(uintn_t)fd,empty,out,
		AT_EMPTY_PATH,0,0);
	READ_STAT_BUF("read the native fstatat AT_EMPTY_PATH result");
	memcpy(&got,raw,sizeof(got));
	check(result==0&&got.st_ino==expected.st_ino,
		"native fstatat describes a descriptor with AT_EMPTY_PATH");
	check(syscall_dispatch(SYS_newfstatat,(uintn_t)FD_MAX+1U,empty,out,
		AT_EMPTY_PATH,0,0)==-EBADF,
		"native fstatat rejects an empty-path bad descriptor with EBADF");
	check(syscall_dispatch(SYS_newfstatat,(uintn_t)AT_FDCWD,base,out,
		0x40000000U,0,0)==-EINVAL,
		"native fstatat rejects an unknown flag");
	check(syscall_dispatch(SYS_newfstatat,(uintn_t)AT_FDCWD,base,bad_out,
		0,0,0)==-EFAULT,
		"native fstatat reports a bad output buffer as EFAULT");
#undef RESET_STAT_BUF
#undef READ_STAT_BUF
done:
	if(fd>=0&&current&&current->files==files)fd_close(fd);
	if(current&&current->mm==mm)current->mm=old_mm;
	if(current&&current->files==files)current->files=old_files;
	if(fo)file_unref(fo);
	if(mm)mm_unref(mm);
	if(files)fdtable_unref(files);
}

void test_resolve(void){
	check_open("/usr/bin/esysmgr",0,"open init");
	check_open("usr/bin/esysmgr",0,"open a relative path against the root");
	check_open("//usr//bin/esysmgr",0,"collapse repeated separators");
	check_open("/./usr/./bin/esysmgr",0,"resolve .");
	check_open("/usr/lib/../bin/esysmgr",0,"resolve ..");
	check_open("/../usr/bin/esysmgr",0,".. at the root stays at the root");
	check_open("/usr/lib/./../lib/libc.so",0,"resolve a mixed path");
	check_open("/",0,"open the root itself");
	check_open("/usr/lib",0,"open a folder");
	check_open("/nope",ENOENT,"missing entry gives ENOENT");
	check_open("/usr/lib/nope",ENOENT,"missing entry in a folder gives ENOENT");
	// an empty path must not silently resolve to the base directory
	check_open("",ENOENT,"the empty path gives ENOENT");
	// a normal file is not a folder, so nothing resolves below it
	check_open("/usr/bin/esysmgr/nope",ENOTDIR,"descending into a file gives ENOTDIR");
}

void test_flags(void){
	file*fo=NULL;
	mode_t mode=0;
	/*
	 * Whether init is writable depends on which root is mounted: kifs
	 * exposes it read only, the unpacked initramfs stores it 0755. Ask the
	 * mode rather than assuming, and assert the behaviour that follows
	 * from it either way.
	 */
	if(file_open(NULL,&fo,"/usr/bin/esysmgr",FILE_READ)!=0){
		check(false,"open init to read its mode");
		return;
	}
	mode=fo->mode;
	file_unref(fo),fo=NULL;
	if(mode&(S_IWUSR|S_IWGRP|S_IWOTH)){
		check(file_open(NULL,&fo,"/usr/bin/esysmgr",FILE_WRITE)==0,"a writable mode allows opening for write");
		if(fo)file_unref(fo),fo=NULL;
	}else{
		check(file_open(NULL,&fo,"/usr/bin/esysmgr",FILE_WRITE)!=0,"a read only mode refuses opening for write");
		if(fo)file_unref(fo),fo=NULL;
	}
	check(file_open(NULL,&fo,"/usr/bin/esysmgr",FILE_ROX)==0,"open init read and execute");
	if(fo){
		check(file_has_flag(fo,FILE_READ),"handle carries FILE_READ");
		check(!file_has_flag(fo,FILE_WRITE),"handle does not carry FILE_WRITE");
		/*
		 * This one holds regardless of the mode: a handle opened
		 * without FILE_WRITE must refuse writes even when the file
		 * itself is writable.
		 */
		check(file_write(fo,"x",1,NULL)!=0,"writing a read only handle fails");
		file_unref(fo);
	}
}

typedef struct sync_fixture{
	unsigned int calls,writebacks,flags;
	off_t start,end;
	bool datasync;
}sync_fixture;

static int sync_fixture_fsync(file*fo,off_t start,off_t end,bool datasync){
	sync_fixture*fixture=fo->userdata;
	fixture->calls++;
	fixture->start=start;
	fixture->end=end;
	fixture->datasync=datasync;
	return 0;
}

static int sync_fixture_writeback(file*fo,off_t start,off_t end,unsigned int flags){
	sync_fixture*fixture=fo->userdata;
	fixture->writebacks++;
	fixture->start=start;
	fixture->end=end;
	fixture->flags=flags;
	return 0;
}

static fs_driver sync_fixture_driver={
	.name="sync-fixture",.fs_fsync=sync_fixture_fsync,
	.fs_writeback=sync_fixture_writeback,
};

void test_sync_ranges(void){
	sync_fixture fixture={0};
	task*current=task_current();
	mm_struct*mm=NULL,*old_mm=NULL;
	fd_table*files=NULL,*old_files=NULL;
	filesystem*fs=NULL;
	file*fo=NULL;
	int fd=-1;
	bool installed=false;
	if(current)mm=mm_new();
	if(mm)files=fdtable_new();
	if(files)fs=filesystem_new();
	if(fs)fo=file_new();
	if(!fo){
		check(false,"allocate sync syscall fixture");
		goto done;
	}
	fs->drv=&sync_fixture_driver;
	fo->fs=filesystem_ref(fs);
	fo->userdata=&fixture;
	fo->flags=FILE_RW;
	old_mm=current->mm;old_files=current->files;
	current->mm=mm;current->files=files;
	installed=true;
	fd=fd_install(fo,0,0);
	if(fd<0){check(false,"install sync fixture descriptor");goto done;}
	fo=NULL;
	check(syscall_dispatch(SYS_fdatasync,fd,0,0,0,0,0)==0&&
		fixture.calls==1&&fixture.datasync&&fixture.start==0&&fixture.end==INT64_MAX,
		"fdatasync passes data-only and whole-file range");
	check(syscall_dispatch(SYS_fsync,fd,0,0,0,0,0)==0&&
		fixture.calls==2&&!fixture.datasync,"fsync passes metadata sync");
	check(syscall_dispatch(SYS_sync_file_range,fd,8192,1024,7,0,0)==0&&
		fixture.calls==2&&fixture.writebacks==1&&fixture.start==8192&&
		fixture.end==9215&&fixture.flags==7,"sync_file_range passes byte range without fsync");
	fo=fd_get(fd);
	if(!fo||mm_map_area(mm,0x39000000,2*PAGE_SIZE,VM_READ,
		VM_SHARED,fo,3*PAGE_SIZE)!=0){
		check(false,"map sync fixture");
	}else{
		check(syscall_dispatch(SYS_msync,0x39000000+PAGE_SIZE,PAGE_SIZE,TEST_MS_SYNC,0,0,0)==0&&
			fixture.calls==3&&!fixture.datasync&&fixture.start==4*PAGE_SIZE&&
			fixture.end==5*PAGE_SIZE-1,"msync passes mapped file range");
	}
done:
	if(installed&&fd>=0)fd_close(fd);
	if(installed)current->mm=old_mm,current->files=old_files;
	if(fo)file_unref(fo);
	if(files)fdtable_unref(files);
	if(mm)mm_unref(mm);
	if(fs)filesystem_unref(fs);
}

static int selftest_ioctl(
	file*fo,uint64_t action,uint64_t value,
	struct mm_struct*mm,intn_t*result
){
	(void)fo;(void)value;(void)mm;
	if(action!=1)RET(ENOTTY);
 *result=37;
	return 0;
}

static const file_operations selftest_ioctl_ops={
	.ioctl=selftest_ioctl,
};

void test_ioctl_result(void){
	file*fo=file_new();
	intn_t result=-1;
	if(!fo){
		check(false,"allocate an ioctl test handle");
		return;
	}
	fo->ops=&selftest_ioctl_ops;
	check(
		file_ioctl(fo,1,0,NULL,&result)==0&&result==37,
		"ioctl keeps its positive success result"
	);
	check(
		file_ioctl(fo,2,0,NULL,&result)==ENOTTY,
		"ioctl reports driver errors separately"
	);
	file_unref(fo);
}

void test_read(void){
	int r;
	off_t pos=0;
	file*fo=NULL;
	size_t size=0,reads=0;
	unsigned char head[16],again[16];
	if((r=file_open(NULL,&fo,"/usr/bin/esysmgr",FILE_READ))!=0){
		check(false,"open init for reading");
		return;
	}
	check(file_get_size(fo,&size)==0&&size>0,"file has a size");
	check(file_get_pos(fo,&pos)==0&&pos==0,"a fresh handle starts at zero");
	check(file_read(fo,head,sizeof(head),&reads)==0&&reads==sizeof(head),"read the first bytes");
	// every ELF starts with this, so the bytes really came from the object
	check(memcmp(head,"\177ELF",4)==0,"init looks like an ELF image");
	check(file_get_pos(fo,&pos)==0&&(size_t)pos==sizeof(head),"reading advances the position");
	check(file_set_pos(fo,0)==0,"seek back to the start");
	check(file_pread(fo,0,again,sizeof(again))==0,"pread the same bytes");
	check(memcmp(head,again,sizeof(head))==0,"pread returns the same data");
	check(file_set_pos(fo,0)==0,"seek back to the start again");
	check(file_add_pos(fo,-1)!=0,"seeking before the start is refused");
	// -INT64_MIN is undefined, the guard has to catch it before negating
	check(file_add_pos(fo,INT64_MIN)!=0,"seeking by INT64_MIN is refused");
	check(file_get_pos(fo,&pos)==0&&pos==0,"a refused seek leaves the position alone");
	// the sum only overflows from a non zero start, adding to 0 is legal
	check(file_add_pos(fo,INT64_MAX)==0,"seeking to the top of off_t is allowed");
	check(file_set_pos(fo,8)==0,"seek to a small non zero offset");
	check(file_add_pos(fo,INT64_MAX)!=0,"seeking past the top of off_t is refused");
	check(file_get_pos(fo,&pos)==0&&pos==8,"the overflowing seek left the position alone");
	check(file_set_pos(fo,0)==0,"seek back to the start once more");
	// reading at the end is an end of file, not an error
	check(file_set_pos(fo,size)==0,"seek to the end");
	check(file_read(fo,head,sizeof(head),&reads)==0&&reads==0,"reading at the end returns nothing");
	// a short tail must be clamped rather than over-read
	check(file_set_pos(fo,size-4)==0,"seek near the end");
	check(file_read(fo,head,sizeof(head),&reads)==0&&reads==4,"a short read is clamped");
	file_unref(fo);
}

void test_read_all(void){
	void*data=NULL;
	size_t len=0,size=0;
	file*fo=NULL;
	if(file_open(NULL,&fo,"/usr/lib/libc.so",FILE_READ)!=0){
		check(false,"open /lib/libc.so");
		return;
	}
	file_get_size(fo,&size);
	check(file_read_all(fo,&data,&len)==0,"read a whole file");
	check(len==size,"read_all returns the whole file");
	if(data){
		check(memcmp(data,"\177ELF",4)==0,"read_all data starts with the ELF magic");
		// read_all always terminates its buffer so it is safe as a string
		check(((char*)data)[len]==0,"read_all zero terminates");
		mm_mem_free(data);
	}
	file_unref(fo);
}

void test_readdir(void){
	int r;
	file*fo=NULL;
	size_t i,found=0,pos=0;
	char name[FILE_NAME_MAX];
	bool has_usr=false,has_lib=false;
	if(file_open(NULL,&fo,"/",FILE_READ)!=0){
		check(false,"open the root for reading");
		return;
	}
	for(i=0;;i++){
		if((r=file_readdir(fo,&pos,name,sizeof(name)))!=0)break;
		found++;
		log_debug("readdir / [%"FMT_S"] = %s",i,name);
		if(strcmp(name,"usr")==0)has_usr=true;
		if(strcmp(name,"lib")==0)has_lib=true;
	}
	/*
	 * The root is kifs when the kernel booted bare and the unpacked
	 * initramfs when it did not, so the entry count varies. Both always
	 * carry usr, and lib leading into it.
	 */
	check(found>=2,"the root has entries");
	check(has_usr,"readdir lists usr");
	check(has_lib,"readdir lists lib");
	// a folder never lists entries of its subfolders
	check(r==ENOENT,"readdir past the end gives ENOENT");
	file_unref(fo);
	// reading a folder as a file has to be refused
	if(file_open(NULL,&fo,"/usr/lib",FILE_READ)==0){
		bool has_libc=false,has_ldso=false;
		check(file_read(fo,name,sizeof(name),NULL)!=0,"reading a folder fails");
		for(i=0,pos=0;i<16;i++){
			if(file_readdir(fo,&pos,name,sizeof(name))!=0)break;
			if(strcmp(name,"libc.so")==0)has_libc=true;
			if(strcmp(name,"ld.so")==0)has_ldso=true;
		}
		check(has_libc,"the subfolder holds libc.so");
		check(has_ldso,"the subfolder holds ld.so");
		file_unref(fo);
	}else check(false,"open /lib");
}

static int open_link_test_open(file*parent,file**out,const char*name,file_flag flag){
	(void)flag;
	if(strcmp(name,"link")&&strcmp(name,"target"))return ENOENT;
	file_type type=!strcmp(name,"link")?FILE_SYMLINK:FILE_NORMAL;
	file*child=file_new_child(parent,name,type);
	if(!child)return ENOMEM;
	child->ino=2,child->mode=0777;
	*out=child;
	return 0;
}

static int open_link_test_link(file*link,file**out){
	(void)link;(void)out;
	return EIO;
}

static int open_link_test_readlink(file*link,char*target,size_t len,size_t*used){
	(void)link;
	if(strlcpy(target,"target",len)>=len)return ENAMETOOLONG;
	if(used)*used=6;
	return 0;
}

void test_open_link_errors(void){
	fs_driver driver={
		.name="open-link-test",
		.fs_open=open_link_test_open,
		.fs_open_link=open_link_test_link,
		.fs_readlink=open_link_test_readlink,
	};
	filesystem*fs=filesystem_new();
	file*root=file_new(),*opened=NULL;
	if(!fs||!root){
		check(false,"open link: allocate fixture");
		if(root)file_unref(root);
		if(fs)filesystem_unref(fs);
		return;
	}
	fs->drv=&driver;
	fs->anonymous=true;
	root->fs=filesystem_ref(fs);
	root->type=FILE_FOLDER,root->mode=0777;
	root->ino=1;
	check(file_open(root,&opened,"link",FILE_READ)==EIO&&!opened,
		"a positive fs_open_link error is propagated");
	if(opened)file_unref(opened);
	file_unref(root);
	filesystem_unref(fs);
}

static unsigned retry_eagain_calls;
typedef struct retry_eagain_sync{
	completion ready,seen;
	bool active,ran;
}retry_eagain_sync;

static int retry_eagain_open(file*parent,file**out,const char*name,file_flag flag){
	(void)parent;(void)out;(void)name;(void)flag;
	retry_eagain_calls++;
	return EAGAIN;
}

static void retry_eagain_seen(void*data){
	complete(data);
}

static int retry_eagain_helper(void*data){
	retry_eagain_sync*sync=data;
	complete(&sync->ready);
	int r=wait_for_completion(&sync->seen);
	if(!r)sync->ran=__atomic_load_n(&sync->active,__ATOMIC_ACQUIRE);
	return r;
}

void test_non_mount_eagain(void){
	fs_driver driver={.name="retry-eagain-test",.fs_open=retry_eagain_open};
	retry_eagain_sync sync={0};
	filesystem*fs=filesystem_new();
	file*root=file_new(),*opened=NULL;
	task*helper=NULL;
	task*self=task_current();
	int code,r,binding=-1,index=cpu_get_current()->index;
	bool bound=false;
	uint64_t before,after;
	completion_init(&sync.ready,"retry-eagain-ready");
	completion_init(&sync.seen,"retry-eagain");
	retry_eagain_calls=0;
	if(!fs||!root){
		check(false,"allocate non-mount EAGAIN fixture");
		goto done;
	}
	fs->drv=&driver;
	fs->anonymous=true;
	root->fs=filesystem_ref(fs);
	root->type=FILE_FOLDER,root->mode=0755,root->ino=1;
	if(task_get_cpu_binding(self,&binding)||task_bind_cpu(self,index)){
		check(false,"bind the retry runner to its current CPU");
		goto done;
	}
	bound=true;
	helper=task_create_kernel_ex("retry-eagain-helper",retry_eagain_helper,
		&sync,self->priority,false);
	if(!helper||task_bind_cpu(helper,index)||task_start(helper)!=0){
		if(helper)task_free(helper),helper=NULL;
		check(false,"start the non-mount EAGAIN helper");
		goto done;
	}
	check(!wait_for_completion(&sync.ready),"retry helper is ready before the fallback");
	before=self->switches;
	__atomic_store_n(&sync.active,true,__ATOMIC_RELEASE);
	file_open_set_retry_test_hook(retry_eagain_seen,&sync.seen);
	r=file_open_retry(root,&opened,"eagain",FILE_READ);
	file_open_set_retry_test_hook(NULL,NULL);
	__atomic_store_n(&sync.active,false,__ATOMIC_RELEASE);
	after=self->switches;
	if(task_join(helper,&code)==0&&code==0)helper=NULL;
	else check(false,"join the non-mount EAGAIN helper");
	check(r==EAGAIN,"non-mount EAGAIN stays bounded");
	check(retry_eagain_calls==64,
		"non-mount EAGAIN uses the 64-yield fallback");
	check(!helper&&sync.ran&&after>before,
		"non-mount EAGAIN yields to another task");
done:
	file_open_set_retry_test_hook(NULL,NULL);
	complete(&sync.seen);
	if(helper)task_join(helper,NULL);
	if(bound)check(!task_bind_cpu(self,binding),"restore the retry runner CPU binding");
	if(opened)file_unref(opened);
	if(root)file_unref(root);
	if(fs)filesystem_unref(fs);
}

typedef struct umount_detach_case{
	file*mountpoint;
	completion entered;
	volatile bool released;
	int result;
	filesystem*fs;
}umount_detach_case;

static int umount_detach_mount(filesystem*fs,file*root){
	umount_detach_case*test=fs->source;
	complete(&test->entered);
	while(!__atomic_load_n(&test->released,__ATOMIC_ACQUIRE))task_yield();
	root->type=FILE_FOLDER,root->mode=0755;
	return 0;
}

static int umount_detach_unmount(filesystem*fs){
	(void)fs;
	return 0;
}

static int umount_detach_open(file*parent,file**out,const char*name,file_flag flags){
	(void)parent;(void)out;(void)name;(void)flags;
	return ENOENT;
}

static fs_driver umount_detach_driver={
	.name="umount-detach-selftest",
	.fs_open=umount_detach_open,
	.fs_mount=umount_detach_mount,
	.fs_umount=umount_detach_unmount,
};
REGISTER_FILESYSTEM_DRIVER(umount_detach_driver);

typedef struct cross_mount_failure{
	bool fail;
	int mount_refs;
}cross_mount_failure;

static int fs_ref_count(filesystem*fs);

static int cross_mount_failure_mount(filesystem*fs,file*root){
	cross_mount_failure*test=fs->source;
	if(test)test->mount_refs=fs_ref_count(fs);
	if(test&&test->fail)RET(EIO);
	root->type=FILE_FOLDER,root->mode=0755,root->ino=1;
	return 0;
}

static int cross_mount_failure_open(
	file*parent,file**out,const char*name,file_flag flags
){
	(void)parent;(void)out;(void)name;(void)flags;
	return ENOENT;
}

static fs_driver cross_mount_failure_driver={
	.name="cross-mount-failure-selftest",
	.fs_open=cross_mount_failure_open,
	.fs_mount=cross_mount_failure_mount,
};
REGISTER_FILESYSTEM_DRIVER(cross_mount_failure_driver);

static int fs_ref_count(filesystem*fs){
	int refs;
	if(!fs)return 0;
	spinlock_lock(&fs_lock);
	refs=fs->refcnt;
	spinlock_unlock(&fs_lock);
	return refs;
}

static unsigned empty_close_calls;

static int empty_close_callback(file*fo){
	(void)fo;
	empty_close_calls++;
	return 0;
}

static fs_driver empty_close_driver={
	.name="empty-close-selftest",
	.fs_close=empty_close_callback,
};

void test_empty_handle_close(void){
	filesystem*fs=filesystem_new();
	file*empty=file_new(),*loaded=file_new();
	empty_close_calls=0;
	if(!fs||!empty||!loaded){
		check(false,"empty close: allocate the fixture");
		if(empty)file_unref(empty);
		if(loaded)file_unref(loaded);
		if(fs)filesystem_unref(fs);
		return;
	}
	fs->drv=&empty_close_driver;
	empty->fs=filesystem_ref(fs);
	loaded->fs=filesystem_ref(fs);
	loaded->userdata=(void*)loaded;
	file_unref(empty);
	check(empty_close_calls==0,
		"closing an empty driver handle does not call fs_close");
	file_unref(loaded);
	check(empty_close_calls==1,
		"closing a handle with driver state calls fs_close");
	filesystem_unref(fs);
}

void test_cross_mount_failure(void){
	static cross_mount_failure test;
	file*at=NULL,*view=NULL;
	filesystem*old_fs=NULL,*new_fs=NULL,*lookup=NULL;
	int old_before,new_before,old_after,new_after,old_final,new_final;
	int r;
	test.fail=false,test.mount_refs=0;
	if(file_open(NULL,&at,"/usr/lib",FILE_READ)!=0){
		check(false,"cross mount failure: open a mount point");
		return;
	}
	old_fs=filesystem_ref(at->fs);
	if(filesystem_mount_ex(at,"cross-mount-failure-selftest","cross",
		&test,0,NULL,&new_fs)!=0){
		check(false,"cross mount failure: mount the fixture");
		file_unref(at);
		filesystem_unref(old_fs);
		return;
	}
	if(filesystem_lookup_mount_checked("/usr/lib",&lookup)!=0||lookup!=new_fs){
		check(false,"cross mount failure: lookup the mounted filesystem");
		file_unref(at);
		filesystem_unref(old_fs);
		return;
	}
	old_before=fs_ref_count(old_fs);
	new_before=fs_ref_count(lookup);
	test.fail=true;
	r=file_open(NULL,&view,"/usr/lib",FILE_PATH);
	old_after=fs_ref_count(old_fs);
	new_after=fs_ref_count(lookup);
	check(r==EIO&&!view,"a failed mount crossing releases its extra file reference");
	check(test.mount_refs==new_before+1,
		"the failing fs_mount sees exactly the crossing lookup reference");
	check(old_after==old_before&&new_after==new_before,
		"the failed crossing releases its looked-up filesystem reference");
	if(view)file_unref(view);
	filesystem_unref(lookup),lookup=NULL;
	if(filesystem_lookup_mount_checked("/usr/lib",&lookup)!=0||lookup!=new_fs){
		check(false,"cross mount failure: reacquire the mounted filesystem");
		test.fail=false;
		filesystem_umount2(at,MNT_DETACH);
		goto done;
	}
	old_final=fs_ref_count(old_fs);
	new_final=fs_ref_count(lookup);
	check(old_final==old_before&&new_final==new_before,
		"releasing the failed handle leaves both filesystem counts at baseline");
	filesystem_unref(lookup),lookup=NULL;
	test.fail=false;
	r=filesystem_umount(at);
	check(r==0,
		"the filesystem stays unmountable after a failed crossing");
	if(r)filesystem_umount2(at,MNT_DETACH);
done:
	if(lookup)filesystem_unref(lookup);
	if(view)file_unref(view);
	file_unref(at);
	filesystem_unref(old_fs);
}

void test_mount_reference_accounting(void){
	file*base=NULL,*a=NULL,*b=NULL,*c=NULL,*d=NULL,*clone=NULL,*fresh=NULL,*bound=NULL,*moved=NULL;
	nsproxy*base_ns=NULL,*other_proxy=NULL;
	mnt_namespace*other_ns=NULL;
	task*tsk=task_current();
	bool base_mounted=false,a_mounted=false,b_mounted=false,c_mounted=false;
	int r;
	if(file_open(NULL,&base,"/usr/lib",FILE_READ)!=0||
		filesystem_mount(base,"tmpfs","mount-refs",NULL,NULL)!=0){
		check(false,"mount refs: prepare a writable parent");
		goto done;
	}
	base_mounted=true;
	if(file_create(base,&a,"ref-a",FILE_DIR|FILE_READ,0755)!=0||
		file_create(base,&b,"ref-b",FILE_DIR|FILE_READ,0755)!=0||
		file_create(base,&c,"ref-c",FILE_DIR|FILE_READ,0755)!=0||
		file_create(base,&d,"ref-d",FILE_DIR|FILE_READ,0755)!=0){
		check(false,"mount refs: create sibling mount points");
		goto done;
	}
	if(filesystem_mount(a,"tmpfs","ref-a",NULL,NULL)!=0){
		check(false,"mount refs: mount the bind source");
		goto done;
	}
	a_mounted=true;
	check(filesystem_remount(a,MS_REMOUNT|MS_BIND|MS_RDONLY)==0,
		"mount refs: make the source mount read-only");
	check(file_mount_flags(a)&MS_RDONLY,
		"mount refs: source mount reports read-only flags");
	if(file_open(NULL,&fresh,"/usr/lib/ref-a",FILE_PATH)!=0){
		check(false,"mount refs: open a fresh bind source");
		goto done;
	}
	if(filesystem_bind(fresh,b,false)!=0){
		check(false,"mount refs: bind a sibling alias");
		goto done;
	}
	file_unref(fresh),fresh=NULL;
	b_mounted=true;
	if(file_open(NULL,&bound,"/usr/lib/ref-b",FILE_PATH)==0){
		check(file_mount_flags(bound)&MS_RDONLY,
			"mount refs: bind preserves source mount flags");
		file_unref(bound),bound=NULL;
	}else check(false,"mount refs: open the bound read-only source");
	check(filesystem_umount2(b,MNT_DETACH)==0,
		"a handle opened before bind can lazily detach the bind edge");
	b_mounted=false;
	if(file_open(NULL,&fresh,"/usr/lib/ref-a",FILE_PATH)==0&&
		filesystem_bind(fresh,c,false)==0){
		file_unref(fresh),fresh=NULL;
		check(filesystem_move(c,d)==0,
			"a handle opened before bind can move the bind edge");
		if(file_open(NULL,&moved,"/usr/lib/ref-d",FILE_PATH)==0){
			check(filesystem_umount2(moved,MNT_DETACH)==0,
				"detach the moved bind edge");
			file_unref(moved),moved=NULL;
		}else check(false,"resolve the moved bind edge");
	}else check(false,"bind a second pre-opened target for move testing");
	r=filesystem_umount(a);
	check(r==0,"a bind alias does not make its source appear busy");
	if(r==0)a_mounted=false;
	if(b_mounted){
		if(filesystem_umount2(b,MNT_DETACH)==0)b_mounted=false;
		else check(false,"mount refs: detach the bind alias");
	}
	if(a_mounted){
		if(filesystem_umount2(a,MNT_DETACH)==0)a_mounted=false;
		else check(false,"mount refs: detach the pinned bind source");
	}
	if(filesystem_mount(c,"tmpfs","ref-c",NULL,NULL)!=0){
		check(false,"mount refs: mount the namespace fixture");
		goto done;
	}
	c_mounted=true;
	base_ns=task_nsproxy_get(tsk);
	if(base_ns&&nsproxy_clone(base_ns,CLONE_NEWNS,&other_proxy)==0&&
		task_nsproxy_install(tsk,other_proxy)==0){
		other_proxy=NULL;
		other_ns=mnt_ns_current();
		if(other_ns&&file_open(NULL,&clone,"/usr/lib/ref-c",FILE_PATH)==0){
			check(clone->mount_id==c->mount_id,
				"a cloned namespace preserves the source mount edge identity");
			r=filesystem_umount(clone);
			check(r==0,"an inherited mount entry does not make a namespace copy busy");
			file_unref(clone),clone=NULL;
		}else check(false,"mount refs: resolve the inherited mount");
		if(task_nsproxy_install(tsk,base_ns)==0)base_ns=NULL;
	}else check(false,"mount refs: clone the mount namespace");
done:
	if(base_ns&&task_nsproxy_install(tsk,base_ns)==0)base_ns=NULL;
	if(c_mounted)check(filesystem_umount(c)==0,"mount refs: unmount the namespace fixture");
	if(a_mounted)filesystem_umount2(a,MNT_DETACH);
	if(b_mounted)filesystem_umount2(b,MNT_DETACH);
	if(clone)file_unref(clone);
	if(moved)file_unref(moved);
	if(bound)file_unref(bound);
	if(fresh)file_unref(fresh);
	if(c)file_unref(c);
	if(d)file_unref(d);
	if(b)file_unref(b);
	if(a)file_unref(a);
	if(base_mounted)check(filesystem_umount(base)==0,"mount refs: unmount the writable parent");
	if(base)file_unref(base);
	if(other_ns)ns_put(&other_ns->ns);
	if(other_proxy)nsproxy_put(other_proxy);
	if(base_ns)nsproxy_put(base_ns);
}

typedef struct alias_ledger{
	size_t table;
	size_t root;
	size_t alias_owner;
	size_t caller;
	size_t temporary;
	size_t external;
}alias_ledger;

static size_t alias_ledger_total(const alias_ledger*ledger){
	return ledger->table+ledger->root+ledger->alias_owner+
		ledger->caller+ledger->temporary+ledger->external;
}

static void alias_ledger_check(
	const char*what,filesystem*fs,const alias_ledger*ledger
){
	check(fs_ref_count(fs)==(int)alias_ledger_total(ledger),what);
}

static size_t mount_snapshot_fs_edges(mnt_namespace*ns,filesystem*fs){
	filesystem_mount_record*records=NULL;
	size_t written=0,total=0,edges=0;
	if(!ns||!fs||filesystem_mount_snapshot_ns(ns,NULL,0,&written,&total)!=0)
		return 0;
	if(total&&!(records=zalloc(total*sizeof(*records))))return 0;
	if(filesystem_mount_snapshot_ns(ns,records,total,&written,&total)==0)
		for(size_t index=0;index<written;index++)
			if(records[index].dev==fs->dev)edges++;
	free(records);
	return edges;
}

typedef struct alias_unmount_failure{
	filesystem*fs;
	bool added;
	int before;
	int after;
}alias_unmount_failure;

static void alias_unmount_failure_hook(void*data){
	alias_unmount_failure*failure=data;
	failure->before=fs_ref_count(failure->fs);
	filesystem_ref(failure->fs);
	failure->added=true;
	failure->after=fs_ref_count(failure->fs);
}

void test_mount_alias_reference_ledger(void){
	file*base=NULL,*a=NULL,*b=NULL,*c=NULL;
	file*source1=NULL,*source2=NULL,*caller=NULL;
	filesystem*ref_fs=NULL;
	nsproxy*base_proxy=NULL,*clone_proxy=NULL;
	mnt_namespace*base_ns=NULL,*clone_ns=NULL;
	alias_ledger ledger={0};
	alias_unmount_failure failure={0};
	size_t base_edges=0,clone_edges=0;
	bool base_mounted=false,clone_installed=false;
	int r;
	if(file_open(NULL,&base,"/usr/lib",FILE_READ)!=0||
		filesystem_mount(base,"tmpfs","alias-ledger",NULL,NULL)!=0){
		check(false,"alias ledger: prepare a writable parent");
		goto done;
	}
	base_mounted=true;
	if(file_create(base,&a,"ledger-a",FILE_DIR|FILE_READ,0755)!=0||
		file_create(base,&b,"ledger-b",FILE_DIR|FILE_READ,0755)!=0||
		file_create(base,&c,"ledger-c",FILE_DIR|FILE_READ,0755)!=0){
		check(false,"alias ledger: create mount points");
		goto done;
	}
	if(filesystem_mount(a,"tmpfs","ledger-a",NULL,NULL)!=0){
		check(false,"alias ledger: mount the source");
		goto done;
	}
	ref_fs=a->fs;
	ledger.table=1,ledger.root=1;
	alias_ledger_check("a single mount owns one table and one root reference",
		ref_fs,&ledger);
	if(file_open(NULL,&source1,"/usr/lib/ledger-a",FILE_PATH)!=0||
		filesystem_bind(source1,b,false)!=0){
		check(false,"alias ledger: bind the first alias");
		goto done;
	}
	file_unref(source1),source1=NULL;
	if(file_open(NULL,&source2,"/usr/lib/ledger-b",FILE_PATH)!=0||
		filesystem_bind(source2,c,false)!=0){
		check(false,"alias ledger: bind the chained alias");
		goto done;
	}
	file_unref(source2),source2=NULL;
	ledger.table=3,ledger.alias_owner=1;
	alias_ledger_check("the chained aliases add two edges and one shared owner",
		ref_fs,&ledger);
	base_proxy=task_nsproxy_get(task_current());
	if(base_proxy){
		base_ns=(mnt_namespace*)base_proxy->ns[NS_MNT];
		if(nsproxy_clone(base_proxy,CLONE_NEWNS,&clone_proxy)==0&&
			task_nsproxy_install(task_current(),clone_proxy)==0){
			clone_proxy=NULL;
			clone_installed=true;
			clone_ns=mnt_ns_current();
		}
	}
	check(clone_installed&&base_ns&&clone_ns,
		"alias ledger: clone the mount namespace");
	if(!clone_installed||!base_ns||!clone_ns)goto done;
	base_edges=mount_snapshot_fs_edges(base_ns,ref_fs);
	clone_edges=mount_snapshot_fs_edges(clone_ns,ref_fs);
	check(base_edges==3&&clone_edges==3,
		"each namespace snapshot shows the source and both alias edges");
	ledger.table=base_edges+clone_edges;
	alias_ledger_check("the namespace clone adds one table reference per edge",
		ref_fs,&ledger);
	if(file_open(NULL,&caller,"/usr/lib/ledger-a",FILE_PATH)!=0){
		check(false,"alias ledger: open a caller handle in the clone");
		goto done;
	}
	ledger.caller=1;
	alias_ledger_check("a caller handle owns one reference",ref_fs,&ledger);
	failure.fs=ref_fs;
	filesystem_set_umount_sync_test_hook(alias_unmount_failure_hook,&failure);
	r=filesystem_umount(caller);
	filesystem_set_umount_sync_test_hook(NULL,NULL);
	check(r==EBUSY&&failure.added,
		"an extra reference after both aliases are counted fails unmount");
	check(failure.before==(int)(alias_ledger_total(&ledger)+1),
		"the failing unmount holds one temporary reference");
	check(failure.after==failure.before+1,
		"the injected extra reference is visible during the failure check");
	check(fs_ref_count(ref_fs)==(int)(alias_ledger_total(&ledger)+1),
		"the failed unmount leaves the ledger and the injected reference");
	if(failure.added)filesystem_unref(ref_fs);
	alias_ledger_check("releasing the injected reference restores the ledger",
		ref_fs,&ledger);
	r=filesystem_umount(caller);
	check(r==0,"alias ledger: unmount the source after the failed attempt");
	base_edges=mount_snapshot_fs_edges(base_ns,ref_fs);
	clone_edges=mount_snapshot_fs_edges(clone_ns,ref_fs);
	ledger.table=base_edges+clone_edges;
	alias_ledger_check("source unmount drops only the clone table edge",
		ref_fs,&ledger);
	file_unref(caller),caller=NULL;
	ledger.caller=0;
	alias_ledger_check("releasing the caller drops its reference",ref_fs,&ledger);
	check(filesystem_umount(b)==0,"alias ledger: unmount the middle alias");
	base_edges=mount_snapshot_fs_edges(base_ns,ref_fs);
	clone_edges=mount_snapshot_fs_edges(clone_ns,ref_fs);
	ledger.table=base_edges+clone_edges;
	alias_ledger_check("the middle alias unmount drops only its clone edge",
		ref_fs,&ledger);
	check(filesystem_umount(c)==0,"alias ledger: unmount the last clone alias");
	base_edges=mount_snapshot_fs_edges(base_ns,ref_fs);
	clone_edges=mount_snapshot_fs_edges(clone_ns,ref_fs);
	ledger.table=base_edges+clone_edges;
	check(base_edges==3&&clone_edges==0,
		"the clone namespace is empty while the base keeps its edges");
	alias_ledger_check("the clone release leaves only the base ledger",
		ref_fs,&ledger);
	if(clone_ns)ns_put(&clone_ns->ns),clone_ns=NULL;
	if(base_proxy&&task_nsproxy_install(task_current(),base_proxy)==0)
		base_proxy=NULL;
	else check(false,"alias ledger: restore the base mount namespace");
	base_edges=mount_snapshot_fs_edges(base_ns,ref_fs);
	check(base_edges==3,"the base namespace still holds the three edges");
	check(filesystem_umount(b)==0,"alias ledger: unmount the base middle alias");
	ledger.table=2;
	alias_ledger_check("the base middle alias drops one table reference",
		ref_fs,&ledger);
	check(filesystem_umount(a)==0,"alias ledger: unmount the base source edge");
	ledger.table=1;
	alias_ledger_check("the base source drops its table reference",ref_fs,&ledger);
	check(filesystem_umount(c)==0,"alias ledger: unmount the base last alias");
	ledger.table=0,ledger.alias_owner=0;
	alias_ledger_check("the last base alias releases the shared owner chain",
		ref_fs,&ledger);
	file_unref(a),a=NULL;
	ref_fs=NULL;
done:
	if(caller)file_unref(caller);
	if(source1)file_unref(source1);
	if(source2)file_unref(source2);
	if(clone_ns)ns_put(&clone_ns->ns);
	if(clone_proxy)nsproxy_put(clone_proxy);
	if(clone_installed&&base_proxy){
		if(task_nsproxy_install(task_current(),base_proxy)==0)base_proxy=NULL;
	}
	if(base_proxy)nsproxy_put(base_proxy);
	if(c)file_unref(c);
	if(b)file_unref(b);
	if(a)file_unref(a);
	if(base_mounted&&base){
		if(filesystem_umount(base)!=0)filesystem_umount2(base,MNT_DETACH);
	}
	if(base)file_unref(base);
}

void test_recursive_bind_self_copy(void){
	file*base=NULL,*src=NULL,*child=NULL,*dst=NULL;
	filesystem*fs=NULL;
	bool base_mounted=false,src_mounted=false,child_mounted=false;
	int r;
	if(file_open(NULL,&base,"/usr/lib",FILE_READ)!=0||
		filesystem_mount(base,"tmpfs","rbind",NULL,NULL)!=0){
		check(false,"recursive bind: prepare a writable parent");
		goto done;
	}
	base_mounted=true;
	if(file_create(base,&src,"rbind-src",FILE_DIR|FILE_READ,0755)!=0){
		check(false,"recursive bind: create the source");
		goto done;
	}
	if(filesystem_mount(src,"tmpfs","rbind-src",NULL,NULL)!=0){
		check(false,"recursive bind: mount the source");
		goto done;
	}
	src_mounted=true;
	if(file_create(src,&dst,"dst",FILE_DIR|FILE_READ,0755)!=0||
		file_create(src,&child,"child",FILE_DIR|FILE_READ,0755)!=0||
		filesystem_mount(child,"tmpfs","rbind-child",NULL,NULL)!=0){
		check(false,"recursive bind: create the target and descendant");
		goto done;
	}
	child_mounted=true;
	r=filesystem_bind(src,dst,true);
	if(r)log_error("recursive bind failed: %s",strerror(r));
	check(r==0,
		"recursive bind into its own subtree succeeds");
	check(filesystem_lookup_mount_checked("/usr/lib/rbind-src/dst",&fs)==0&&fs,
		"the recursive bind creates its target root");
	if(fs)filesystem_unref(fs),fs=NULL;
	check(filesystem_lookup_mount_checked("/usr/lib/rbind-src/dst/child",&fs)==0&&fs,
		"the recursive bind copies an existing descendant");
	if(fs)filesystem_unref(fs),fs=NULL;
	check(filesystem_lookup_mount_checked("/usr/lib/rbind-src/dst/dst",&fs)==0&&!fs,
		"the recursive bind does not copy the target it just created");
	if(fs)filesystem_unref(fs),fs=NULL;
done:
	if(src&&dst)filesystem_umount2(dst,MNT_DETACH);
	if(child_mounted)check(filesystem_umount(child)==0,
		"recursive bind: unmount the source descendant");
	if(dst)file_unref(dst),dst=NULL;
	if(child)file_unref(child),child=NULL;
	if(src_mounted)check(filesystem_umount(src)==0,
		"recursive bind: unmount the source");
	if(src)file_unref(src),src=NULL;
	if(base_mounted)check(filesystem_umount(base)==0,
		"recursive bind: unmount the writable parent");
	if(base)file_unref(base);
}

static int umount_detach_mount_task(void*arg){
	umount_detach_case*test=arg;
	test->result=filesystem_mount_ex(test->mountpoint,
		"umount-detach-selftest","selftest",test,0,NULL,&test->fs);
	return test->result;
}

void test_umount_detach_race(void){
	umount_detach_case test={0};
	task*thread=NULL;
	int status=EIO,detach=EINVAL;
	bool started=false,entered=false;
	completion_init(&test.entered,"umount-detach-entered");
	if(file_open(NULL,&test.mountpoint,"/usr/lib",FILE_READ)!=0){
		check(false,"detach race: open a mount point");
		return;
	}
	thread=task_create_kernel_ex("umount-detach-selftest",
		umount_detach_mount_task,&test,TASK_PRIORITY_DEFAULT,false);
	if(!thread||!(thread->signals=signal_state_new())){
		check(false,"detach race: create a mounting task");
		goto done;
	}
	if(task_start(thread)!=0){
		check(false,"detach race: start a mounting task");
		task_free(thread),thread=NULL;
		goto done;
	}
	started=true;
	entered=wait_for_completion_timeout(&test.entered,1000)==0;
	if(entered)detach=filesystem_umount2(test.mountpoint,MNT_DETACH);
	__atomic_store_n(&test.released,true,__ATOMIC_RELEASE);
	if(started){
		check(!task_join(thread,&status),"detach race: join the mounting task");
		thread=NULL;
	}
	check(entered&&detach==EBUSY&&test.result==0&&status==0,
		"MNT_DETACH refuses a mount whose mount callback is still active");
done:
	__atomic_store_n(&test.released,true,__ATOMIC_RELEASE);
	if(thread)task_free(thread);
	if(test.result==0)check(filesystem_umount(test.mountpoint)==0,
		"detach race: unmount the completed mount");
	file_unref(test.mountpoint);
}

void test_map(void){
	uintptr_t addr=0;
	size_t size=0;
	file*fo=NULL;
	if(file_open(NULL,&fo,"/usr/bin/esysmgr",FILE_ROX)!=0){
		check(false,"open init for mapping");
		return;
	}
	file_get_size(fo,&size);
	check(file_map(fo,&addr,0,16,FILE_READ)==0&&addr!=0,"map the head of a file");
	if(addr)check(memcmp((void*)addr,"\177ELF",4)==0,"the mapping shows the file contents");
	// a mapping must not be allowed to run off the end of the file
	check(file_map(fo,&addr,0,size+1,FILE_READ)!=0,"mapping past the end is refused");
	check(file_map(fo,&addr,size+1,16,FILE_READ)!=0,"mapping from past the end is refused");
	check(file_map(fo,&addr,0,16,FILE_WRITE)!=0,"mapping writable is refused");
	file_unref(fo);
}

void test_shared_folder(void){
	off_t pos=0;
	file*a=NULL,*b=NULL;
	file*root=filesystem_get_root();
	/*
	 * "/" and anything ending in ".." resolve to a folder that already
	 * exists rather than to a new handle, so opening them must not reset
	 * the state every other holder is looking at.
	 */
	if(file_open(NULL,&a,"/",FILE_READ)!=0||file_open(NULL,&b,"/usr/..",FILE_READ)!=0){
		check(false,"open the root two ways");
		if(a)file_unref(a);
		if(b)file_unref(b);
		return;
	}
	check(a==b,"/ and /usr/.. give the same folder");
	check(a==root,"and that folder is the root itself");
	check(file_get_pos(a,&pos)==0&&pos==0,"opening a shared folder leaves it untouched");
	file_unref(a);
	file_unref(b);
	check(root->refcnt>0,"the root survives being closed");
}

void test_refcount(void){
	file*a=NULL,*b=NULL;
	file*root=filesystem_get_root();
	int before=root->refcnt;
	/*
	 * Two opens of the same path give two independent handles, and both
	 * keep the root alive because every file references its parent.
	 */
	if(file_open(NULL,&a,"/usr/bin/esysmgr",FILE_READ)!=0||file_open(NULL,&b,"/usr/bin/esysmgr",FILE_READ)!=0){
		check(false,"open init twice");
		if(a)file_unref(a);
		if(b)file_unref(b);
		return;
	}
	check(a!=b,"two opens give two handles");
	check(root->refcnt>before,"an open handle holds the root");
	// positions are per handle, not shared
	check(file_set_pos(a,8)==0,"seek one handle");
	check(a->pos==8&&b->pos==0,"handles have independent positions");
	file_unref(a);
	file_unref(b);
	check(root->refcnt==before,"closing handles releases the root again");
}

/* A cloned filesystem context, as fork makes one, gives back exactly what it took. */
void test_context_clone(void){
	file*root=NULL,*cwd=NULL,*base=NULL,*inside=NULL;
	fs_context*ctx=NULL,*clone=NULL;
	bool mounted=false;
	if(file_open(NULL,&root,"/usr",FILE_READ)!=0||file_open(NULL,&cwd,"/usr/lib",FILE_READ)!=0||
		!(ctx=fs_context_new(root,cwd,022))){
		check(false,"context clone: prepare a root and a working directory");
		goto done;
	}
	int root_refs=root->refcnt,cwd_refs=cwd->refcnt;
	clone=fs_context_clone(ctx);
	check(clone&&root->refcnt==root_refs+1&&cwd->refcnt==cwd_refs+1,"a clone holds one reference to each directory");
	fs_context_put(clone),clone=NULL;
	check(root->refcnt==root_refs&&cwd->refcnt==cwd_refs,"putting the clone releases both");
	fs_context_put(ctx),ctx=NULL;
	if(file_open(NULL,&base,"/usr/lib",FILE_READ)!=0||
		filesystem_mount(base,"tmpfs","clone-refs",NULL,NULL)!=0){
		check(false,"context clone: mount a filesystem to work in");
		goto done;
	}
	mounted=true;
	if(file_open(NULL,&inside,"/usr/lib",FILE_READ)!=0||!(ctx=fs_context_new(NULL,inside,022))){
		check(false,"context clone: work inside the mount");
		goto done;
	}
	file_unref(inside),inside=NULL;
	clone=fs_context_clone(ctx);
	check(clone!=NULL,"context clone: clone a context inside the mount");
	fs_context_put(clone),clone=NULL;
	fs_context_put(ctx),ctx=NULL;
	int r=filesystem_umount(base);
	check(r==0,"the mount can be removed once both contexts have left it");
	if(!r)mounted=false;
done:
	fs_context_put(clone);
	fs_context_put(ctx);
	if(inside)file_unref(inside);
	if(mounted)filesystem_umount2(base,MNT_DETACH);
	if(base)file_unref(base);
	if(cwd)file_unref(cwd);
	if(root)file_unref(root);
}

static bool mount_snapshot_has(
	mnt_namespace*ns,const char*target,const char*source
){
	filesystem_mount_record*records=NULL;
	size_t written=0,total=0;
	bool found=false;
	if(filesystem_mount_snapshot_ns(ns,NULL,0,&written,&total)!=0||!total)
		return false;
	if(!(records=zalloc(total*sizeof(*records))))return false;
	if(filesystem_mount_snapshot_ns(ns,records,total,&written,&total)==0)
		for(size_t i=0;i<written;i++)if(!strcmp(records[i].target,target)&&
			!strcmp(records[i].source,source)){
			found=true;
			break;
		}
	free(records);
	return found;
}

static bool mount_uses_fs(const char*target,filesystem*fs){
	filesystem*found=NULL;
	int r=filesystem_lookup_mount_checked(target,&found);
	bool same=r==0&&found==fs;
	if(found)filesystem_unref(found);
	return same;
}

static void test_mount_scope(file*d){
	file*source=NULL,*target=NULL,*root_dir=NULL,*mountpoint=NULL;
	file*bindpoint=NULL,*moved=NULL,*view=NULL,*old_root=NULL,*old_cwd=NULL;
	task*tsk=task_current();
	bool mounted=false;
	if(file_create(d,&source,"bind-source",FILE_READ|FILE_WRITE,0644)==0&&
		file_create(d,&target,"bind-target",FILE_READ|FILE_WRITE,0644)==0){
		check(filesystem_bind(source,target,false)==0,
			"bind a regular file onto a regular file");
		if(file_open(NULL,&view,"/usr/lib/bind-target",FILE_PATH)==0){
			check(view->fs==source->fs&&view->ino==source->ino,
				"a file bind exposes the source inode");
			file_unref(view),view=NULL;
		}else check(false,"resolve a regular file bind target");
		check(filesystem_umount(target)==0,"unmount a regular file bind");
	}else check(false,"create regular files for a bind mount");
	if(file_create(d,&root_dir,"scope-root",FILE_DIR|FILE_READ,0755)==0&&
		file_create(root_dir,&mountpoint,"mountpoint",FILE_DIR|FILE_READ,0755)==0&&
		file_create(root_dir,&bindpoint,"bindpoint",FILE_DIR|FILE_READ,0755)==0&&
		file_create(root_dir,&moved,"moved",FILE_DIR|FILE_READ,0755)==0){
		old_root=task_get_root(tsk),old_cwd=task_get_cwd(tsk);
		check(task_set_root(tsk,root_dir)==0,"enter a new root for mount tests");
		check(filesystem_bind(mountpoint,bindpoint,false)==0,
			"bind a directory after chroot");
		check(filesystem_umount(bindpoint)==0,
			"unmount a directory bind after chroot");
		if(filesystem_mount(mountpoint,"tmpfs","rooted",NULL,NULL)==0){
			mounted=true;
			check(filesystem_move(mountpoint,moved)==0,
				"move a mount after chroot");
			if(filesystem_umount(moved)==0)mounted=false;
			else check(false,"unmount a moved mount after chroot");
		}else check(false,"mount after chroot");
		if(mounted)filesystem_umount(mountpoint);
		if(old_root)check(task_set_root(tsk,old_root)==0,
			"restore the original root");
		if(old_cwd)check(task_set_cwd(tsk,old_cwd)==0,
			"restore the original working directory");
	}else check(false,"create the chroot mount fixture");
	if(source)file_unref(source);
	if(target)file_unref(target);
	if(root_dir)file_unref(root_dir);
	if(mountpoint)file_unref(mountpoint);
	if(bindpoint)file_unref(bindpoint);
	if(moved)file_unref(moved);
	if(old_root)file_unref(old_root);
	if(old_cwd)file_unref(old_cwd);
}

static void test_tombstone_readonly_bind(file*d){
	file*source=NULL,*target=NULL,*view=NULL,*created=NULL;
	bool bound=false,readonly=false;
	int r;
	if(file_create(d,&source,"tombstone-bind-source",FILE_DIR|FILE_READ,0755)!=0||
		file_create(d,&target,"tombstone-bind-target",FILE_DIR|FILE_READ,0755)!=0){
		check(false,"create directories for the tombstone bind test");
		goto done;
	}
	r=filesystem_bind(source,target,false);
	bound=r==0;
	check(bound,
		"bind a tombstone source directory");
	readonly=bound&&filesystem_remount(
		target,MS_BIND|MS_REMOUNT|MS_RDONLY)==0;
	check(readonly,
		"remount the tombstone bind read-only");
	if(readonly&&file_open(NULL,&view,"/usr/lib/tombstone-bind-target",
		FILE_PATH|FILE_DIR)==0){
		r=file_create_owner(view,&created,"tombstone-test",
			FILE_RW|FILE_EXCL,0600,1000,1000);
		check(r==EROFS&&!created,
			"a read-only bind mount refuses a tombstone write");
	}else check(false,"open the read-only tombstone bind");
done:
	if(view&&bound&&filesystem_umount(view)==0)bound=false;
	if(bound&&filesystem_umount(target)==0)bound=false;
	if(created){
		(void)file_remove(created);
		file_unref(created);
	}
	if(view)file_unref(view);
	if(source){
		(void)file_remove(source);
		file_unref(source);
	}
	if(target){
		(void)file_remove(target);
		file_unref(target);
	}
}

typedef struct mount_move_rollback{
	size_t fail_after_descendants;
	size_t last_descendants;
	bool armed;
	bool injected;
}mount_move_rollback;

static int mount_move_rollback_hook(void*data,size_t descendants){
	mount_move_rollback*test=data;
	if(!test||!test->armed)return 0;
	test->last_descendants=descendants;
	if(descendants<test->fail_after_descendants)return 0;
	test->armed=false;
	test->injected=true;
	return EIO;
}

static int unmount_path_for_test(const char*path){
	file*at=NULL;
	int r;
	if(file_open(NULL,&at,path,FILE_PATH|FILE_DIR)!=0)return ENOENT;
	r=filesystem_umount(at);
	if(r)r=filesystem_umount2(at,MNT_DETACH);
	file_unref(at);
	return r;
}

static int unmount_either_for_test(const char*new_path,const char*old_path){
	int r=unmount_path_for_test(new_path);
	if(r)r=unmount_path_for_test(old_path);
	return r;
}

void test_mount_move_rollback(void){
	static const char root_old[]="/usr/lib/mv-rollback-src";
	static const char root_new[]="/usr/lib/mv-rollback-dst";
	static const char child1_old[]="/usr/lib/mv-rollback-src/child1";
	static const char child1_new[]="/usr/lib/mv-rollback-dst/child1";
	static const char child2_old[]="/usr/lib/mv-rollback-src/child2";
	static const char child2_new[]="/usr/lib/mv-rollback-dst/child2";
	static const char keep_path[]="/usr/lib/mv-rollback-keep";
	file*base=NULL,*src=NULL,*dst=NULL,*child1=NULL,*child2=NULL,*keep=NULL;
	file*marker=NULL,*probe=NULL,*keep_alias=NULL;
	struct mount_entry*keep_mount=NULL;
	filesystem*keep_fs=NULL;
	filesystem*child1_fs=NULL,*child2_fs=NULL;
	mount_move_rollback test={0};
	filesystem_mount_tree_snapshot*before=NULL,*after=NULL;
	bool base_mounted=false,child1_mounted=false,child2_mounted=false;
	bool keep_mounted=false,retried=false;
	int r;
	if(file_open(NULL,&base,"/usr/lib",FILE_READ)!=0||
		filesystem_mount(base,"tmpfs","move-rollback",NULL,NULL)!=0){
		check(false,"move rollback: prepare a writable parent");
		goto done;
	}
	base_mounted=true;
	if(file_create(base,&src,"mv-rollback-src",FILE_DIR|FILE_READ,0755)!=0||
		file_create(base,&dst,"mv-rollback-dst",FILE_DIR|FILE_READ,0755)!=0||
		file_create(base,&keep,"mv-rollback-keep",FILE_DIR|FILE_READ,0755)!=0){
		check(false,"move rollback: create the source, target, and alias dir");
		goto done;
	}
	if(filesystem_mount(src,"tmpfs","move-rollback-src",NULL,NULL)!=0){
		check(false,"move rollback: mount the source");
		goto done;
	}
	if(file_create(src,&child1,"child1",FILE_DIR|FILE_READ,0755)!=0||
		filesystem_mount(child1,"tmpfs","move-rollback-child1",NULL,NULL)!=0){
		check(false,"move rollback: mount the first descendant");
		goto done;
	}
	child1_mounted=true,child1_fs=child1->fs;
	if(file_create(src,&child2,"child2",FILE_DIR|FILE_READ,0755)!=0||
		filesystem_mount(child2,"tmpfs","move-rollback-child2",NULL,NULL)!=0){
		check(false,"move rollback: mount the second descendant");
		goto done;
	}
	child2_mounted=true,child2_fs=child2->fs;
	if(file_create(child1,&marker,"marker",FILE_READ|FILE_WRITE,0600)!=0){
		check(false,"move rollback: create descendant markers");
		goto done;
	}
	file_unref(marker),marker=NULL;
	if(file_create(child2,&marker,"marker",FILE_READ|FILE_WRITE,0600)!=0){
		check(false,"move rollback: create descendant markers");
		goto done;
	}
	file_unref(marker),marker=NULL;
	if(filesystem_bind(src,keep,false)!=0){
		check(false,"move rollback: bind an alias outside the moved tree");
		goto done;
	}
	keep_mounted=true;
	before=filesystem_mount_tree_snapshot_take();
	check(before&&filesystem_mount_tree_snapshot_count(before)>=4,
		"move rollback: snapshot the complete mount tree");
	if(!before)goto done;
	test.fail_after_descendants=1;
	test.armed=true,test.injected=false,test.last_descendants=0;
	filesystem_set_move_commit_test_hook(mount_move_rollback_hook,&test);
	r=filesystem_move(src,dst);
	filesystem_set_move_commit_test_hook(NULL,NULL);
	after=filesystem_mount_tree_snapshot_take();
	check(r==EIO&&test.injected,
		"a first-descendant move failure aborts the transaction");
	check(test.last_descendants==1,
		"the first injected failure happens after one descendant update");
	check(filesystem_mount_tree_snapshot_same(before,after),
		"a first-descendant failure leaves the whole mount tree unchanged");
	filesystem_mount_tree_snapshot_free(after),after=NULL;
	test.fail_after_descendants=2;
	test.armed=true,test.injected=false,test.last_descendants=0;
	filesystem_set_move_commit_test_hook(mount_move_rollback_hook,&test);
	r=filesystem_move(src,dst);
	filesystem_set_move_commit_test_hook(NULL,NULL);
	after=filesystem_mount_tree_snapshot_take();
	check(r==EIO&&test.injected,
		"a last-descendant move failure aborts the transaction");
	check(test.last_descendants==2,
		"the last injected failure happens after both descendant updates");
	check(filesystem_mount_tree_snapshot_same(before,after),
		"a last-descendant failure leaves the whole mount tree unchanged");
	filesystem_mount_tree_snapshot_free(after),after=NULL;
	r=filesystem_move(src,dst);
	retried=r==0;
	check(r==0,"the restored tree can move after both injected failures");
	if(retried){
		check(mount_uses_fs(root_new,src->fs),
			"the retry moves the root mount");
		check(mount_uses_fs(child1_new,child1_fs)&&
			mount_uses_fs(child2_new,child2_fs),
			"the retry moves both descendant mounts");
		check(!mount_uses_fs(root_old,src->fs)&&
			!mount_uses_fs(child1_old,child1_fs)&&
			!mount_uses_fs(child2_old,child2_fs),
			"the retry leaves no mount at the old paths");
		check(filesystem_lookup_file_mount(keep_path,&keep_mount,&keep_fs,
			&keep_alias)==0&&keep_mount&&
			keep_alias&&keep_alias->alias_of&&keep_alias->ino==src->ino,
			"the retry leaves the outside alias metadata unchanged");
		check(file_open(NULL,&probe,"/usr/lib/mv-rollback-dst/child1/marker",
			FILE_READ)==0&&probe,
			"the retry publishes the first descendant marker");
		if(probe)file_unref(probe),probe=NULL;
		check(file_open(NULL,&probe,"/usr/lib/mv-rollback-dst/child2/marker",
			FILE_READ)==0&&probe,
			"the retry publishes the second descendant marker");
		if(probe)file_unref(probe),probe=NULL;
	}
done:
	filesystem_set_move_commit_test_hook(NULL,NULL);
	filesystem_mount_tree_snapshot_free(before);
	filesystem_mount_tree_snapshot_free(after);
	if(probe)file_unref(probe);
	if(keep_alias)file_unref(keep_alias);
	if(keep_fs)filesystem_unref(keep_fs);
	if(keep_mount)file_mount_put(keep_mount);
	if(marker)file_unref(marker);
	if(child1_mounted&&unmount_either_for_test(child1_new,child1_old))
		check(false,"move rollback: unmount the first descendant");
	if(child2_mounted&&unmount_either_for_test(child2_new,child2_old))
		check(false,"move rollback: unmount the second descendant");
	if(keep_mounted&&unmount_path_for_test(keep_path))
		check(false,"move rollback: unmount the outside alias");
	if(base_mounted){
		if(unmount_either_for_test(root_new,root_old))
			check(false,"move rollback: unmount the source");
		if(filesystem_umount(base)!=0)filesystem_umount2(base,MNT_DETACH);
	}
	if(child2)file_unref(child2);
	if(child1)file_unref(child1);
	if(keep)file_unref(keep);
	if(dst)file_unref(dst);
	if(src)file_unref(src);
	if(base)file_unref(base);
}

static void test_pivot_mount(file*d){
	file*pivot_root=NULL,*put_old=NULL,*mountpoint=NULL;
	file*old_root=NULL,*old_cwd=NULL;
	task*tsk=task_current();
	bool mounted=false,pivot_mounted=false,pivoted=false;
	if(file_create(d,&pivot_root,"pivot-root",FILE_DIR|FILE_READ,0755)!=0||
		filesystem_mount(pivot_root,"tmpfs","pivot",NULL,NULL)!=0){
		check(false,"mount a filesystem for the pivot root test");
		goto done;
	}
	pivot_mounted=true;
	if(file_create(pivot_root,&put_old,"oldroot",FILE_DIR|FILE_READ,0755)!=0||
		file_create(pivot_root,&mountpoint,"mountpoint",FILE_DIR|FILE_READ,0755)!=0){
		check(false,"create directories below the pivot root");
		goto done;
	}
	old_root=task_get_root(tsk),old_cwd=task_get_cwd(tsk);
	if(filesystem_pivot_root(pivot_root,put_old)!=0){
		check(false,"pivot to a mounted root");
		goto done;
	}
	pivoted=true;
	if(filesystem_mount(mountpoint,"tmpfs","pivoted",NULL,NULL)==0){
		mounted=true;
		check(filesystem_umount(mountpoint)==0,
			"unmount a mount created after pivot_root");
		mounted=false;
	}else check(false,"mount after pivot_root");
done:
	if(mounted)filesystem_umount(mountpoint);
	if(old_root)check(task_set_root(tsk,old_root)==0,
		"restore the root after pivot_root");
	if(old_cwd)check(task_set_cwd(tsk,old_cwd)==0,
		"restore the working directory after pivot_root");
	if(pivoted)check(filesystem_umount(put_old)==0,
		"unmount the old root attached by pivot_root");
	if(put_old)file_unref(put_old),put_old=NULL;
	if(mountpoint)file_unref(mountpoint),mountpoint=NULL;
	if(pivot_mounted)check(filesystem_umount(pivot_root)==0,
		"unmount the pivot root filesystem");
	if(pivot_root)file_unref(pivot_root);
	if(old_root)file_unref(old_root);
	if(old_cwd)file_unref(old_cwd);
}

static bool symlink_target_is(file*link,const char*expected){
	char target[FILE_PATH_MAX];
	size_t used=0;
	return file_readlink(link,target,sizeof(target),&used)==0&&
		used==strlen(expected)&&!memcmp(target,expected,used);
}

static void test_symlink_rename(file*d){
	file*target=NULL,*link=NULL,*temp=NULL,*view=NULL,*move_dir=NULL;
	file*moved_link=NULL;
	if(file_create(d,&target,"symlink-target",FILE_READ|FILE_WRITE,0644)==0&&
		file_symlink(d,&link,"symlink-live","symlink-target")==0&&
		file_rename(link,d,"symlink-renamed")==0){
		if(file_open(NULL,&view,"/usr/lib/symlink-renamed",
			FILE_PATH|FILE_NOFOLLOW)==0){
			check(view->type==FILE_SYMLINK&&
				symlink_target_is(view,"symlink-target"),
				"rename a symlink to an existing file");
			check(filesystem_mount_path_still_valid(view,
				"/usr/lib/symlink-renamed",true)==0,
				"symlink validation uses FILE_NOFOLLOW");
			check(filesystem_mount_path_still_valid(view,
				"/usr/lib/symlink-renamed",false)==EBUSY,
				"symlink validation follows without FILE_NOFOLLOW");
			file_unref(view),view=NULL;
		}else check(false,"open the renamed symlink");
	}else check(false,"rename a symlink to an existing file");
	if(file_symlink(d,&temp,"symlink-temp","missing-target")==0&&
		file_rename(temp,d,"symlink-renamed")==0){
		if(file_open(NULL,&view,"/usr/lib/symlink-renamed",
			FILE_PATH|FILE_NOFOLLOW)==0){
			check(view->type==FILE_SYMLINK&&
				symlink_target_is(view,"missing-target"),
				"replace a symlink with an ln -sfn style rename");
			check(filesystem_mount_path_still_valid(view,
				"/usr/lib/symlink-renamed",true)==0,
				"dangling symlink validation uses FILE_NOFOLLOW");
			check(file_rename(view,d,"symlink-dangling")==0,
				"rename a dangling symlink");
			file_unref(view),view=NULL;
		}else check(false,"open the replaced symlink");
	}else check(false,"replace a symlink with an ln -sfn style rename");
	if(file_create(d,&move_dir,"symlink-move-dir",FILE_DIR|FILE_READ,0755)==0&&
		file_open(NULL,&view,"/usr/lib/symlink-dangling",
		FILE_PATH|FILE_NOFOLLOW)==0&&file_move(view,move_dir)==0){
		check(file_open(NULL,&moved_link,"/usr/lib/symlink-move-dir/symlink-dangling",
			FILE_PATH|FILE_NOFOLLOW)==0&&moved_link->type==FILE_SYMLINK&&
			symlink_target_is(moved_link,"missing-target"),
			"move a dangling symlink");
	}else check(false,"move a dangling symlink");
	if(target)file_unref(target);
	if(moved_link)file_unref(moved_link);
	if(link)file_unref(link);
	if(temp)file_unref(temp);
	if(view)file_unref(view);
	if(move_dir)file_unref(move_dir);
}

static void test_stale_rename(file*d){
	file*parent=NULL,*view=NULL,*file_handle=NULL,*renamed=NULL;
	if(file_create(d,&parent,"stale-cwd",FILE_DIR|FILE_READ,0755)==0&&
		file_create(parent,&file_handle,"old",FILE_READ|FILE_WRITE,0644)==0&&
		file_open(NULL,&view,"/usr/lib/stale-cwd",FILE_PATH|FILE_DIR)==0){
		check(file_rename(view,d,"stale-cwd-moved")==0,
			"rename a directory before reusing its stale parent");
		check(file_rename(file_handle,parent,"new")==0,
			"rename an ordinary file through a stale parent without mounts");
		if(file_open(NULL,&renamed,"/usr/lib/stale-cwd-moved/new",FILE_PATH)==0){
			check(renamed->type==FILE_NORMAL,
				"a stale-parent rename reaches the renamed directory");
			file_unref(renamed),renamed=NULL;
		}else check(false,"open a file renamed through a stale parent");
	}else check(false,"set up a stale-parent rename");
	if(parent)file_unref(parent);
	if(view)file_unref(view);
	if(file_handle)file_unref(file_handle);
	if(renamed)file_unref(renamed);
}

static void test_stale_file_bind_decoy(file*d){
	file*parent=NULL,*view=NULL,*target=NULL,*source=NULL;
	file*decoy_parent=NULL,*decoy_file=NULL,*decoy_source=NULL;
	file*moved_dir=NULL,*mounted=NULL;
	filesystem*decoy_fs=NULL;
	if(file_create(d,&parent,"stale-bind",FILE_DIR|FILE_READ,0755)==0&&
		file_create(parent,&target,"file",FILE_READ|FILE_WRITE,0644)==0&&
		file_create(parent,&source,"bind-source",FILE_READ|FILE_WRITE,0644)==0&&
		filesystem_bind(source,target,false)==0&&
		file_open(NULL,&view,"/usr/lib/stale-bind",FILE_PATH|FILE_DIR)==0){
		check(file_rename(view,d,"stale-moved")==0,
			"rename a parent with a file bind before reusing its target");
		if(file_create(d,&decoy_parent,"stale-bind",FILE_DIR|FILE_READ,0755)==0&&
			file_create(decoy_parent,&decoy_file,"file",FILE_READ|FILE_WRITE,0644)==0&&
			file_create(d,&decoy_source,"decoy-source",FILE_READ|FILE_WRITE,0644)==0&&
			filesystem_bind(decoy_source,decoy_file,false)==0&&
			filesystem_lookup_mount_checked("/usr/lib/stale-bind/file",&decoy_fs)==0&&
			decoy_fs&&
			file_open(NULL,&moved_dir,"/usr/lib/stale-moved",FILE_PATH|FILE_DIR)==0){
			check(file_rename(target,moved_dir,"file2")==EBUSY,
				"a stale file handle cannot move a decoy file bind");
			check(mount_uses_fs("/usr/lib/stale-bind/file",decoy_fs),
				"a stale file rename leaves the decoy bind on its path");
		}else check(false,"create a decoy file bind at the stale path");
		if(decoy_file&&filesystem_umount(decoy_file)==0)
			log_debug("unmounted the stale-path decoy file bind");
		if(file_open(NULL,&mounted,"/usr/lib/stale-moved/file",FILE_PATH)==0){
			check(filesystem_umount(mounted)==0,
				"unmount the original file bind after the stale rename test");
			file_unref(mounted),mounted=NULL;
		}
	}else check(false,"set up a stale file bind decoy");
	if(parent)file_unref(parent);
	if(view)file_unref(view);
	if(target)file_unref(target);
	if(source)file_unref(source);
	if(decoy_parent)file_unref(decoy_parent);
	if(decoy_file)file_unref(decoy_file);
	if(decoy_source)file_unref(decoy_source);
	if(moved_dir)file_unref(moved_dir);
	if(decoy_fs)filesystem_unref(decoy_fs);
}

static void test_bind_rename(file*d){
	file*src=NULL,*parent=NULL,*target=NULL,*parent_view=NULL;
	file*src_file=NULL,*src_nested=NULL,*src_after=NULL,*bind_root=NULL;
	file*nested_target=NULL,*nested_view=NULL,*inside=NULL,*renamed=NULL;
	file*after_target=NULL;
	filesystem*nested_fs=NULL,*after_fs=NULL;
	bool bind_mounted=false,nested_mounted=false,after_mounted=false;
	if(file_create(d,&src,"bind-src",FILE_DIR|FILE_READ,0755)==0&&
		file_create(d,&parent,"bind-parent",FILE_DIR|FILE_READ,0755)==0&&
		file_create(parent,&target,"mnt",FILE_DIR|FILE_READ,0755)==0&&
		file_create(src,&src_file,"inside",FILE_READ|FILE_WRITE,0644)==0&&
		file_create(src,&src_nested,"nested",FILE_DIR|FILE_READ,0755)==0&&
		file_create(src,&src_after,"after",FILE_DIR|FILE_READ,0755)==0&&
		filesystem_bind(src,target,false)==0){
		bind_mounted=true;
		if(file_open(NULL,&nested_target,"/usr/lib/bind-parent/mnt/nested",
			FILE_PATH|FILE_DIR)==0&&
			filesystem_mount(nested_target,"tmpfs","nested-bind",NULL,
			&nested_fs)==0)nested_mounted=true;
		else check(false,"mount a nested filesystem below a bind mount");
		if(file_open(NULL,&parent_view,"/usr/lib/bind-parent",
			FILE_PATH|FILE_DIR)==0)
			check(file_rename(parent_view,d,"bind-moved")==0,
				"rename a parent above a bind mount");
		else check(false,"open the bind parent for rename");
		if(file_open(NULL,&bind_root,"/usr/lib/bind-moved/mnt",
			FILE_PATH|FILE_DIR)==0){
			check(bind_root->fs==src->fs&&bind_root->ino==src->ino,
				"a bind alias follows its renamed target");
			if(file_open(NULL,&nested_view,"/usr/lib/bind-moved/mnt/nested",
				FILE_PATH|FILE_DIR)==0)
				check(nested_view->fs==nested_fs,
					"a nested mount remains visible through a renamed bind");
			else check(false,"open a nested mount through a renamed bind");
			if(file_open(NULL,&inside,"/usr/lib/bind-moved/mnt/inside",
				FILE_PATH)==0)
				check(file_rename(inside,bind_root,"renamed")==0,
					"rename a file inside a bind after its parent moved");
			else check(false,"open a file inside a renamed bind");
			if(file_open(NULL,&renamed,"/usr/lib/bind-moved/mnt/renamed",
				FILE_PATH)==0)check(renamed->type==FILE_NORMAL,
				"a rename inside a renamed bind reaches the source");
			else check(false,"open the file renamed inside a bind");
			if(file_open(NULL,&after_target,"/usr/lib/bind-moved/mnt/after",
				FILE_PATH|FILE_DIR)==0&&
				filesystem_mount(after_target,"tmpfs","after-bind",NULL,
				&after_fs)==0)after_mounted=true;
			else check(false,"mount a new filesystem inside a renamed bind");
		}else check(false,"open a bind after its parent moved");
	}else check(false,"set up a bind mount rename");
	if(after_mounted)check(filesystem_umount(after_target)==0,
		"unmount the mount created inside a renamed bind");
	if(nested_mounted&&nested_view)
		check(filesystem_umount(nested_view)==0,
			"unmount the nested mount through the renamed bind");
	if(bind_mounted&&bind_root)check(filesystem_umount(bind_root)==0,
		"unmount the renamed bind");
	if(src)file_unref(src);
	if(parent)file_unref(parent);
	if(target)file_unref(target);
	if(parent_view)file_unref(parent_view);
	if(src_file)file_unref(src_file);
	if(src_nested)file_unref(src_nested);
	if(src_after)file_unref(src_after);
	if(bind_root)file_unref(bind_root);
	if(nested_target)file_unref(nested_target);
	if(nested_view)file_unref(nested_view);
	if(inside)file_unref(inside);
	if(renamed)file_unref(renamed);
	if(after_target)file_unref(after_target);
}

static void test_rename_busy_targets(file*d){
	file*parent=NULL,*mountpoint=NULL,*source=NULL,*mounted=NULL;
	file*file_parent=NULL,*file_src=NULL,*file_dst=NULL,*file_new=NULL;
	if(file_create(d,&parent,"busy-parent",FILE_DIR|FILE_READ,0755)==0&&
		file_create(parent,&mountpoint,"mountpoint",FILE_DIR|FILE_READ,0755)==0&&
		filesystem_mount(mountpoint,"tmpfs","busy-target",NULL,NULL)==0&&
		file_create(parent,&source,"source",FILE_DIR|FILE_READ,0755)==0){
		check(file_rename(source,parent,"mountpoint")==EBUSY,
			"renaming over a mountpoint returns EBUSY");
		if(file_open(NULL,&mounted,"/usr/lib/busy-parent/mountpoint",
			FILE_PATH)==0){
			check(filesystem_umount(mounted)==0,
				"unmount the busy mountpoint target");
			file_unref(mounted),mounted=NULL;
		}
	}else check(false,"set up a busy mountpoint rename");
	if(file_create(d,&file_parent,"busy-files",FILE_DIR|FILE_READ,0755)==0&&
		file_create(file_parent,&file_src,"source",FILE_READ|FILE_WRITE,0644)==0&&
		file_create(file_parent,&file_dst,"target",FILE_READ|FILE_WRITE,0644)==0&&
		filesystem_bind(file_src,file_dst,false)==0&&
		file_create(file_parent,&file_new,"new",FILE_READ|FILE_WRITE,0644)==0){
		check(file_rename(file_new,file_parent,"target")==EBUSY,
			"renaming over a file-bind target returns EBUSY");
		check(filesystem_umount(file_dst)==0,
			"unmount the busy file-bind target");
	}else check(false,"set up a busy file-bind rename");
	if(parent)file_unref(parent);
	if(mountpoint)file_unref(mountpoint);
	if(source)file_unref(source);
	if(file_parent)file_unref(file_parent);
	if(file_src)file_unref(file_src);
	if(file_dst)file_unref(file_dst);
	if(file_new)file_unref(file_new);
}

static void test_rename_into_subtree(file*d){
	file*dir=NULL,*sub=NULL,*mountpoint=NULL,*mounted=NULL;
	filesystem*fs=NULL;
	if(file_create(d,&dir,"subtree",FILE_DIR|FILE_READ,0755)==0&&
		file_create(dir,&sub,"sub",FILE_DIR|FILE_READ,0755)==0&&
		file_create(dir,&mountpoint,"mnt",FILE_DIR|FILE_READ,0755)==0&&
		filesystem_mount(mountpoint,"tmpfs","subtree",NULL,&fs)==0){
		check(file_rename(dir,sub,"moved")==EINVAL,
			"renaming a directory into its own subtree returns EINVAL");
		check(mount_uses_fs("/usr/lib/subtree/mnt",fs),
			"a rejected subtree rename leaves its mount attached");
		if(file_open(NULL,&mounted,"/usr/lib/subtree/mnt",FILE_PATH)==0){
			check(filesystem_umount(mounted)==0,
				"unmount the subtree test mount");
			file_unref(mounted),mounted=NULL;
		}else check(false,"resolve the subtree test mount for cleanup");
	}else check(false,"set up a rename into a subtree");
	if(dir)file_unref(dir);
	if(sub)file_unref(sub);
	if(mountpoint)file_unref(mountpoint);
	if(mounted)file_unref(mounted);
}

static void test_stale_mount_rename(file*d){
	file*base=NULL,*left=NULL,*view=NULL,*child=NULL,*mountpoint=NULL;
	file*mounted=NULL;
	filesystem*fs=NULL;
	if(file_create(d,&base,"stale-mount-parent",FILE_DIR|FILE_READ,0755)==0&&
		file_create(base,&left,"a",FILE_DIR|FILE_READ,0755)==0&&
		file_create(left,&child,"b",FILE_DIR|FILE_READ,0755)==0&&
		file_create(child,&mountpoint,"mnt",FILE_DIR|FILE_READ,0755)==0&&
		filesystem_mount(mountpoint,"tmpfs","stale-mount",NULL,&fs)==0&&
		file_open(NULL,&view,"/usr/lib/stale-mount-parent/a",
		FILE_PATH|FILE_DIR)==0){
		check(file_rename(view,base,"x")==0,
			"rename a mounted parent before reusing its stale child");
		check(file_rename(child,left,"c")!=0,
			"a stale mounted child cannot rename without a decoy");
		check(mount_uses_fs("/usr/lib/stale-mount-parent/x/b/mnt",fs),
			"a rejected stale mounted child keeps its mount attached");
		if(file_open(NULL,&mounted,"/usr/lib/stale-mount-parent/x/b/mnt",
			FILE_PATH)==0){
			check(filesystem_umount(mounted)==0,
				"unmount the stale-parent mount after rejection");
			file_unref(mounted),mounted=NULL;
		}else check(false,"resolve the stale-parent mount for cleanup");
	}else check(false,"set up a stale mounted child rename");
	if(base)file_unref(base);
	if(left)file_unref(left);
	if(view)file_unref(view);
	if(child)file_unref(child);
	if(mountpoint)file_unref(mountpoint);
	if(mounted)file_unref(mounted);
}

typedef struct umount_rename_race{
	completion entered;
	completion release;
	completion umount_done;
	completion rename_done;
	file*at;
	file*fo;
	file*folder;
	const char*name;
	int umount_result;
	int rename_result;
}umount_rename_race;

typedef struct move_lookup_race{
	completion entered;
	completion release;
	file*fo;
	file*folder;
	const char*name;
	int result;
}move_lookup_race;

static void umount_rename_hook(void*data){
	umount_rename_race*race=data;
	complete(&race->entered);
	(void)wait_for_completion(&race->release);
}

static int umount_rename_worker(void*data){
	umount_rename_race*race=data;
	race->umount_result=filesystem_umount(race->at);
	complete(&race->umount_done);
	return 0;
}

static int rename_race_worker(void*data){
	umount_rename_race*race=data;
	race->rename_result=file_rename(race->fo,race->folder,race->name);
	complete(&race->rename_done);
	return 0;
}

static void move_lookup_hook(void*data){
	move_lookup_race*race=data;
	complete(&race->entered);
	(void)wait_for_completion(&race->release);
}

static int move_lookup_worker(void*data){
	move_lookup_race*race=data;
	race->result=file_rename(race->fo,race->folder,race->name);
	return 0;
}

static void test_umount_rename(file*d){
	file*base=NULL,*parent=NULL,*child=NULL,*mountpoint=NULL;
	umount_rename_race race={0};
	task*umount_task=NULL,*rename_task=NULL;
	filesystem*left=NULL;
	int code,entered_r,wait_r;
	bool umount_started=false,rename_started=false;
	bool umount_joined=false,rename_joined=false;
	if(file_create(d,&base,"umount-race",FILE_DIR|FILE_READ,0755)==0&&
		file_create(base,&parent,"a",FILE_DIR|FILE_READ,0755)==0&&
		file_create(parent,&child,"b",FILE_DIR|FILE_READ,0755)==0&&
		file_create(child,&mountpoint,"mnt",FILE_DIR|FILE_READ,0755)==0&&
		filesystem_mount(mountpoint,"tmpfs","umount-race",NULL,NULL)==0){
		completion_init(&race.entered,"umount-entered");
		completion_init(&race.release,"umount-release");
		completion_init(&race.umount_done,"umount-done");
		completion_init(&race.rename_done,"rename-done");
		race.at=mountpoint,race.fo=parent,race.folder=base,race.name="x";
		filesystem_set_umount_sync_test_hook(umount_rename_hook,&race);
		umount_task=task_create_kernel_ex("umount-race",umount_rename_worker,
			&race,TASK_PRIORITY_DEFAULT,false);
		if(umount_task&&task_start(umount_task)==0){
			umount_started=true;
			entered_r=wait_for_completion_timeout(&race.entered,1000);
			check(entered_r==0,"umount reaches the sync test barrier");
			if(entered_r==0){
				rename_task=task_create_kernel_ex("rename-race",
					rename_race_worker,&race,TASK_PRIORITY_DEFAULT,false);
				if(rename_task&&task_start(rename_task)==0){
					rename_started=true;
					wait_r=wait_for_completion_timeout(&race.rename_done,500);
					check(wait_r==ETIMEDOUT,
						"rename waits for an in-flight umount");
				}else{
					if(rename_task)task_free(rename_task),rename_task=NULL;
					check(false,"start the racing rename task");
				}
			}
			complete(&race.release);
			if(task_join(umount_task,&code)==0&&code==0)
				umount_joined=true;
			else check(false,"join the racing umount task");
			umount_task=NULL;
			if(rename_started){
				if(task_join(rename_task,&code)==0&&code==0)
					rename_joined=true;
				else check(false,"join the racing rename task");
				rename_task=NULL;
			}
		}else{
			if(umount_task)task_free(umount_task),umount_task=NULL;
			complete(&race.release);
			check(false,"start the racing umount task");
		}
		filesystem_set_umount_sync_test_hook(NULL,NULL);
		if(umount_joined)check(race.umount_result==0,
			"an in-flight umount completes while a parent rename waits");
		if(rename_joined)check(race.rename_result==0,
			"a parent rename completes after an in-flight umount");
		if(umount_joined&&rename_joined){
			check(filesystem_lookup_mount_checked(
				"/usr/lib/umount-race/x/b/mnt",&left)==0&&left==NULL,
				"an in-flight umount leaves no stale mount entry");
			if(left)filesystem_unref(left);
		}
	}else check(false,"set up an umount and rename race");
	filesystem_set_umount_sync_test_hook(NULL,NULL);
	complete(&race.release);
	if(rename_started&&!rename_joined&&rename_task)task_join(rename_task,NULL);
	if(umount_started&&!umount_joined&&umount_task)task_join(umount_task,NULL);
	if(base)file_unref(base);
	if(parent)file_unref(parent);
	if(child)file_unref(child);
	if(mountpoint)file_unref(mountpoint);
}

static void test_move_lookup_race(file*d){
	file*base=NULL,*parent=NULL,*child=NULL,*mountpoint=NULL,*view=NULL;
	file*mounted=NULL;
	filesystem*lookup=NULL;
	move_lookup_race race={0};
	efi_file_volume volume={0};
	task*worker=NULL;
	filesystem*fs=NULL;
	int code,wait_r;
	bool started=false,joined=false;
	if(file_create(d,&base,"move-lookup",FILE_DIR|FILE_READ,0755)==0&&
		file_create(base,&parent,"a",FILE_DIR|FILE_READ,0755)==0&&
		file_create(parent,&child,"b",FILE_DIR|FILE_READ,0755)==0&&
		file_create(child,&mountpoint,"mnt",FILE_DIR|FILE_READ,0755)==0&&
		filesystem_mount(mountpoint,"tmpfs","move-lookup",NULL,&fs)==0){
		completion_init(&race.entered,"move-entered");
		completion_init(&race.release,"move-release");
		race.fo=parent,race.folder=base,race.name="x";
		filesystem_set_mount_move_commit_test_hook(move_lookup_hook,&race);
		volume.mount_id=fs->mount_id;
		volume.present=true;
		strlcpy(volume.target,"/usr/lib/move-lookup/x/b/mnt",
			sizeof(volume.target));
		worker=task_create_kernel_ex("move-lookup",move_lookup_worker,&race,
			TASK_PRIORITY_DEFAULT,false);
		if(worker&&task_start(worker)==0){
			started=true;
			check(wait_for_completion_timeout(&race.entered,1000)==0,
				"rename reaches the move commit test barrier");
			wait_r=file_open(NULL,&view,"/usr/lib/move-lookup/x/b/mnt",
				FILE_PATH|FILE_DIR);
			check(wait_r==EAGAIN,
				"an open during an active move does not get the underlying fs");
			if(view)file_unref(view),view=NULL;
			check(filesystem_lookup_mount_checked("/usr/lib/move-lookup/x/b/mnt",
				&lookup)==EAGAIN&&!lookup,
				"checked mount lookup reports an active move");
			if(lookup)filesystem_unref(lookup);
			check(efi_file_volume_live(NULL,&volume)==EAGAIN,
				"EFI volume lookup reports an active mount move");
			complete(&race.release);
			if(task_join(worker,&code)==0&&code==0)joined=true;
			if(joined)check(race.result==0,
				"the active move completes after the lookup retry window");
			check(efi_file_volume_live(NULL,&volume)==0,
				"EFI volume lookup sees the mount after the move commits");
			if(file_open(NULL,&mounted,"/usr/lib/move-lookup/x/b/mnt",
				FILE_PATH|FILE_DIR)==0){
				filesystem_umount(mounted);
				file_unref(mounted),mounted=NULL;
			}
		}else{
			if(worker)task_free(worker),worker=NULL;
			check(false,"start the move lookup race");
		}
		filesystem_set_mount_move_commit_test_hook(NULL,NULL);
		complete(&race.release);
		if(started&&!joined&&worker)task_join(worker,NULL);
	}else check(false,"set up a move lookup race");
	if(base)file_unref(base);
	if(parent)file_unref(parent);
	if(child)file_unref(child);
	if(mountpoint)file_unref(mountpoint);
	if(view)file_unref(view);
	if(mounted)file_unref(mounted);
}

typedef struct filesystem_move_review_race{
	completion entered,release;
	file*source,*target;
	int result;
}filesystem_move_review_race;

static int filesystem_move_review_pause(void*data,size_t descendants){
	filesystem_move_review_race*race=data;
	(void)descendants;
	complete(&race->entered);
	(void)wait_for_completion(&race->release);
	return 0;
}

static int filesystem_move_review_worker(void*data){
	filesystem_move_review_race*race=data;
	race->result=filesystem_move(race->source,race->target);
	return 0;
}

void test_filesystem_move_review(file*d){
	filesystem_move_review_race race={0};
	file*source=NULL,*target=NULL,*child=NULL,*mountpoint=NULL,*view=NULL,*plain=NULL;
	file*first=NULL,*other=NULL,*free_target=NULL,*old_target=NULL;
	file*stale=NULL,*fresh=NULL,*dest=NULL;
	filesystem*source_fs=NULL,*child_fs=NULL,*first_fs=NULL,*other_fs=NULL;
	filesystem*lookup_fs=NULL;
	task*worker=NULL;
	int code,r;
	bool started=false,joined=false,released=false;
	const char*child_path="/usr/lib/flash-move-review-src/child/mnt";
	const char*new_child_path="/usr/lib/flash-move-review-dst/child/mnt";

	if(file_create(d,&source,"flash-move-review-src",FILE_DIR|FILE_READ,0755)!=0||
		file_create(d,&target,"flash-move-review-dst",FILE_DIR|FILE_READ,0755)!=0||
		filesystem_mount(source,"tmpfs","flash-move-review",NULL,&source_fs)!=0||
		file_create(source,&child,"child",FILE_DIR|FILE_READ,0755)!=0||
		file_create(child,&mountpoint,"mnt",FILE_DIR|FILE_READ,0755)!=0||
		file_create(child,&plain,"plain",FILE_READ,0644)!=0||
		filesystem_mount(mountpoint,"tmpfs","flash-move-review-child",NULL,
		&child_fs)!=0){
		check(false,"move review: create the mount tree");
		goto move_done;
	}
	completion_init(&race.entered,"filesystem-move-review-entered");
	completion_init(&race.release,"filesystem-move-review-release");
	race.source=source,race.target=target;
	filesystem_set_move_commit_test_hook(filesystem_move_review_pause,&race);
	worker=task_create_kernel_ex("filesystem-move-review",
		filesystem_move_review_worker,&race,TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)!=0){
		if(worker)task_free(worker),worker=NULL;
		check(false,"move review: start the worker");
		goto move_release;
	}
	started=true;
	check(wait_for_completion_timeout(&race.entered,1000)==0,
		"MS_MOVE publishes a lookup retry window before table updates");
	r=file_open(NULL,&view,child_path,FILE_PATH|FILE_DIR);
	check(r==EAGAIN&&!view,
		"a descendant lookup restarts while MS_MOVE is active");
	if(view)file_unref(view),view=NULL;
	check(file_create(child,&view,"new",FILE_READ,0644)==EAGAIN&&!view&&
		file_mknod(child,&view,"new",FILE_PIPE,0644,0)==EAGAIN&&!view&&
		file_symlink(child,&view,"new","plain")==EAGAIN&&!view&&
		file_link(plain,child,"new")==EAGAIN,
		"and so does whatever creates a name in the moving tree");
	check(filesystem_lookup_mount_checked(new_child_path,&lookup_fs)==EAGAIN&&
		!lookup_fs,"the moved target lookup restarts while MS_MOVE is active");
	if(lookup_fs)filesystem_unref(lookup_fs),lookup_fs=NULL;
move_release:
	filesystem_set_move_commit_test_hook(NULL,NULL);
	if(!released)complete(&race.release),released=true;
	if(started){
		joined=task_join(worker,&code)==0&&code==0;
		worker=NULL;
	}
	check(joined&&race.result==0,
		"MS_MOVE commits after the lookup retry window closes");
	if(plain)file_unref(plain),plain=NULL;
	if(joined&&file_open(NULL,&view,new_child_path,FILE_PATH|FILE_DIR)==0){
		check(view->fs==child_fs,"MS_MOVE keeps the descendant mount identity");
		file*seen=file_attach_inode(view)?NULL:file_new_mount_view(view,NULL);
		check(seen&&seen->f_inode&&seen->f_inode==view->f_inode,"a view of a file has its inode");
		file_unref(seen);
		check(filesystem_umount(view)==0,"move review: unmount the descendant");
		file_unref(view),view=NULL;
	}else check(false,"move review: resolve the moved descendant");
	if(joined&&file_open(NULL,&view,"/usr/lib/flash-move-review-dst",
		FILE_PATH|FILE_DIR)==0){
		check(filesystem_umount(view)==0,"move review: unmount the moved source");
		file_unref(view),view=NULL;
	}else check(false,"move review: resolve the moved source");
move_done:
	filesystem_set_move_commit_test_hook(NULL,NULL);
	if(!released)complete(&race.release);
	if(worker)task_join(worker,NULL);
	if(view)file_unref(view);
	if(plain)file_unref(plain);
	if(mountpoint)file_unref(mountpoint);
	if(child)file_unref(child);
	if(target)file_unref(target);
	if(source)file_unref(source);

	if(file_create(d,&first,"flash-move-review-stale",FILE_DIR|FILE_READ,0755)!=0||
		file_create(d,&other,"flash-move-review-other",FILE_DIR|FILE_READ,0755)!=0||
		file_create(d,&free_target,"flash-move-review-free",FILE_DIR|FILE_READ,0755)!=0||
		file_create(d,&dest,"flash-move-review-dest",FILE_DIR|FILE_READ,0755)!=0||
		filesystem_mount(first,"tmpfs","flash-move-review-stale",NULL,&first_fs)!=0||
		filesystem_mount(other,"tmpfs","flash-move-review-other",NULL,&other_fs)!=0){
		check(false,"move review: create stale source fixtures");
		goto stale_done;
	}
	stale=file_ref(first);
	check(filesystem_move(first,free_target)==0,
		"move review: move the first source away from its old path");
	if(file_open(NULL,&old_target,"/usr/lib/flash-move-review-stale",
		FILE_PATH|FILE_DIR)==0){
		check(filesystem_move(other,old_target)==0,
			"move review: install a different mount at the stale path");
		file_unref(old_target),old_target=NULL;
	}else check(false,"move review: resolve the stale source path");
	check(filesystem_move(stale,dest)==EBUSY,
		"MS_MOVE rejects a stale source mount identity");
	if(file_open(NULL,&fresh,"/usr/lib/flash-move-review-stale",
		FILE_PATH|FILE_DIR)==0){
		check(filesystem_umount(fresh)==0,
			"move review: unmount the replacement source mount");
		file_unref(fresh),fresh=NULL;
	}
	if(file_open(NULL,&fresh,"/usr/lib/flash-move-review-free",
		FILE_PATH|FILE_DIR)==0){
		check(filesystem_umount(fresh)==0,
			"move review: unmount the first moved mount");
		file_unref(fresh),fresh=NULL;
	}
stale_done:
	if(fresh)file_unref(fresh);
	if(old_target)file_unref(old_target);
	if(stale)file_unref(stale);
	if(dest)file_unref(dest);
	if(free_target)file_unref(free_target);
	if(other)file_unref(other);
	if(first)file_unref(first);

	/* Rebind the same root at the old path to exercise mount-edge identity. */
	first=free_target=dest=stale=fresh=old_target=NULL;
	first_fs=NULL;
	if(file_create(d,&first,"flash-move-review-same-root",FILE_DIR|FILE_READ,0755)!=0||
		file_create(d,&free_target,"flash-move-review-same-free",FILE_DIR|FILE_READ,0755)!=0||
		file_create(d,&dest,"flash-move-review-same-dest",FILE_DIR|FILE_READ,0755)!=0||
		filesystem_mount(first,"tmpfs","flash-move-review-same",NULL,&first_fs)!=0){
		check(false,"move review: create same-root stale source");
		goto same_root_done;
	}
	stale=file_ref(first);
	check(filesystem_move(first,free_target)==0,
		"move review: move same-root source away");
	if(file_open(NULL,&old_target,"/usr/lib/flash-move-review-same-root",
		FILE_PATH|FILE_DIR)==0){
		check(filesystem_bind(first,old_target,false)==0,
			"move review: rebind the same root at the stale path");
		file_unref(old_target),old_target=NULL;
	}else check(false,"move review: resolve same-root stale path");
	check(filesystem_move(stale,dest)==EBUSY,
		"MS_MOVE rejects a replacement edge with the same root");
	if(file_open(NULL,&fresh,"/usr/lib/flash-move-review-same-root",
		FILE_PATH|FILE_DIR)==0){
		check(filesystem_umount(fresh)==0,"move review: unmount same-root replacement");
		file_unref(fresh),fresh=NULL;
	}
	if(file_open(NULL,&fresh,"/usr/lib/flash-move-review-same-free",
		FILE_PATH|FILE_DIR)==0){
		check(filesystem_umount(fresh)==0,"move review: unmount same-root source");
		file_unref(fresh),fresh=NULL;
	}
same_root_done:
	if(fresh)file_unref(fresh);
	if(old_target)file_unref(old_target);
	if(stale)file_unref(stale);
	if(dest)file_unref(dest);
	if(free_target)file_unref(free_target);
	if(first)file_unref(first);
}

typedef struct mount_detach_review{
	const char*parent_path,*child_path;
	bool atomic;
}mount_detach_review;

static void mount_detach_review_hook(void*data){
	mount_detach_review*test=data;
	filesystem*fs=NULL;
	bool parent_clear,child_clear;
	parent_clear=filesystem_lookup_mount_checked(test->parent_path,&fs)==0&&!fs;
	if(fs)filesystem_unref(fs),fs=NULL;
	child_clear=filesystem_lookup_mount_checked(test->child_path,&fs)==0&&!fs;
	if(fs)filesystem_unref(fs);
	test->atomic=parent_clear&&child_clear;
}

void test_mount_detach_review(file*d){
	static const char parent_path[]="/usr/lib/flash-detach-review";
	static const char child_path[]="/usr/lib/flash-detach-review/child";
	file*parent=NULL,*child=NULL,*new_parent=NULL,*view=NULL;
	filesystem*parent_fs=NULL,*child_fs=NULL;
	mount_detach_review test={.parent_path=parent_path,.child_path=child_path};
	int r;
	if(file_create(d,&parent,"flash-detach-review",FILE_DIR|FILE_READ,0755)!=0||
		filesystem_mount(parent,"tmpfs","flash-detach-review",NULL,&parent_fs)!=0||
		file_create(parent,&child,"child",FILE_DIR|FILE_READ,0755)!=0||
		filesystem_mount(child,"tmpfs","flash-detach-review-child",NULL,&child_fs)!=0){
		check(false,"detach review: create the mount subtree");
		goto done;
	}
	filesystem_set_umount_detach_test_hook(mount_detach_review_hook,&test);
	r=filesystem_umount2(parent,MNT_DETACH);
	filesystem_set_umount_detach_test_hook(NULL,NULL);
	check(r==0&&test.atomic,
		"MNT_DETACH removes the selected subtree atomically");
	if(file_open(NULL,&new_parent,parent_path,FILE_PATH|FILE_DIR)==0&&
		filesystem_bind(parent,new_parent,false)==0){
		check(filesystem_umount2(parent,MNT_DETACH)==EBUSY,
			"MNT_DETACH rejects a replacement edge with the same root");
		if(file_open(NULL,&view,parent_path,FILE_PATH|FILE_DIR)==0){
			check(view->fs==parent_fs,
				"a stale detach leaves the replacement mount attached");
			check(filesystem_umount2(view,MNT_DETACH)==0,
				"detach review: remove the replacement mount");
			file_unref(view),view=NULL;
		}else check(false,"detach review: resolve the replacement mount");
	}else check(false,"detach review: recreate the mount at the old path");
done:
	filesystem_set_umount_detach_test_hook(NULL,NULL);
	if(view)file_unref(view);
	if(new_parent)file_unref(new_parent);
	if(child)file_unref(child);
	if(parent)file_unref(parent);
}

#if __SIZEOF_POINTER__==4
typedef Elf32_Ehdr exec_retry_ehdr;
typedef Elf32_Phdr exec_retry_phdr;
#define EXEC_RETRY_ELF_CLASS ELFCLASS32
#elif __SIZEOF_POINTER__==8
typedef Elf64_Ehdr exec_retry_ehdr;
typedef Elf64_Phdr exec_retry_phdr;
#define EXEC_RETRY_ELF_CLASS ELFCLASS64
#else
#error unsupported pointer size
#endif

typedef struct exec_retry_race{
	completion rename_entered;
	completion rename_release;
	completion retry_seen;
	completion retry_resume;
	completion exec_done;
	file*parent;
	file*folder;
	const char*name;
	const char*exec_path;
	int rename_result;
	int exec_result;
	unsigned retry_count;
	bool image_ok,persistent;
}exec_retry_race;

static int exec_retry_write(file*f,bool dynamic,const char*interp){
	exec_retry_ehdr eh={0};
	exec_retry_phdr ph[2]={0};
	size_t interp_len=dynamic?strlen(interp)+1:0;
	bool interpreter = f && !strcmp(f->name, "ld.so");
	size_t image_size=2*PAGE_SIZE+interp_len;
	memcpy(eh.e_ident,ELFMAG,SELFMAG);
	eh.e_ident[EI_CLASS]=EXEC_RETRY_ELF_CLASS;
	eh.e_ident[EI_DATA]=ELFDATA2LSB;
	eh.e_ident[EI_VERSION]=EV_CURRENT;
	eh.e_type = interpreter ? ET_DYN : ET_EXEC;
	eh.e_machine=ELF_NATIVE_MACHINE;
	eh.e_version=EV_CURRENT;
	eh.e_entry = interpreter ? 0 : 0x400000;
	eh.e_phoff=sizeof(eh);
	eh.e_ehsize=sizeof(eh);
	eh.e_phentsize=sizeof(ph[0]);
	eh.e_phnum=dynamic?2:1;
	ph[0].p_type=PT_LOAD;
	ph[0].p_flags=PF_R|PF_X;
	ph[0].p_offset=PAGE_SIZE;
	ph[0].p_vaddr = interpreter ? 0 : 0x400000;
	ph[0].p_filesz=1;
	ph[0].p_memsz=1;
	ph[0].p_align=PAGE_SIZE;
	if(dynamic){
		ph[1].p_type=PT_INTERP;
		ph[1].p_flags=PF_R;
		ph[1].p_offset=2*PAGE_SIZE;
		ph[1].p_filesz=interp_len;
		ph[1].p_memsz=interp_len;
		ph[1].p_align=1;
	}
	if(file_truncate(f,image_size))return EIO;
	if(file_pwrite(f,0,&eh,sizeof(eh)))return EIO;
	if(file_pwrite(f,sizeof(eh),ph,eh.e_phnum*sizeof(ph[0])))return EIO;
	if(file_pwrite(f,PAGE_SIZE,"\x90",1))return EIO;
	if(dynamic&&file_pwrite(f,2*PAGE_SIZE,interp,interp_len))return EIO;
	return 0;
}

static bool exec_retry_dirs(
	file*d,const char*tag,file**base,file**parent,file**child,
	file**mountpoint
){
	file*b=NULL,*a=NULL,*c=NULL,*m=NULL;
	if(file_create(d,&b,tag,FILE_DIR|FILE_READ,0755)!=0||
		file_create(b,&a,"a",FILE_DIR|FILE_READ,0755)!=0||
		file_create(a,&c,"b",FILE_DIR|FILE_READ,0755)!=0||
		file_create(c,&m,"mnt",FILE_DIR|FILE_READ,0755)!=0){
		if(m)file_unref(m);
		if(c)file_unref(c);
		if(a)file_unref(a);
		if(b)file_unref(b);
		return false;
	}
	*base=b,*parent=a,*child=c,*mountpoint=m;
	return true;
}

static void exec_retry_pause(void*data){
	exec_retry_race*race=data;
	complete(&race->rename_entered);
	(void)wait_for_completion(&race->rename_release);
}

static int exec_retry_rename_worker(void*data){
	exec_retry_race*race=data;
	race->rename_result=file_rename(race->parent,race->folder,race->name);
	return 0;
}

static void exec_retry_observed(void*data){
	exec_retry_race*race=data;
	if(race->retry_count++==0){
		complete(&race->retry_seen);
		if(!race->persistent)(void)wait_for_completion(&race->retry_resume);
	}
}

static int exec_retry_exec_worker(void*data){
	exec_retry_race*race=data;
	exec_image image={0};
	char*argv[]={(char*)race->exec_path,NULL};
	char*envp[]={(char*)"PATH=/usr/bin",NULL};
	race->exec_result=exec_image_prepare(race->exec_path,argv,envp,&image);
	race->image_ok=race->exec_result==0&&image.mm&&image.entry;
	exec_image_discard(&image);
	complete(&race->exec_done);
	return 0;
}

static void exec_retry_drop_mount(file*mountpoint,const char*new_path){
	file*mounted=NULL;
	if(mountpoint&&filesystem_umount(mountpoint)==0)return;
	if(!new_path||file_open(NULL,&mounted,new_path,FILE_PATH|FILE_DIR)!=0)
		return;
	filesystem_umount(mounted);
	file_unref(mounted);
}

static void exec_retry_case(
	file*d,const char*tag,bool interpreter,bool persistent
){
	file*base=NULL,*parent=NULL,*child=NULL,*mountpoint=NULL,*fixture=NULL;
	exec_retry_race race={.persistent=persistent};
	static retry_deadline_observation observed;
	task*rename_task=NULL,*exec_task=NULL;
	char mount_path[FILE_PATH_MAX],exec_path[FILE_PATH_MAX];
	char interp_path[FILE_PATH_MAX];
	bool entered=false,released=false,rename_joined=false,exec_joined=false;
	bool retried=false,finished=false;
	int code;
	observed=(retry_deadline_observation){0};
	completion_init(&race.rename_entered,"exec-rename-entered");
	completion_init(&race.rename_release,"exec-rename-release");
	completion_init(&race.retry_seen,"exec-retry-seen");
	completion_init(&race.retry_resume,"exec-retry-resume");
	completion_init(&race.exec_done,"exec-done");
	snprintf(mount_path,sizeof(mount_path),"/usr/lib/%s/x/b/mnt",tag);
	if(interpreter)
		snprintf(exec_path,sizeof(exec_path),"/usr/lib/%s/main",tag);
	else
		snprintf(exec_path,sizeof(exec_path),"%s/prog",mount_path);
	if(!exec_retry_dirs(d,tag,&base,&parent,&child,&mountpoint)){
		check(false,"set up the exec retry mount fixture");
		goto done;
	}
	if(filesystem_mount(mountpoint,"tmpfs",tag,NULL,NULL)!=0){
		check(false,"mount the exec retry fixture");
		goto done;
	}
	if(interpreter){
		snprintf(interp_path,sizeof(interp_path),"%s/ld.so",mount_path);
		if(file_open_mode(mountpoint,&fixture,"ld.so",
			FILE_CREATE|FILE_RW|FILE_EXCL,0755)!=0||
			exec_retry_write(fixture,false,NULL)!=0){
			check(false,"create the exec retry interpreter");
			goto done;
		}
		file_unref(fixture),fixture=NULL;
		if(file_open_mode(base,&fixture,"main",
			FILE_CREATE|FILE_RW|FILE_EXCL,0755)!=0||
			exec_retry_write(fixture,true,interp_path)!=0){
			check(false,"create the exec retry program");
			goto done;
		}
	}else if(file_open_mode(mountpoint,&fixture,"prog",
		FILE_CREATE|FILE_RW|FILE_EXCL,0755)!=0||
		exec_retry_write(fixture,false,NULL)!=0){
		check(false,"create the exec retry program");
		goto done;
	}
	if(fixture)file_unref(fixture),fixture=NULL;
	race.parent=parent,race.folder=base,race.name="x",race.exec_path=exec_path;
	filesystem_set_mount_move_commit_test_hook(exec_retry_pause,&race);
	rename_task=task_create_kernel_ex("exec-retry-rename",
		exec_retry_rename_worker,&race,TASK_PRIORITY_DEFAULT,false);
	if(!rename_task||task_start(rename_task)!=0){
		if(rename_task)task_free(rename_task),rename_task=NULL;
		check(false,"start the exec retry rename");
		goto done;
	}
	entered=wait_for_completion_timeout(&race.rename_entered,1000)==0;
	if(!entered){
		check(false,"pause the exec retry rename");
		goto done;
	}
	file_open_set_retry_test_hook(exec_retry_observed,&race);
	if(persistent)filesystem_set_mount_restart_expired_test_hook(retry_deadline_expired,&observed);
	exec_task=task_create_kernel_ex("exec-retry-lookup",
		exec_retry_exec_worker,&race,TASK_PRIORITY_DEFAULT,false);
	observed.worker=exec_task;
	if(!exec_task||task_start(exec_task)!=0){
		if(exec_task)task_free(exec_task),exec_task=NULL;
		check(false,"start the exec retry lookup");
		goto done;
	}
	if(!persistent){
		retried=wait_for_completion_timeout(&race.retry_seen,2000)==0;
		if(!released){complete(&race.rename_release);released=true;}
		if(task_join(rename_task,&code)==0&&code==0)rename_joined=true;
		complete(&race.retry_resume);
		if(task_join(exec_task,&code)==0&&code==0)exec_joined=true;
		rename_task=NULL,exec_task=NULL;
		check(retried,"exec lookup retries during an active mount move");
		check(rename_joined&&race.rename_result==0,
			"exec retry rename commits after the lookup");
		check(exec_joined&&race.exec_result==0&&race.image_ok,
			"exec opens the moved file after the retry");
		check(race.retry_count>0,"exec retry count is observed");
	}else{
		finished=wait_for_completion_timeout(&race.exec_done,5000)==0;
		check(finished,"a persistently blocked exec lookup finishes");
		check(race.exec_result==EAGAIN,
			"a persistently blocked exec lookup returns bounded EAGAIN");
		check(race.retry_count>0&&
			race.retry_count<=MOUNT_RESTART_TEST_COUNT_MAX,
			"exec retry count is bounded");
		check(retry_deadline_valid(&observed),
			"exec retry gives up when its deadline expires");
		if(!released){complete(&race.rename_release);released=true;}
		if(task_join(rename_task,&code)==0&&code==0)rename_joined=true;
		if(task_join(exec_task,&code)==0&&code==0)exec_joined=true;
		rename_task=NULL,exec_task=NULL;
		check(rename_joined&&race.rename_result==0,
			"the blocked exec rename commits after release");
		check(exec_joined,"the blocked exec task joins");
	}
done:
	file_open_set_retry_test_hook(NULL,NULL);
	filesystem_set_mount_restart_expired_test_hook(NULL,NULL);
	filesystem_set_mount_move_commit_test_hook(NULL,NULL);
	if(!released){complete(&race.rename_release);released=true;}
	complete(&race.retry_resume);
	if(rename_task)task_join(rename_task,NULL);
	if(exec_task)task_join(exec_task,NULL);
	if(fixture)file_unref(fixture);
	exec_retry_drop_mount(mountpoint,mount_path);
	if(mountpoint)file_unref(mountpoint);
	if(child)file_unref(child);
	if(parent)file_unref(parent);
	if(base)file_unref(base);
}

static void test_exec_retry(file*d){
	exec_retry_case(d,"exec-retry-main",false,false);
	exec_retry_case(d,"exec-retry-interp",true,false);
	exec_retry_case(d,"exec-retry-block",false,true);
	exec_retry_case(d,"exec-retry-interp-block",true,true);
}

typedef struct unix_restart_race{
	completion rename_entered;
	completion rename_release;
	completion retry_seen;
	completion done;
	file*parent;
	file*folder;
	const char*name;
	mm_struct*mm;
	fd_table*files;
	uintn_t address;
	int server_fd;
	int client_fd;
	int rename_result;
	int connect_result;
	unsigned retry_count;
}unix_restart_race;

static void unix_restart_pause(void*data){
	unix_restart_race*race=data;
	complete(&race->rename_entered);
	(void)wait_for_completion(&race->rename_release);
}

static int unix_restart_rename_worker(void*data){
	unix_restart_race*race=data;
	race->rename_result=file_rename(race->parent,race->folder,race->name);
	return 0;
}

static void unix_restart_observed(void*data){
	unix_restart_race*race=data;
	if(race->retry_count++==0)complete(&race->retry_seen);
}

static int unix_restart_connect_worker(void*data){
	unix_restart_race*race=data;
	task*current=task_current();
	if(!current||!race->mm||!race->files)return EINVAL;
	current->mm=mm_ref(race->mm);
	current->files=fdtable_ref(race->files);
	race->connect_result=syscall_dispatch(SYS_connect,race->client_fd,
		race->address,sizeof(struct sockaddr_un),0,0,0);
	current->mm=NULL;
	current->files=NULL;
	mm_unref(race->mm);
	fdtable_unref(race->files);
	complete(&race->done);
	return 0;
}

static void unix_restart_case(file*d,bool persistent){
	unix_restart_race race={0};
	static retry_deadline_observation observed;
	file*base=NULL,*parent=NULL,*child=NULL,*mountpoint=NULL;
	file*sock=NULL;
	task*current=NULL,*rename_task=NULL,*connect_task=NULL;
	mm_struct*old_mm=NULL,*mm=NULL;
	fd_table*old_files=NULL,*files=NULL;
	struct sockaddr_un address={.sun_family=AF_UNIX};
	char old_path[FILE_PATH_MAX],mount_path[FILE_PATH_MAX];
	const char*tag=persistent?"unix-retry-block":"unix-retry-ok";
	bool entered=false,released=false,rename_joined=false,connect_joined=false;
	bool retried=false,finished=false;
	int code;
	observed=(retry_deadline_observation){0};
	race.server_fd=race.client_fd=-1;
	completion_init(&race.rename_entered,"unix-rename-entered");
	completion_init(&race.rename_release,"unix-rename-release");
	completion_init(&race.retry_seen,"unix-retry-seen");
	completion_init(&race.done,"unix-connect-done");
	snprintf(old_path,sizeof(old_path),"/usr/lib/%s/a/b/mnt/sock",tag);
	snprintf(mount_path,sizeof(mount_path),"/usr/lib/%s/x/b/mnt",tag);
	if(!exec_retry_dirs(d,tag,&base,&parent,&child,&mountpoint)){
		check(false,"set up the Unix socket mount fixture");
		goto done;
	}
	if(filesystem_mount(mountpoint,"tmpfs",tag,NULL,NULL)!=0){
		check(false,"mount the Unix socket fixture");
		goto done;
	}
	current=task_current();
	if(!current||!(mm=mm_new())||!(files=fdtable_new())){
		check(false,"allocate Unix socket syscall state");
		goto done;
	}
	old_mm=current->mm,old_files=current->files;
	current->mm=mm,current->files=files;
	if(mm_map_area(mm,0x3d000000,PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0)!=0||
		strlcpy(address.sun_path,old_path,sizeof(address.sun_path))>=
			sizeof(address.sun_path)||
		mm_write_user(mm,0x3d000000,&address,sizeof(address))!=0||
		socket_create_file(AF_UNIX,SOCK_STREAM,0,&sock)!=0){
		check(false,"prepare the Unix socket syscall fixture");
		goto done;
	}
	race.server_fd=fd_install(sock,0,0);
	sock=NULL;
	if(race.server_fd<0||
		syscall_dispatch(SYS_bind,(uintn_t)race.server_fd,0x3d000000,
			sizeof(address),0,0,0)!=0||
		syscall_dispatch(SYS_listen,(uintn_t)race.server_fd,1,0,0,0,0)!=0){
		check(false,"bind and listen on the Unix socket fixture");
		goto done;
	}
	if(socket_create_file(AF_UNIX,SOCK_STREAM,0,&sock)!=0){
		check(false,"create the Unix connect socket");
		goto done;
	}
	race.client_fd=fd_install(sock,0,0);
	sock=NULL;
	if(race.client_fd<0){
		check(false,"install the Unix connect socket");
		goto done;
	}
	strlcpy(address.sun_path,mount_path,sizeof(address.sun_path));
	/* bind/connect use a pathname under the mount that will move. */
	snprintf(address.sun_path,sizeof(address.sun_path),"%s/sock",mount_path);
	if(mm_write_user(mm,0x3d000000,&address,sizeof(address))!=0){
		check(false,"prepare the moved Unix pathname");
		goto done;
	}
	race.parent=parent,race.folder=base,race.name="x";
	race.mm=mm,race.files=files,race.address=0x3d000000;
	filesystem_set_mount_move_commit_test_hook(unix_restart_pause,&race);
	rename_task=task_create_kernel_ex("unix-rename",unix_restart_rename_worker,
		&race,TASK_PRIORITY_DEFAULT,false);
	if(!rename_task||task_start(rename_task)!=0){
		if(rename_task)task_free(rename_task),rename_task=NULL;
		check(false,"start the Unix socket rename");
		goto done;
	}
	entered=wait_for_completion_timeout(&race.rename_entered,1000)==0;
	if(!entered){
		check(false,"pause the Unix socket rename");
		goto done;
	}
	filesystem_set_mount_restart_test_hook(unix_restart_observed,&race);
	if(persistent)filesystem_set_mount_restart_expired_test_hook(retry_deadline_expired,&observed);
	connect_task=task_create_kernel_ex("unix-connect",
		unix_restart_connect_worker,&race,TASK_PRIORITY_DEFAULT,false);
	observed.worker=connect_task;
	if(!connect_task||task_start(connect_task)!=0){
		if(connect_task)task_free(connect_task),connect_task=NULL;
		check(false,"start the Unix socket connect");
		goto done;
	}
	if(!persistent){
		retried=wait_for_completion_timeout(&race.retry_seen,2000)==0;
		if(!released){complete(&race.rename_release);released=true;}
		if(task_join(rename_task,&code)==0&&code==0)rename_joined=true;
		if(task_join(connect_task,&code)==0&&code==0)connect_joined=true;
		rename_task=NULL,connect_task=NULL;
		check(retried,"AF_UNIX connect restarts during an active move");
		check(rename_joined&&race.rename_result==0,
			"AF_UNIX rename commits after the connect starts");
		check(connect_joined&&race.connect_result==0,
			"AF_UNIX connect succeeds after the restart");
		check(race.retry_count>0,"AF_UNIX connect observes the restart");
	}else{
		finished=wait_for_completion_timeout(&race.done,5000)==0;
		check(finished,"a persistently blocked AF_UNIX connect finishes");
		check(race.connect_result==-EAGAIN,
			"a persistently blocked AF_UNIX connect returns EAGAIN");
		check(race.retry_count>0&&
			race.retry_count<=MOUNT_RESTART_TEST_COUNT_MAX,
			"AF_UNIX restart count is bounded");
		check(retry_deadline_valid(&observed),
			"AF_UNIX restart gives up when its deadline expires");
		if(!released){complete(&race.rename_release);released=true;}
		if(task_join(rename_task,&code)==0&&code==0)rename_joined=true;
		if(task_join(connect_task,&code)==0&&code==0)connect_joined=true;
		rename_task=NULL,connect_task=NULL;
		check(rename_joined&&race.rename_result==0,
			"the blocked AF_UNIX rename commits after release");
		check(connect_joined,"the blocked AF_UNIX connect joins");
	}
done:
	filesystem_set_mount_restart_test_hook(NULL,NULL);
	filesystem_set_mount_restart_expired_test_hook(NULL,NULL);
	filesystem_set_mount_move_commit_test_hook(NULL,NULL);
	if(!released){complete(&race.rename_release);released=true;}
	if(rename_task)task_join(rename_task,NULL);
	if(connect_task)task_join(connect_task,NULL);
	if(current&&files){
		if(race.client_fd>=0)fd_close(race.client_fd);
		if(race.server_fd>=0)fd_close(race.server_fd);
	}
	if(current&&current->mm==mm)current->mm=old_mm;
	if(current&&current->files==files)current->files=old_files;
	if(sock)file_unref(sock);
	if(files)fdtable_unref(files);
	if(mm)mm_unref(mm);
	exec_retry_drop_mount(mountpoint,mount_path);
	if(mountpoint)file_unref(mountpoint);
	if(child)file_unref(child);
	if(parent)file_unref(parent);
	if(base)file_unref(base);
}

static void test_unix_restart(file*d){
	unix_restart_case(d,false);
	unix_restart_case(d,true);
}

typedef struct syscall_path_race{
	completion rename_entered;
	completion rename_release;
	completion retry_seen;
	completion done;
	completion create_entered;
	completion create_release;
	file*parent;
	file*folder;
	const char*name;
	mm_struct*mm;
	fd_table*files;
	filesystem*fs;
	uintn_t path_address;
	uintn_t stat_address;
	int mode;
	int dir_fd;
	int rename_result;
	int result;
	unsigned retry_count;
	bool identity_ok;
}syscall_path_race;

static void syscall_path_pause(void*data){
	syscall_path_race*race=data;
	complete(&race->rename_entered);
	(void)wait_for_completion(&race->rename_release);
}

static int syscall_path_rename_worker(void*data){
	syscall_path_race*race=data;
	race->rename_result=file_rename(race->parent,race->folder,race->name);
	return 0;
}

static void syscall_path_observed(void*data){
	syscall_path_race*race=data;
	if(race->retry_count++==0)complete(&race->retry_seen);
}

static void syscall_path_create_hook(void*data){
	syscall_path_race*race=data;
	complete(&race->create_entered);
	(void)wait_for_completion(&race->create_release);
}

static int syscall_path_worker(void*data){
	syscall_path_race*race=data;
	task*current=task_current();
	file*opened=NULL;
	if(!current||!race->mm||!race->files)return EINVAL;
	current->mm=mm_ref(race->mm);
	current->files=fdtable_ref(race->files);
	if(race->mode==0)
		race->result=syscall_dispatch(SYS_openat,(uintn_t)AT_FDCWD,
			race->path_address,O_PATH|O_DIRECTORY,0,0,0);
	else if(race->mode==1)
		race->result=syscall_dispatch(SYS_newfstatat,(uintn_t)AT_FDCWD,
			race->path_address,race->stat_address,0,0,0);
	else race->result=syscall_dispatch(SYS_openat,(uintn_t)race->dir_fd,
		race->path_address,O_CREAT|O_EXCL|O_WRONLY,0644,0,0);
	if(race->result>=0&&race->mode!=1){
		opened=fd_get((int)race->result);
		race->identity_ok=opened&&opened->fs==race->fs;
		if(opened)file_unref(opened);
		fd_close((int)race->result);
	}
	current->mm=NULL;
	current->files=NULL;
	mm_unref(race->mm);
	fdtable_unref(race->files);
	complete(&race->done);
	return 0;
}

static void syscall_path_case(file*d,const char*tag,int mode){
	syscall_path_race race={0};
	file*base=NULL,*parent=NULL,*child=NULL,*mountpoint=NULL;
	file*mounted=NULL;
	task*rename_task=NULL,*path_task=NULL;
	task*current=NULL;
	mm_struct*mm=NULL;
	fd_table*files=NULL;
	mm_struct*old_mm=NULL;
	fd_table*old_files=NULL;
	filesystem*fs=NULL;
	char path[FILE_PATH_MAX],mount_path[FILE_PATH_MAX];
	bool entered=false,released=false,rename_joined=false,path_joined=false,retried=false;
	int code;
	race.dir_fd=-1;
	snprintf(mount_path,sizeof(mount_path),"/usr/lib/%s/x/b/mnt",tag);
	snprintf(path,sizeof(path),"%s%s",mount_path,mode>=2?"/new":"");
	completion_init(&race.rename_entered,"path-rename-entered");
	completion_init(&race.rename_release,"path-rename-release");
	completion_init(&race.retry_seen,"path-retry-seen");
	completion_init(&race.done,"path-done");
	completion_init(&race.create_entered,"path-create-entered");
	completion_init(&race.create_release,"path-create-release");
	if(!exec_retry_dirs(d,tag,&base,&parent,&child,&mountpoint)){
		check(false,"set up the syscall path fixture");
		goto done;
	}
	if(filesystem_mount(mountpoint,"tmpfs",tag,NULL,&fs)!=0){
		check(false,"mount the syscall path fixture");
		goto done;
	}
	if(!(mm=mm_new())||!(files=fdtable_new())||
		mm_map_area(mm,0x3c000000,2*PAGE_SIZE,VM_READ|VM_WRITE,
			VM_PRIVATE|VM_ANON,NULL,0)!=0||
		mm_write_user(mm,0x3c000000,mode>=2?"new":path,
			strlen(mode>=2?"new":path)+1)!=0){
		check(false,"create syscall path user memory");
		goto done;
	}
	current=task_current();
	if(current){
		old_mm=current->mm,old_files=current->files;
		current->mm=mm,current->files=files;
	}
	if(mode>=2){
		file*dir=NULL;
		char old_path[FILE_PATH_MAX];
		snprintf(old_path,sizeof(old_path),"/usr/lib/%s/a/b/mnt",tag);
		if(!current||file_open(NULL,&dir,old_path,FILE_PATH|FILE_DIR)!=0){
			check(false,"open the directory for relative openat");
			goto done;
		}
		race.dir_fd=fd_install(dir,0,0);
		if(race.dir_fd<0){
			file_unref(dir);
			check(false,"install the directory for relative openat");
			goto done;
		}
	}
	race.parent=parent,race.folder=base,race.name="x";
	race.mm=mm,race.files=files,race.fs=fs;
	race.path_address=0x3c000000,race.stat_address=0x3c000200,race.mode=mode;
	if(mode==3){
		file_create_set_test_hook(syscall_path_create_hook,&race);
		path_task=task_create_kernel_ex("path-create",syscall_path_worker,
			&race,TASK_PRIORITY_DEFAULT,false);
		if(!path_task||task_start(path_task)!=0){
			if(path_task)task_free(path_task),path_task=NULL;
			check(false,"start the create race operation");
			goto done;
		}
		if(wait_for_completion_timeout(&race.create_entered,1000)!=0){
			check(false,"pause the create race after the gate check");
			goto done;
		}
		filesystem_set_mount_move_commit_test_hook(syscall_path_pause,&race);
		rename_task=task_create_kernel_ex("path-create-rename",
			syscall_path_rename_worker,&race,TASK_PRIORITY_DEFAULT,false);
		if(!rename_task||task_start(rename_task)!=0){
			if(rename_task)task_free(rename_task),rename_task=NULL;
			check(false,"start the create race rename");
			goto done;
		}
		if(wait_for_completion_timeout(&race.rename_entered,1000)!=0){
			check(false,"pause the create race rename");
			goto done;
		}
		complete(&race.create_release);
		if(task_join(path_task,&code)==0&&code==0)path_joined=true;
		path_task=NULL;
		if(!released){complete(&race.rename_release);released=true;}
		if(task_join(rename_task,&code)==0&&code==0)rename_joined=true;
		rename_task=NULL;
		check(rename_joined&&race.rename_result==0,
			"create race rename commits after the create");
		check(path_joined&&race.result>=0,
			"O_CREAT passes a rename that starts after its gate check");
		check(race.identity_ok,"created file is on the moved mount");
		check(race.retry_count==0,"created file does not request a restart");
		if(file_open(NULL,&mounted,path,FILE_PATH|FILE_NOFOLLOW)==0){
			check(true,"created race file is visible");
			file_unref(mounted),mounted=NULL;
		}else check(false,"created race file is visible");
		goto done;
	}
	filesystem_set_mount_move_commit_test_hook(syscall_path_pause,&race);
	rename_task=task_create_kernel_ex("path-rename",syscall_path_rename_worker,
		&race,TASK_PRIORITY_DEFAULT,false);
	if(!rename_task||task_start(rename_task)!=0){
		if(rename_task)task_free(rename_task),rename_task=NULL;
		check(false,"start the syscall path rename");
		goto done;
	}
	entered=wait_for_completion_timeout(&race.rename_entered,1000)==0;
	if(!entered){
		check(false,"pause the syscall path rename");
		goto done;
	}
	filesystem_set_mount_restart_test_hook(syscall_path_observed,&race);
	path_task=task_create_kernel_ex("path-syscall",syscall_path_worker,&race,
		TASK_PRIORITY_DEFAULT,false);
	if(!path_task||task_start(path_task)!=0){
		if(path_task)task_free(path_task),path_task=NULL;
		check(false,"start the syscall path operation");
		goto done;
	}
	retried=wait_for_completion_timeout(&race.retry_seen,2000)==0;
	if(!released){complete(&race.rename_release);released=true;}
	if(task_join(rename_task,&code)==0&&code==0)rename_joined=true;
	if(task_join(path_task,&code)==0&&code==0)path_joined=true;
	rename_task=NULL,path_task=NULL;
	check(retried,"pathname syscall restarts during an active move");
	check(rename_joined&&race.rename_result==0,
		"pathname rename commits after the syscall starts");
	check(path_joined&&race.result>=0,
		"pathname syscall succeeds after the restart");
	if(mode!=1)check(race.identity_ok,
		"pathname syscall opens the moved mount");
	if(mode==2){
		if(file_open(NULL,&mounted,path,FILE_PATH|FILE_NOFOLLOW)==0){
			check(true,"created pathname is visible after the restart");
			file_unref(mounted),mounted=NULL;
		}else check(false,"created pathname is visible after the restart");
	}
	check(race.retry_count>0,"pathname syscall restart is observed");
done:
	filesystem_set_mount_restart_test_hook(NULL,NULL);
	filesystem_set_mount_move_commit_test_hook(NULL,NULL);
	file_create_set_test_hook(NULL,NULL);
	if(!released){complete(&race.rename_release);released=true;}
	if(rename_task)task_join(rename_task,NULL);
	if(path_task)task_join(path_task,NULL);
	if(current&&current->files==files&&race.dir_fd>=0)fd_close(race.dir_fd);
	if(mounted)file_unref(mounted);
	exec_retry_drop_mount(mountpoint,mount_path);
	if(mountpoint)file_unref(mountpoint);
	if(child)file_unref(child);
	if(parent)file_unref(parent);
	if(base)file_unref(base);
	if(current&&current->mm==mm)current->mm=old_mm;
	if(current&&current->files==files)current->files=old_files;
	if(files)fdtable_unref(files);
	if(mm)mm_unref(mm);
}

static void test_syscall_path_restart(file*d){
	syscall_path_case(d,"syscall-open-retry",0);
	syscall_path_case(d,"syscall-stat-retry",1);
	syscall_path_case(d,"syscall-create-retry",2);
	syscall_path_case(d,"syscall-create-race",3);
}

static void test_deep_create(file*d){
	file*dirs[5]={0};
	file*parent=d,*created=NULL;
	task*current=task_current();
	mm_struct*old_mm=NULL,*mm=NULL;
	fd_table*old_files=NULL,*files=NULL;
	char name[FILE_NAME_MAX];
	int dir_fd=-1,result=-1;
	bool ok=false;
	if(!current||!(mm=mm_new())||!(files=fdtable_new()))return;
	old_mm=current->mm,old_files=current->files;
	current->mm=mm,current->files=files;
	if(mm_map_area(mm,0x3e000000,PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0)!=0||
		mm_write_user(mm,0x3e000000,"x",2)!=0)goto done;
	for(size_t i=0;i<ARRAY_SIZE(dirs);i++){
		memset(name,'d',220);
		name[220]=(char)('0'+i);
		name[221]=0;
		if(file_create(parent,&dirs[i],name,FILE_DIR|FILE_READ,0755)!=0)
			goto done;
		parent=dirs[i];
	}
	dir_fd=fd_install(file_ref(parent),0,0);
	if(dir_fd<0)goto done;
	result=syscall_dispatch(SYS_openat,(uintn_t)dir_fd,0x3e000000,
		O_CREAT|O_EXCL|O_WRONLY,0644,0,0);
	if(result<0)goto done;
	ok=file_open(parent,&created,"x",FILE_PATH|FILE_NOFOLLOW)==0;
done:
	if(created)file_unref(created);
	if(current&&current->files==files&&dir_fd>=0)fd_close(dir_fd);
	if(current&&current->mm==mm)current->mm=old_mm;
	if(current&&current->files==files)current->files=old_files;
	for(size_t i=0;i<ARRAY_SIZE(dirs);i++)if(dirs[i])file_unref(dirs[i]);
	if(files)fdtable_unref(files);
	if(mm)mm_unref(mm);
	check(ok,"openat O_CREAT succeeds in a path longer than FILE_PATH_MAX");
}

typedef struct sendmmsg_restart_race{
	completion rename_entered;
	completion rename_release;
	completion retry_seen;
	completion done;
	file*parent;
	file*folder;
	const char*name;
	mm_struct*mm;
	fd_table*files;
	int client_fd;
	int server_fd;
	int outside_fd;
	unsigned count;
	int rename_result;
	int result;
	unsigned retry_count;
	bool first_outside;
}sendmmsg_restart_race;

static void sendmmsg_restart_pause(void*data){
	sendmmsg_restart_race*race=data;
	complete(&race->rename_entered);
	(void)wait_for_completion(&race->rename_release);
}

static int sendmmsg_restart_rename_worker(void*data){
	sendmmsg_restart_race*race=data;
	race->rename_result=file_rename(race->parent,race->folder,race->name);
	return 0;
}

static void sendmmsg_restart_observed(void*data){
	sendmmsg_restart_race*race=data;
	if(race->retry_count++==0)complete(&race->retry_seen);
}

static int sendmmsg_restart_worker(void*data){
	sendmmsg_restart_race*race=data;
	task*current=task_current();
	if(!current||!race->mm||!race->files)return EINVAL;
	current->mm=mm_ref(race->mm);
	current->files=fdtable_ref(race->files);
	race->result=syscall_dispatch(SYS_sendmmsg,(uintn_t)race->client_fd,
		0x3b000000,race->count,0,0,0);
	current->mm=NULL;
	current->files=NULL;
	mm_unref(race->mm);
	fdtable_unref(race->files);
	complete(&race->done);
	return 0;
}

static bool sendmmsg_layout(mm_struct*mm,const char*first,const char*second,
	const char*outside,const char*inside)
{
	enum{MMSG_COUNT=2,MMSG_IOV=0x100,MMSG_SUN=0x200,MMSG_DATA=0x400};
	struct mmsghdr messages[MMSG_COUNT]={0};
	struct iovec vectors[MMSG_COUNT]={0};
	struct sockaddr_un names[MMSG_COUNT]={0};
	char payload[32]={0};
	const char*paths[MMSG_COUNT]={first,second};
	const char*texts[MMSG_COUNT]={outside,inside};
	for(unsigned i=0;i<MMSG_COUNT;i++){
		if(!paths[i])continue;
		names[i].sun_family=AF_UNIX;
		if(strlcpy(names[i].sun_path,paths[i],sizeof(names[i].sun_path))>=
			sizeof(names[i].sun_path))return false;
		size_t length=strlen(texts[i])+1;
		memcpy(payload+i*8,texts[i],MIN(length,sizeof(payload)-i*8));
		vectors[i].iov_base=(void*)(uintptr_t)(0x3b000000+MMSG_DATA+i*8);
		vectors[i].iov_len=length;
		messages[i].msg_hdr.msg_name=(void*)(uintptr_t)(0x3b000000+MMSG_SUN+i*sizeof(names[i]));
		messages[i].msg_hdr.msg_namelen=sizeof(names[i]);
		messages[i].msg_hdr.msg_iov=(void*)(uintptr_t)(0x3b000000+MMSG_IOV+i*sizeof(vectors[i]));
		messages[i].msg_hdr.msg_iovlen=1;
	}
	return mm_write_user(mm,0x3b000000,messages,sizeof(messages))==0&&
		mm_write_user(mm,0x3b000000+MMSG_IOV,vectors,sizeof(vectors))==0&&
		mm_write_user(mm,0x3b000000+MMSG_SUN,names,sizeof(names))==0&&
		mm_write_user(mm,0x3b000000+MMSG_DATA,payload,sizeof(payload))==0;
}

static bool sendmmsg_bind(mm_struct*mm,const char*path,
	int*server_fd)
{
	file*sock=NULL;
	struct sockaddr_un name={.sun_family=AF_UNIX};
	if(socket_create_file(AF_UNIX,SOCK_DGRAM,0,&sock)!=0)return false;
	int fd=fd_install(sock,0,0);
	if(fd<0){file_unref(sock);return false;}
	if(strlcpy(name.sun_path,path,sizeof(name.sun_path))>=sizeof(name.sun_path)||
		mm_write_user(mm,0x3a000000,&name,sizeof(name))!=0){
		fd_close(fd);
		return false;
	}
	if(syscall_dispatch(SYS_bind,(uintn_t)fd,0x3a000000,sizeof(name),0,0,0)!=0){
		fd_close(fd);
		return false;
	}
	*server_fd=fd;
	return true;
}

static void sendmmsg_restart_case(file*d,const char*tag,bool first_outside,
	bool persistent)
{
	sendmmsg_restart_race race={0};
	static retry_deadline_observation observed;
	file*base=NULL,*parent=NULL,*child=NULL,*mountpoint=NULL;
	task*current=NULL,*rename_task=NULL,*send_task=NULL;
	mm_struct*old_mm=NULL,*mm=NULL;
	fd_table*old_files=NULL,*files=NULL;
	char old_path[FILE_PATH_MAX],new_path[FILE_PATH_MAX],outside_path[FILE_PATH_MAX];
	bool entered=false,released=false,rename_joined=false,send_joined=false;
	bool retried=false,finished=false;
	int code;
	observed=(retry_deadline_observation){0};
	race.client_fd=race.server_fd=race.outside_fd=-1;
	completion_init(&race.rename_entered,"mmsg-rename-entered");
	completion_init(&race.rename_release,"mmsg-rename-release");
	completion_init(&race.retry_seen,"mmsg-retry-seen");
	completion_init(&race.done,"mmsg-done");
	snprintf(old_path,sizeof(old_path),"/usr/lib/%s/a/b/mnt/sock",tag);
	snprintf(new_path,sizeof(new_path),"/usr/lib/%s/x/b/mnt/sock",tag);
	snprintf(outside_path,sizeof(outside_path),"/usr/lib/%s-outside",tag);
	if(!exec_retry_dirs(d,tag,&base,&parent,&child,&mountpoint)){
		check(false,"set up the sendmmsg mount fixture");
		goto done;
	}
	if(filesystem_mount(mountpoint,"tmpfs",tag,NULL,NULL)!=0){
		check(false,"mount the sendmmsg fixture");
		goto done;
	}
	current=task_current();
	if(!current||!(mm=mm_new())||!(files=fdtable_new())){
		check(false,"allocate sendmmsg syscall state");
		goto done;
	}
	old_mm=current->mm,old_files=current->files;
	current->mm=mm,current->files=files;
	if(mm_map_area(mm,0x3a000000,2*PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0)!=0||
		mm_map_area(mm,0x3b000000,2*PAGE_SIZE,VM_READ|VM_WRITE,
			VM_PRIVATE|VM_ANON,NULL,0)!=0){
		check(false,"map sendmmsg user memory");
		goto done;
	}
	if(!sendmmsg_bind(mm,old_path,&race.server_fd)||
		(first_outside&&!sendmmsg_bind(mm,outside_path,&race.outside_fd))){
		check(false,"bind the sendmmsg servers");
		goto done;
	}
	{
		file*client=NULL;
		if(socket_create_file(AF_UNIX,SOCK_DGRAM,0,&client)!=0){
			check(false,"create the sendmmsg client");
			goto done;
		}
		race.client_fd=fd_install(client,0,0);
		if(race.client_fd<0){
			file_unref(client);
			check(false,"install the sendmmsg client");
			goto done;
		}
	}
	race.count=first_outside?2:1;
	race.first_outside=first_outside;
	if(!sendmmsg_layout(mm,first_outside?outside_path:new_path,
		first_outside?new_path:NULL,"hello","world")){
		check(false,"prepare the sendmmsg vector");
		goto done;
	}
	race.parent=parent,race.folder=base,race.name="x",race.mm=mm,race.files=files;
	filesystem_set_mount_move_commit_test_hook(sendmmsg_restart_pause,&race);
	rename_task=task_create_kernel_ex("mmsg-rename",sendmmsg_restart_rename_worker,
		&race,TASK_PRIORITY_DEFAULT,false);
	if(!rename_task||task_start(rename_task)!=0){
		if(rename_task)task_free(rename_task),rename_task=NULL;
		check(false,"start the sendmmsg rename");
		goto done;
	}
	entered=wait_for_completion_timeout(&race.rename_entered,1000)==0;
	if(!entered){
		check(false,"pause the sendmmsg rename");
		goto done;
	}
	filesystem_set_mount_restart_test_hook(sendmmsg_restart_observed,&race);
	if(persistent)filesystem_set_mount_restart_expired_test_hook(retry_deadline_expired,&observed);
	send_task=task_create_kernel_ex("mmsg-send",sendmmsg_restart_worker,&race,
		TASK_PRIORITY_DEFAULT,false);
	observed.worker=send_task;
	if(!send_task||task_start(send_task)!=0){
		if(send_task)task_free(send_task),send_task=NULL;
		check(false,"start the sendmmsg call");
		goto done;
	}
	if(!persistent){
		retried=wait_for_completion_timeout(&race.retry_seen,2000)==0;
		if(!released){complete(&race.rename_release);released=true;}
		if(task_join(rename_task,&code)==0&&code==0)rename_joined=true;
		if(task_join(send_task,&code)==0&&code==0)send_joined=true;
		rename_task=NULL,send_task=NULL;
		check(retried,"sendmmsg restarts before its first message");
		check(rename_joined&&race.rename_result==0,
			"sendmmsg rename commits after the call starts");
		check(send_joined&&race.result==1,
			first_outside?"sendmmsg stops at the first sent message":
			"sendmmsg succeeds after the restart");
		if(first_outside)check(race.retry_count==1,
			"sendmmsg does not duplicate a sent message");
		else check(race.retry_count>0,"sendmmsg retry is observed");
	}else{
		finished=wait_for_completion_timeout(&race.done,5000)==0;
		check(finished,
			"a persistently blocked sendmmsg finishes");
		check(race.result==-EAGAIN,
			"a persistently blocked sendmmsg returns EAGAIN");
		check(race.retry_count>0&&
			race.retry_count<=MOUNT_RESTART_TEST_COUNT_MAX,
			"sendmmsg restart count is bounded");
		check(retry_deadline_valid(&observed),
			"sendmmsg restart gives up when its deadline expires");
		if(!released){complete(&race.rename_release);released=true;}
		if(task_join(rename_task,&code)==0&&code==0)rename_joined=true;
		if(task_join(send_task,&code)==0&&code==0)send_joined=true;
		rename_task=NULL,send_task=NULL;
		check(rename_joined&&race.rename_result==0,
			"the blocked sendmmsg rename commits after release");
		check(send_joined,"the blocked sendmmsg call joins");
	}
done:
	filesystem_set_mount_restart_test_hook(NULL,NULL);
	filesystem_set_mount_restart_expired_test_hook(NULL,NULL);
	filesystem_set_mount_move_commit_test_hook(NULL,NULL);
	if(!released){complete(&race.rename_release);released=true;}
	if(rename_task)task_join(rename_task,NULL);
	if(send_task)task_join(send_task,NULL);
	if(current&&current->files==files){
		if(race.client_fd>=0)fd_close(race.client_fd);
		if(race.server_fd>=0)fd_close(race.server_fd);
		if(race.outside_fd>=0)fd_close(race.outside_fd);
	}
	if(current&&current->mm==mm)current->mm=old_mm;
	if(current&&current->files==files)current->files=old_files;
	if(files)fdtable_unref(files);
	if(mm)mm_unref(mm);
	exec_retry_drop_mount(mountpoint,new_path);
	if(mountpoint)file_unref(mountpoint);
	if(child)file_unref(child);
	if(parent)file_unref(parent);
	if(base)file_unref(base);
}

static void test_sendmmsg_restart(file*d){
	sendmmsg_restart_case(d,"mmsg-retry",false,false);
	sendmmsg_restart_case(d,"mmsg-partial",true,false);
	sendmmsg_restart_case(d,"mmsg-block",false,true);
}

#ifdef CONFIG_MODULE_SELFTEST
typedef struct module_restart_race{
	completion rename_entered;
	completion rename_release;
	completion retry_seen;
	completion done;
	file*staging;
	file*library;
	const char*name;
	const char*alias;
	int rename_result;
	int module_result;
	unsigned retry_count;
}module_restart_race;

static void module_restart_pause(void*data){
	module_restart_race*race=data;
	complete(&race->rename_entered);
	(void)wait_for_completion(&race->rename_release);
}

static int module_restart_rename_worker(void*data){
	module_restart_race*race=data;
	race->rename_result=file_rename(race->staging,race->library,race->name);
	return 0;
}

static void module_restart_observed(void*data){
	module_restart_race*race=data;
	if(race->retry_count++==0)complete(&race->retry_seen);
}

static int module_restart_read_worker(void*data){
	module_restart_race*race=data;
	race->module_result=module_request_alias_args(race->alias,NULL);
	complete(&race->done);
	return 0;
}

static bool module_restart_alias_file(file*staging,const char*alias){
	file*fo=NULL;
	size_t used=0;
	char text[FILE_NAME_MAX];
	int written=snprintf(text,sizeof(text),"%s module-base\n",alias);
	if(written<0||(size_t)written>=sizeof(text))return false;
	if(file_open_mode(staging,&fo,"modules.alias",
		FILE_CREATE|FILE_RW|FILE_EXCL,0644)!=0)return false;
	bool ok=file_write(fo,text,(size_t)written,&used)==0&&used==(size_t)written;
	file_unref(fo);
	return ok;
}

static void module_restart_case(file*library,bool persistent){
	module_restart_race race={0};
	static retry_deadline_observation observed;
	file*staging=NULL,*inside=NULL,*modules=NULL;
	task*rename_task=NULL,*read_task=NULL;
	char name[32],alias[64];
	bool entered=false,released=false,rename_joined=false,read_joined=false;
	bool retried=false,finished=false;
	int code;
	observed=(retry_deadline_observation){0};
	completion_init(&race.rename_entered,"module-rename-entered");
	completion_init(&race.rename_release,"module-rename-release");
	completion_init(&race.retry_seen,"module-retry-seen");
	completion_init(&race.done,"module-read-done");
	snprintf(name,sizeof(name),"module-staging-%s",persistent?"block":"retry");
	snprintf(alias,sizeof(alias),"unix-test-%s",persistent?"block":"retry");
	if(file_create(library,&staging,name,FILE_DIR|FILE_READ,0755)!=0||
		!module_restart_alias_file(staging,alias)){
		check(false,"create the module metadata fixture");
		goto done;
	}
	if(file_create(staging,&inside,"keep",FILE_DIR|FILE_READ,0755)!=0||
		filesystem_mount(inside,"tmpfs","module-keep",NULL,NULL)!=0){
		check(false,"mount a child below the module metadata directory");
		goto done;
	}
	race.staging=staging,race.library=library,race.name="modules",race.alias=alias;
	filesystem_set_mount_move_commit_test_hook(module_restart_pause,&race);
	rename_task=task_create_kernel_ex("module-rename",
		module_restart_rename_worker,&race,TASK_PRIORITY_DEFAULT,false);
	if(!rename_task||task_start(rename_task)!=0){
		if(rename_task)task_free(rename_task),rename_task=NULL;
		check(false,"start the module metadata rename");
		goto done;
	}
	entered=wait_for_completion_timeout(&race.rename_entered,1000)==0;
	if(!entered){
		check(false,"pause the module metadata rename");
		goto done;
	}
	file_open_set_retry_test_hook(module_restart_observed,&race);
	if(persistent)filesystem_set_mount_restart_expired_test_hook(retry_deadline_expired,&observed);
	read_task=task_create_kernel_ex("module-read",module_restart_read_worker,
		&race,TASK_PRIORITY_DEFAULT,false);
	observed.worker=read_task;
	if(!read_task||task_start(read_task)!=0){
		if(read_task)task_free(read_task),read_task=NULL;
		check(false,"start the module metadata read");
		goto done;
	}
	if(!persistent){
		retried=wait_for_completion_timeout(&race.retry_seen,1000)==0;
		if(!released){complete(&race.rename_release);released=true;}
		if(task_join(rename_task,&code)==0&&code==0)rename_joined=true;
		if(task_join(read_task,&code)==0&&code==0)read_joined=true;
		rename_task=NULL,read_task=NULL;
		check(retried,"module metadata read retries during an active move");
		check(rename_joined&&race.rename_result==0,
			"module metadata rename commits after the read starts");
		check(read_joined&&race.module_result==0,
			"module metadata read succeeds after the retry");
		check(race.retry_count>0,"module metadata retry is observed");
	}else{
		finished=wait_for_completion_timeout(&race.done,5000)==0;
		check(finished,"a persistently blocked module read finishes");
		check(race.module_result==EAGAIN,
			"a persistently blocked module read returns EAGAIN");
		check(race.retry_count>0&&
			race.retry_count<=MOUNT_RESTART_TEST_COUNT_MAX,
			"module retry count is bounded");
		check(retry_deadline_valid(&observed),
			"module retry gives up when its deadline expires");
		if(!released){complete(&race.rename_release);released=true;}
		if(task_join(rename_task,&code)==0&&code==0)rename_joined=true;
		if(task_join(read_task,&code)==0&&code==0)read_joined=true;
		rename_task=NULL,read_task=NULL;
		check(rename_joined&&race.rename_result==0,
			"the blocked module rename commits after release");
		check(read_joined,"the blocked module read joins");
	}
done:
	file_open_set_retry_test_hook(NULL,NULL);
	filesystem_set_mount_restart_expired_test_hook(NULL,NULL);
	filesystem_set_mount_move_commit_test_hook(NULL,NULL);
	if(!released){complete(&race.rename_release);released=true;}
	if(rename_task)task_join(rename_task,NULL);
	if(read_task)task_join(read_task,NULL);
	/* Put the directory back so the next case can use /lib/modules again. */
	if(inside)filesystem_umount(inside);
	if(file_open(library,&modules,"modules",FILE_PATH|FILE_DIR)==0){
		file_rename(modules,library,name);
		file_unref(modules);
	}
	if(inside)file_unref(inside);
	if(staging)file_unref(staging);
}

void test_module_restart(void){
	file*library=NULL,*old=NULL;
	bool loaded=false;
	bool removed_symlink=false;
	if(file_open(NULL,&library,"/lib",FILE_PATH|FILE_DIR)!=0){
		check(false,"open /lib for module metadata retry");
		return;
	}
	loaded=module_load_file("/lib/modules/module-base.ko",NULL)==0;
	check(loaded,"load the module dependency fixture");
	if(!loaded)goto done;
	if(file_open(library,&old,"modules",FILE_PATH|FILE_NOFOLLOW)==0){
		if(old->type==FILE_SYMLINK){
			check(file_remove(old)==0,
				"remove the module alias symlink for the retry test");
			removed_symlink=true;
		}else check(file_rename(old,library,"modules-module-retry-old")==0,
			"move the module directory aside for the retry test");
		file_unref(old);
	}
	module_restart_case(library,false);
	module_restart_case(library,true);
	if(removed_symlink)
		check(file_symlink(library,NULL,"modules","/kifs/lib/modules")==0,
			"restore the module alias symlink after the retry test");
	else if(file_open(library,&old,"modules-module-retry-old",FILE_PATH|FILE_DIR)==0){
		file_rename(old,library,"modules");
		file_unref(old);
	}
	module_unload("module-base");
done:
	if(library)file_unref(library);
}
#endif

static void test_rename_mounts(file*d){
	file*parent=NULL,*parent_view=NULL,*child=NULL,*child_view=NULL;
	file*child_mount=NULL,*decoy_parent=NULL,*decoy_child=NULL;
	file*decoy_mount=NULL,*mounted=NULL;
	filesystem*race_fs=NULL,*decoy_fs=NULL;
	if(file_create(d,&parent,"rename-a",FILE_DIR|FILE_READ,0755)!=0||
		file_create(parent,&child,"b",FILE_DIR|FILE_READ,0755)!=0||
		file_create(child,&child_mount,"mnt",FILE_DIR|FILE_READ,0755)!=0||
		filesystem_mount(child_mount,"tmpfs","race",NULL,&race_fs)!=0||
		file_open(NULL,&parent_view,"/usr/lib/rename-a",FILE_PATH|FILE_DIR)!=0){
		check(false,"set up the rename mount race");
		goto done;
	}
	check(file_rename(parent_view,d,"rename-x")==0,
		"rename a parent before its child handle is reused");
	check(mount_uses_fs("/usr/lib/rename-x/b/mnt",race_fs),
		"the mount follows the first parent rename");
	if(file_create(d,&decoy_parent,"rename-a",FILE_DIR|FILE_READ,0755)==0&&
		file_create(decoy_parent,&decoy_child,"b",FILE_DIR|FILE_READ,0755)==0&&
		file_create(decoy_child,&decoy_mount,"mnt",FILE_DIR|FILE_READ,0755)==0&&
		filesystem_mount(decoy_mount,"tmpfs","decoy",NULL,&decoy_fs)==0){
		check(file_rename(child,parent,"c")!=0,
			"a stale child handle cannot rename after its parent moved");
		check(mount_uses_fs("/usr/lib/rename-x/b/mnt",race_fs),
			"a stale rename leaves the moved mount in place");
		check(!mount_uses_fs("/usr/lib/rename-x/c/mnt",race_fs),
			"a stale rename does not detach the mount at its new path");
		check(mount_uses_fs("/usr/lib/rename-a/b/mnt",decoy_fs),
			"a stale rename does not move an unrelated mount");
		if(file_open(NULL,&mounted,"/usr/lib/rename-a/b/mnt",FILE_PATH)==0){
			check(filesystem_umount(mounted)==0,
				"unmount the unrelated stale-path mount");
			file_unref(mounted),mounted=NULL;
		}else if(file_open(NULL,&mounted,"/usr/lib/rename-a/c/mnt",
			FILE_PATH)==0){
			check(filesystem_umount(mounted)==0,
				"unmount the incorrectly moved stale-path mount");
			file_unref(mounted),mounted=NULL;
		}else check(false,"resolve the stale-path mount for cleanup");
	}else check(false,"create the stale-path mount decoy");
	if(file_open(NULL,&child_view,"/usr/lib/rename-x/b",FILE_PATH|FILE_DIR)==0){
		check(file_rename(child_view,parent_view,"c")==0,
			"rename the child through a fresh handle");
		check(mount_uses_fs("/usr/lib/rename-x/c/mnt",race_fs),
			"the mount follows the child rename");
		check(!mount_uses_fs("/usr/lib/rename-x/b/mnt",race_fs),
			"the old child path no longer owns the mount");
	}else check(false,"open the child after the parent rename");
	check(file_rename(parent_view,d,"rename-y")==0,
		"rename the parent after the child");
	check(mount_uses_fs("/usr/lib/rename-y/c/mnt",race_fs),
		"the mount follows the second parent rename");
	if(file_open(NULL,&mounted,"/usr/lib/rename-y/c/mnt",FILE_PATH)==0){
		check(filesystem_umount(mounted)==0,"unmount the renamed mount");
		file_unref(mounted),mounted=NULL;
	}else check(false,"resolve the renamed mount for cleanup");
done:
	if(parent_view)file_unref(parent_view);
	if(parent)file_unref(parent);
	if(child)file_unref(child);
	if(child_view)file_unref(child_view);
	if(child_mount)file_unref(child_mount);
	if(decoy_parent)file_unref(decoy_parent);
	if(decoy_child)file_unref(decoy_child);
	if(decoy_mount)file_unref(decoy_mount);
	if(mounted)file_unref(mounted);
}

void test_mount(void){
	file*d=NULL,*f=NULL,*again=NULL,*child=NULL,*move_parent=NULL;
	file*stale_target=NULL,*stale_rename=NULL;
	struct statfs st;
	filesystem*move_fs=NULL;
	filesystem_mount_record*mounts=NULL;
	nsproxy*base_ns=NULL,*other_proxy=NULL;
	mnt_namespace*other_mnt=NULL;
	size_t written=0,total=0,i;
	dev_t old_dev,mounted_dev=0;
	uint64_t old_ino;
	bool found=false,moved_mount=false,other_mounted=false;
	/*
	 * A mount is recorded against the resolved path, so mounting anywhere
	 * is now visible to path resolution. This used to be refused because
	 * a mount recorded on one file object could never be seen again.
	 */
	if(file_open(NULL,&d,"/usr/lib",FILE_READ)!=0){
		check(false,"open /lib for the mount test");
		return;
	}
	old_dev=d->fs->dev,old_ino=d->ino;
	check(filesystem_mount(d,"tmpfs","scratch",NULL,NULL)==0,"mount on a non root folder");
	check(
		file_statfs(d,&st)==0&&st.f_type==0x01021994&&st.f_bsize==PAGE_SIZE,
		"statfs reports the mounted tmpfs"
	);
	if(file_open(NULL,&f,"/usr/lib",FILE_PATH)==0&&file_open(NULL,&again,"/usr/lib",FILE_PATH)==0){
		mounted_dev=f->fs->dev;
		check(mounted_dev!=old_dev,"a mount gets a distinct st_dev identity");
		check(f->ino!=0&&f->ino==again->ino,"the mounted root inode is stable");
	}else check(false,"resolve the mounted root twice");
	if(f)file_unref(f),f=NULL;
	if(again)file_unref(again),again=NULL;
	check(
		filesystem_mount_snapshot(NULL,0,&written,&total)==0&&total>0,
		"query the mount snapshot size"
	);
	if(total&&total<=SIZE_MAX/sizeof(*mounts))
		mounts=zalloc(total*sizeof(*mounts));
	if(mounts&&filesystem_mount_snapshot(mounts,total,&written,&total)==0){
		for(i=0;i<written;i++)if(!strcmp(mounts[i].target,"/usr/lib")){
			found=mounts[i].mount_id>(UL(1)<<31)&&
				mounts[i].dev==mounted_dev&&
				!strcmp(mounts[i].source,"scratch")&&
				!strcmp(mounts[i].type,"tmpfs");
			break;
		}
	}
	check(found,"the mount snapshot describes source, target, type, id, and device");
	if(mounts)free(mounts);
	// a second mount on the same path has to be refused
	check(
		filesystem_mount(d,"tmpfs","again",NULL,NULL)!=0,
		"mounting over an existing mount is refused"
	);
	if(file_create(d,&child,"nested",FILE_DIR|FILE_READ,0755)==0){
		check(
			filesystem_mount(child,"tmpfs","nested",NULL,NULL)==0,
			"mount a child below an existing mount"
		);
		check(
			filesystem_umount(d)==EBUSY,
			"a mount with a live child cannot be unmounted"
		);
		check(filesystem_umount(child)==0,"unmount the child before its parent");
		file_unref(child),child=NULL;
	}else check(false,"create a nested mount point");
	if(file_create(d,&stale_target,"stale-parent",FILE_DIR|FILE_READ,0755)==0&&
		file_open(d,&stale_rename,"stale-parent",FILE_READ)==0){
		filesystem*stale_fs=NULL;
		check(file_rename(stale_rename,d,"stale-renamed")==0,
			"rename a directory with another open handle");
		check(filesystem_mount(stale_target,"tmpfs","stale",NULL,&stale_fs)!=0,
			"a mount opened before rename rejects the stale path");
		if(stale_fs)filesystem_umount(stale_target);
	}else check(false,"create a stale mount target");
	if(stale_rename)file_unref(stale_rename),stale_rename=NULL;
	if(stale_target)file_unref(stale_target),stale_target=NULL;
	if(file_create(d,&move_parent,"rename-parent",FILE_DIR|FILE_READ,0755)==0){
		base_ns=task_nsproxy_get(task_current());
		if(base_ns&&nsproxy_clone(base_ns,CLONE_NEWNS,&other_proxy)==0&&
			task_nsproxy_install(task_current(),other_proxy)==0){
			file*other_dir=NULL;
			other_proxy=NULL;
			other_mnt=mnt_ns_current();
			if(other_mnt&&file_open(NULL,&other_dir,
				"/usr/lib/rename-parent",FILE_READ)==0){
				other_mounted=filesystem_mount(
					other_dir,"tmpfs","other-ns",NULL,NULL)==0;
				file_unref(other_dir);
			}
			if(task_nsproxy_install(task_current(),base_ns)==0)base_ns=NULL;
		}
		check(other_mounted,"mount an independent namespace on the renamed directory");
	}
	if(move_parent&&
		file_create(move_parent,&child,"mountpoint",FILE_DIR|FILE_READ,0755)==0){
		if(filesystem_mount(child,"tmpfs","renamed",NULL,&move_fs)==0){
			int unmount_result;
			moved_mount=true;
			check(file_rename(move_parent,d,"renamed-parent")==0,
				"rename a directory containing a mount point");
			if(file_open(NULL,&f,"/usr/lib/renamed-parent/mountpoint",FILE_PATH)==0){
				check(f->fs==move_fs,"a mount follows its parent directory rename");
				unmount_result=filesystem_umount(f);
				check(unmount_result==0,"unmount through the renamed path");
				if(!unmount_result)moved_mount=false;
				file_unref(f),f=NULL;
			}else check(false,"resolve the mount point after its parent was renamed");
			if(other_mnt){
					check(mount_snapshot_has(other_mnt,
						"/usr/lib/renamed-parent","other-ns"),
						"a mount on the renamed directory follows it");
					check(!mount_snapshot_has(other_mnt,
						"/usr/lib/rename-parent","other-ns"),
						"the old path no longer owns the namespace mount");
			}else check(false,"keep the independent mount namespace alive");
		}else check(false,"mount below a renameable directory");
	}else check(false,"create a mount point below a renameable directory");
	if(moved_mount)check(filesystem_umount(child)==0,"unmount the moved child after the test");
	if(child)file_unref(child),child=NULL;
	if(move_parent)file_unref(move_parent),move_parent=NULL;
	if(other_mnt)ns_put(&other_mnt->ns);
	if(other_proxy)nsproxy_put(other_proxy);
	if(base_ns)nsproxy_put(base_ns);
	test_mount_scope(d);
	test_tombstone_readonly_bind(d);
	test_pivot_mount(d);
	test_symlink_rename(d);
	test_stale_rename(d);
	test_stale_file_bind_decoy(d);
	test_bind_rename(d);
	test_rename_mounts(d);
	test_rename_busy_targets(d);
	test_rename_into_subtree(d);
	test_stale_mount_rename(d);
	test_umount_rename(d);
	test_move_lookup_race(d);
	test_filesystem_move_review(d);
	test_mount_detach_review(d);
	test_exec_retry(d);
	test_unix_restart(d);
	test_syscall_path_restart(d);
	test_sendmmsg_restart(d);
	test_deep_create(d);
	if(file_create(d,&f,"busy",FILE_READ|FILE_WRITE,0644)==0){
		check(
			filesystem_umount(d)==EBUSY,
			"an open file keeps a normal unmount busy"
		);
		file_unref(f),f=NULL;
	}else check(false,"create a file for the busy unmount test");
	// and the mount must be visible to a completely fresh resolution
	check(
		file_open(NULL,&f,"/usr/lib/libc.so",FILE_READ)!=0,
		"the mount hides what was underneath"
	);
	if(f)file_unref(f),f=NULL;
	check(filesystem_umount(d)==0,"unmount it again");
	check(
		file_open(NULL,&f,"/usr/lib/libc.so",FILE_READ)==0,
		"the original filesystem is back"
	);
	if(f)file_unref(f);
	f=NULL;
	if(file_open(NULL,&f,"/usr/lib",FILE_PATH)==0){
		check(
			f->fs->dev==old_dev&&f->ino==old_ino,
			"unmount restores the underlying stable file identity"
		);
		file_unref(f);
	}else check(false,"resolve /lib after unmount for its identity");
	file_unref(d);
	// the root is already mounted, a second mount there has to fail too
	check(
		filesystem_mount(filesystem_get_root(),"kifs","x",NULL,NULL)!=0,
		"mounting over the root is refused"
	);
	check(
		filesystem_umount(filesystem_get_root())==EBUSY,
		"the global root mount cannot be unmounted"
	);
	check(fs_driver_lookup("nosuchfs")==NULL,"looking up an unknown driver fails");
	check(fs_driver_lookup("kifs")!=NULL,"looking up a known driver works");
	check(fs_driver_lookup("tmpfs")!=NULL,"tmpfs is registered");
}

void test_bind_isolation(void){
	file*mount=NULL,*mounted_root=NULL,*jail=NULL,*host=NULL,*data=NULL;
	file*source=NULL,*target=NULL,*opened=NULL,*alias_data=NULL,*saved_root=NULL;
	task*current=task_current();
	bool mounted=false,data_bound=false,file_bound=false,root_changed=false;
	char content[8]={0};
	size_t count=0;
	int r;
	if(file_open(NULL,&mount,"/usr/lib",FILE_READ)!=0){
		check(false,"bind: open a mount point");
		return;
	}
	if(filesystem_mount(mount,"tmpfs","bind",NULL,NULL)!=0){
		check(false,"bind: mount tmpfs");
		file_unref(mount);
		return;
	}
	mounted=true;
	if(file_open(NULL,&mounted_root,"/usr/lib",FILE_READ)!=0||
		file_open(NULL,&jail,"/usr/lib/jail",FILE_READ|FILE_CREATE|FILE_DIR)!=0||
		file_open(NULL,&host,"/usr/lib/host",FILE_READ|FILE_CREATE|FILE_DIR)!=0||
		file_open(NULL,&data,"/usr/lib/jail/data",FILE_READ|FILE_CREATE|FILE_DIR)!=0||
		file_open(NULL,&source,"/usr/lib/host/escape",FILE_RW|FILE_CREATE)!=0||
		file_open(NULL,&target,"/usr/lib/jail/file",FILE_RW|FILE_CREATE)!=0){
		check(false,"bind: create the source and target tree");
		goto done;
	}
	check(file_write(source,"outside",7,&count)==0&&count==7,
		"bind: populate a file outside the restricted root");
	r=filesystem_bind(host,data,false);
	data_bound=r==0;
	check(data_bound,"bind: mount a directory alias");
	if(data_bound){
		check(file_open(NULL,&alias_data,"/usr/lib/jail/data",FILE_READ)==0,
			"bind: resolve the mounted directory alias");
		check(alias_data&&file_remove(alias_data)==EBUSY,
			"a bind root cannot be removed through its alias");
		check(alias_data&&file_rename(alias_data,jail,"renamed")==EBUSY,
			"a bind root cannot be renamed into its source directory");
	}
	if(alias_data)file_unref(alias_data),alias_data=NULL;
	r=filesystem_bind(source,target,false);
	file_bound=r==0;
	check(file_bound,"bind: mount a non-directory alias");
	if(file_bound&&file_open(NULL,&opened,"/usr/lib/jail/file",FILE_READ)==0){
		count=0;
		check(file_read(opened,content,7,&count)==0&&count==7&&
			!memcmp(content,"outside",7),"a non-directory bind alias resolves to its source");
		file_unref(opened),opened=NULL;
	}else check(false,"a non-directory bind alias is visible at its target");
	r=file_rename(jail,mounted_root,"moved");
	check(r==0,"a directory with mounted descendants follows a path rebase");
	if(!r)check(file_rename(jail,mounted_root,"jail")==0,
		"restore a rebased directory and its bind descendants");
	saved_root=task_get_root(current);
	if(!saved_root||task_set_root(current,jail)!=0){
		check(false,"bind: enter the restricted path root");
		goto done;
	}
	root_changed=true;
	check(file_open(NULL,&opened,"/data/escape",FILE_READ)==0,
		"a file through the bind alias remains reachable inside the restricted root");
	if(opened)file_unref(opened),opened=NULL;
	check(file_open(NULL,&opened,"/data/../host/escape",FILE_READ)==ENOENT,
		"parent traversal through a bind alias stays within the restricted root");
	if(opened)file_unref(opened),opened=NULL;
done:
	if(root_changed)task_set_root(current,saved_root);
	if(saved_root)file_unref(saved_root);
	if(alias_data)file_unref(alias_data);
	if(file_bound)check(filesystem_umount(target)==0,"bind: unmount the file alias");
	if(data_bound)check(filesystem_umount(data)==0,"bind: unmount the directory alias");
	if(opened)file_unref(opened);
	if(target)file_unref(target);
	if(source)file_unref(source);
	if(data)file_unref(data);
	if(host)file_unref(host);
	if(jail)file_unref(jail);
	if(mounted_root)file_unref(mounted_root);
	if(mounted)check(filesystem_umount(mount)==0,"bind: unmount tmpfs");
	file_unref(mount);
}

void test_chroot_bind_alias_parent(void){
	file*mount=NULL,*root=NULL,*root_data=NULL,*host=NULL,*host_data=NULL;
	file*host_dir=NULL,*source=NULL,*escaped=NULL,*data=NULL,*opened=NULL,*saved_root=NULL;
	task*current=task_current();
	bool mounted=false,root_bound=false,data_bound=false,root_changed=false;
	char content[8]={0};
	size_t count=0;
	int r;
	if(file_open(NULL,&mount,"/usr/lib",FILE_READ)!=0){
		check(false,"chroot alias: open a mount point");
		return;
	}
	if(filesystem_mount(mount,"tmpfs","chroot-alias",NULL,NULL)!=0){
		check(false,"chroot alias: mount tmpfs");
		file_unref(mount);
		return;
	}
	mounted=true;
	if(file_open(NULL,&root,"/usr/lib/jail",FILE_READ|FILE_CREATE|FILE_DIR)!=0||
		file_open(NULL,&root_data,"/usr/lib/jail/data",FILE_READ|FILE_CREATE|FILE_DIR)!=0||
		file_open(NULL,&host,"/usr/lib/host",FILE_READ|FILE_CREATE|FILE_DIR)!=0||
		file_open(NULL,&host_data,"/usr/lib/host/data",FILE_READ|FILE_CREATE|FILE_DIR)!=0||
		file_open(NULL,&host_dir,"/usr/lib/host/host",FILE_READ|FILE_CREATE|FILE_DIR)!=0||
		file_open(NULL,&source,"/usr/lib/host/escape",FILE_RW|FILE_CREATE)!=0||
		file_open(NULL,&escaped,"/usr/lib/host/host/escape",FILE_RW|FILE_CREATE)!=0){
		check(false,"chroot alias: create source and mountpoint trees");
		goto done;
	}
	if(file_write(source,"inside",6,&count)!=0||count!=6){
		check(false,"chroot alias: write the in-root source");
		goto done;
	}
	count=0;
	if(file_write(escaped,"outside",7,&count)!=0||count!=7){
		check(false,"chroot alias: write the outside source");
		goto done;
	}
	r=filesystem_bind(host,root,false);
	root_bound=r==0;
	check(root_bound,"chroot alias: bind a parent path over the chroot path");
	if(!root_bound)goto done;
	if(file_open(NULL,&data,"/usr/lib/jail/data",FILE_READ)!=0){
		check(false,"chroot alias: open a target below the bound path");
		goto done;
	}
	r=filesystem_bind(host,data,false);
	data_bound=r==0;
	check(data_bound,"chroot alias: bind below the overmounted path");
	if(!data_bound)goto done;
	saved_root=task_get_root(current);
	if(!saved_root||task_set_root(current,root)!=0){
		check(false,"chroot alias: enter the original path root");
		goto done;
	}
	root_changed=true;
	check(file_open(NULL,&opened,"/data/escape",FILE_READ)==0,
		"chroot alias: the mounted file remains reachable inside the root");
	if(opened){
		count=0;
		check(file_read(opened,content,6,&count)==0&&count==6&&
			!memcmp(content,"inside",6),"chroot alias: read the mounted file");
		file_unref(opened),opened=NULL;
	}
	check(file_open(NULL,&opened,"/data/../host/escape",FILE_READ)==ENOENT,
		"a mounted alias cannot escape the chroot through its stored parent");
done:
	if(root_changed)task_set_root(current,saved_root);
	if(saved_root)file_unref(saved_root);
	if(data_bound)check(filesystem_umount(data)==0,"chroot alias: unmount the nested bind");
	if(root_bound)check(filesystem_umount(root)==0,"chroot alias: unmount the parent bind");
	if(opened)file_unref(opened);
	if(data)file_unref(data);
	if(escaped)file_unref(escaped);
	if(source)file_unref(source);
	if(host_dir)file_unref(host_dir);
	if(host_data)file_unref(host_data);
	if(host)file_unref(host);
	if(root_data)file_unref(root_data);
	if(root)file_unref(root);
	if(mounted)check(filesystem_umount(mount)==0,"chroot alias: unmount tmpfs");
	file_unref(mount);
}
