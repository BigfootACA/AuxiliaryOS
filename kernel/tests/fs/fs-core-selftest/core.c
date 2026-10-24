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

size_t passed=0,failed=0;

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

void test_path(void){
	file*fo=NULL;
	char buff[FILE_PATH_MAX];
	// the root is the one file whose path is just the separator
	check(file_get_path(filesystem_get_root(),buff,sizeof(buff))!=NULL,"path of root");
	check(strcmp(buff,"/")==0,"root path is /");
	if(file_open(NULL,&fo,"/usr/lib/libc.so",FILE_READ)==0){
		/*
		 * This used to come out as ///usr/lib/libc.so: a separator was
		 * appended for every level including the unnamed root.
		 */
		file_get_path(fo,buff,sizeof(buff));
		check(strcmp(buff,"/kifs/lib/libc.so")==0,"nested path follows the kifs alias without repeated separators");
		file_unref(fo);
	}else check(false,"open /usr/lib/libc.so for the path test");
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
	size_t i,found=0;
	char name[FILE_NAME_MAX];
	bool has_usr=false,has_lib=false;
	if(file_open(NULL,&fo,"/",FILE_READ)!=0){
		check(false,"open the root for reading");
		return;
	}
	for(i=0;i<16;i++){
		if((r=file_readdir(fo,i,name,sizeof(name)))!=0)break;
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
		for(i=0;i<16;i++){
			if(file_readdir(fo,i,name,sizeof(name))!=0)break;
			if(strcmp(name,"libc.so")==0)has_libc=true;
			if(strcmp(name,"ld.so")==0)has_ldso=true;
		}
		check(has_libc,"the subfolder holds libc.so");
		check(has_ldso,"the subfolder holds ld.so");
		file_unref(fo);
	}else check(false,"open /lib");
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

void test_mount(void){
	file*d=NULL,*f=NULL,*again=NULL,*child=NULL;
	struct statfs st;
	filesystem_mount_record*mounts=NULL;
	size_t written=0,total=0,i;
	dev_t old_dev,mounted_dev=0;
	uint64_t old_ino;
	bool found=false;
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
