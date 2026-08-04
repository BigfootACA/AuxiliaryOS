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

#include"fs.h"
#include<kernel/driver.h>
#include<kernel/driver/serial.h>
#include<kernel/fat.h>

static size_t passed=0,failed=0;

static void check(bool ok,const char*what){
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

static void test_path(void){
	file*fo=NULL;
	char buff[FILE_PATH_MAX];
	// the root is the one file whose path is just the separator
	check(file_get_path(filesystem_get_root(),buff,sizeof(buff))!=NULL,"path of root");
	check(strcmp(buff,"/")==0,"root path is /");
	if(file_open(NULL,&fo,"/lib/libc.so",FILE_READ)==0){
		/*
		 * This used to come out as ///lib/libc.so: a separator was
		 * appended for every level including the unnamed root.
		 */
		file_get_path(fo,buff,sizeof(buff));
		check(strcmp(buff,"/lib/libc.so")==0,"nested path has no repeated separators");
		file_unref(fo);
	}else check(false,"open /lib/libc.so for the path test");
}

static void test_resolve(void){
	check_open("/init",0,"open /init");
	check_open("init",0,"open a relative path against the root");
	check_open("//init",0,"collapse repeated separators");
	check_open("/./init",0,"resolve .");
	check_open("/lib/../init",0,"resolve ..");
	check_open("/../init",0,".. at the root stays at the root");
	check_open("/lib/./../lib/libc.so",0,"resolve a mixed path");
	check_open("/",0,"open the root itself");
	check_open("/lib",0,"open a folder");
	check_open("/nope",ENOENT,"missing entry gives ENOENT");
	check_open("/lib/nope",ENOENT,"missing entry in a folder gives ENOENT");
	// an empty path must not silently resolve to the base directory
	check_open("",ENOENT,"the empty path gives ENOENT");
	// a normal file is not a folder, so nothing resolves below it
	check_open("/init/nope",ENOTDIR,"descending into a file gives ENOTDIR");
}

static void test_flags(void){
	file*fo=NULL;
	mode_t mode=0;
	/*
	 * Whether /init is writable depends on which root is mounted: kifs
	 * exposes it read only, the unpacked initramfs stores it 0755. Ask the
	 * mode rather than assuming, and assert the behaviour that follows
	 * from it either way.
	 */
	if(file_open(NULL,&fo,"/init",FILE_READ)!=0){
		check(false,"open /init to read its mode");
		return;
	}
	mode=fo->mode;
	file_unref(fo),fo=NULL;
	if(mode&(S_IWUSR|S_IWGRP|S_IWOTH)){
		check(file_open(NULL,&fo,"/init",FILE_WRITE)==0,"a writable mode allows opening for write");
		if(fo)file_unref(fo),fo=NULL;
	}else{
		check(file_open(NULL,&fo,"/init",FILE_WRITE)!=0,"a read only mode refuses opening for write");
		if(fo)file_unref(fo),fo=NULL;
	}
	check(file_open(NULL,&fo,"/init",FILE_ROX)==0,"open /init read and execute");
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

static void test_ioctl_result(void){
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

static void test_read(void){
	int r;
	off_t pos=0;
	file*fo=NULL;
	size_t size=0,reads=0;
	unsigned char head[16],again[16];
	if((r=file_open(NULL,&fo,"/init",FILE_READ))!=0){
		check(false,"open /init for reading");
		return;
	}
	check(file_get_size(fo,&size)==0&&size>0,"file has a size");
	check(file_get_pos(fo,&pos)==0&&pos==0,"a fresh handle starts at zero");
	check(file_read(fo,head,sizeof(head),&reads)==0&&reads==sizeof(head),"read the first bytes");
	// every ELF starts with this, so the bytes really came from the object
	check(memcmp(head,"\177ELF",4)==0,"/init looks like an ELF image");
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

static void test_read_all(void){
	void*data=NULL;
	size_t len=0,size=0;
	file*fo=NULL;
	if(file_open(NULL,&fo,"/lib/libc.so",FILE_READ)!=0){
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

static void test_readdir(void){
	int r;
	file*fo=NULL;
	size_t i,found=0;
	char name[FILE_NAME_MAX];
	bool has_init=false,has_lib=false;
	if(file_open(NULL,&fo,"/",FILE_READ)!=0){
		check(false,"open the root for reading");
		return;
	}
	for(i=0;i<16;i++){
		if((r=file_readdir(fo,i,name,sizeof(name)))!=0)break;
		found++;
		log_debug("readdir / [%"FMT_S"] = %s",i,name);
		if(strcmp(name,"init")==0)has_init=true;
		if(strcmp(name,"lib")==0)has_lib=true;
	}
	/*
	 * The root is kifs when the kernel booted bare and the unpacked
	 * initramfs when it did not, so the entry count varies. Both always
	 * carry init and lib.
	 */
	check(found>=2,"the root has entries");
	check(has_init,"readdir lists init");
	check(has_lib,"readdir lists lib");
	// a folder never lists entries of its subfolders
	check(r==ENOENT,"readdir past the end gives ENOENT");
	file_unref(fo);
	// reading a folder as a file has to be refused
	if(file_open(NULL,&fo,"/lib",FILE_READ)==0){
		check(file_read(fo,name,sizeof(name),NULL)!=0,"reading a folder fails");
		check(file_readdir(fo,0,name,sizeof(name))==0,"readdir a subfolder");
		check(strcmp(name,"libc.so")==0,"the subfolder holds libc.so");
		file_unref(fo);
	}else check(false,"open /lib");
}

static void test_map(void){
	uintptr_t addr=0;
	size_t size=0;
	file*fo=NULL;
	if(file_open(NULL,&fo,"/init",FILE_ROX)!=0){
		check(false,"open /init for mapping");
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

static void test_shared_folder(void){
	off_t pos=0;
	file*a=NULL,*b=NULL;
	file*root=filesystem_get_root();
	/*
	 * "/" and anything ending in ".." resolve to a folder that already
	 * exists rather than to a new handle, so opening them must not reset
	 * the state every other holder is looking at.
	 */
	if(file_open(NULL,&a,"/",FILE_READ)!=0||file_open(NULL,&b,"/lib/..",FILE_READ)!=0){
		check(false,"open the root two ways");
		if(a)file_unref(a);
		if(b)file_unref(b);
		return;
	}
	check(a==b,"/ and /lib/.. give the same folder");
	check(a==root,"and that folder is the root itself");
	check(file_get_pos(a,&pos)==0&&pos==0,"opening a shared folder leaves it untouched");
	file_unref(a);
	file_unref(b);
	check(root->refcnt>0,"the root survives being closed");
}

static void test_refcount(void){
	file*a=NULL,*b=NULL;
	file*root=filesystem_get_root();
	int before=root->refcnt;
	/*
	 * Two opens of the same path give two independent handles, and both
	 * keep the root alive because every file references its parent.
	 */
	if(file_open(NULL,&a,"/init",FILE_READ)!=0||file_open(NULL,&b,"/init",FILE_READ)!=0){
		check(false,"open /init twice");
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

static void test_mount(void){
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
	if(file_open(NULL,&d,"/lib",FILE_READ)!=0){
		check(false,"open /lib for the mount test");
		return;
	}
	old_dev=d->fs->dev,old_ino=d->ino;
	check(filesystem_mount(d,"tmpfs","scratch",NULL,NULL)==0,"mount on a non root folder");
	check(
		file_statfs(d,&st)==0&&st.f_type==0x01021994&&st.f_bsize==PAGE_SIZE,
		"statfs reports the mounted tmpfs"
	);
	if(file_open(NULL,&f,"/lib",FILE_PATH)==0&&
	   file_open(NULL,&again,"/lib",FILE_PATH)==0){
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
		for(i=0;i<written;i++)if(!strcmp(mounts[i].target,"/lib")){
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
		file_open(NULL,&f,"/lib/libc.so",FILE_READ)!=0,
		"the mount hides what was underneath"
	);
	if(f)file_unref(f),f=NULL;
	check(filesystem_umount(d)==0,"unmount it again");
	check(
		file_open(NULL,&f,"/lib/libc.so",FILE_READ)==0,
		"the original filesystem is back"
	);
	if(f)file_unref(f);
	f=NULL;
	if(file_open(NULL,&f,"/lib",FILE_PATH)==0){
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

static void test_tmpfs(void){
	int r;
	file*root=NULL,*dir=NULL,*fo=NULL,*sub=NULL;
	size_t size=0,n=0;
	char buff[64],name[FILE_NAME_MAX];
	static const char text[]="tmpfs round trip";
	if(file_open(NULL,&root,"/",FILE_READ)!=0){
		check(false,"open the root to mount on");
		return;
	}
	/*
	 * kifs is read only, so there is nowhere to create a fresh directory
	 * to mount on. Mount the tmpfs over the existing /lib instead, which
	 * also proves that crossing into a mount hides what is underneath.
	 */
	if(file_open(NULL,&dir,"/lib",FILE_READ)!=0){
		check(false,"open /lib as a mount point");
		file_unref(root);
		return;
	}
	r=filesystem_mount(dir,"tmpfs","scratch",NULL,NULL);
	check(r==0,"mount a tmpfs on a folder that is not the root");
	if(r!=0){
		file_unref(dir);
		file_unref(root);
		return;
	}
	// create a file through a fresh path resolution
	r=file_open(NULL,&fo,"/lib/hello.txt",FILE_RW|FILE_CREATE);
	check(r==0,"create a file inside the mounted filesystem");
	if(r!=0)goto done;
	check(file_write(fo,text,sizeof(text),&n)==0&&n==sizeof(text),"write to it");
	check(file_get_size(fo,&size)==0&&size==sizeof(text),"the size grew to match");
	check(file_set_pos(fo,0)==0,"seek back");
	memzero(buff,sizeof(buff));
	check(file_read(fo,buff,sizeof(text),&n)==0&&n==sizeof(text),"read it back");
	check(strcmp(buff,text)==0,"the contents survived the round trip");
	// truncating has to shorten it and zero the tail on regrow
	check(file_truncate(fo,4)==0,"truncate it");
	check(file_get_size(fo,&size)==0&&size==4,"the size shrank");
	check(file_truncate(fo,16)==0,"grow it again");
	check(file_set_pos(fo,0)==0,"seek back after truncate");
	memzero(buff,sizeof(buff));
	check(file_read(fo,buff,16,&n)==0&&n==16,"read the regrown file");
	check(memcmp(buff,text,4)==0,"the surviving prefix is intact");
	for(n=4;n<16;n++)if(buff[n]!=0)break;
	check(n==16,"the regrown tail reads as zeroes");
	// a write past the end has to extend the file
	check(file_set_pos(fo,PAGE_SIZE+8)==0,"seek past the end");
	check(file_write(fo,"x",1,&n)==0&&n==1,"write past the end");
	check(file_get_size(fo,&size)==0&&size==PAGE_SIZE+9,"a sparse write extends the file");
	// and the hole in between must read as zeroes, not as stale memory
	check(file_pread(fo,100,buff,16)==0,"read from the hole");
	for(n=0;n<16;n++)if(buff[n]!=0)break;
	check(n==16,"a hole reads as zeroes");
	file_unref(fo),fo=NULL;
	// directories
	r=file_open(NULL,&sub,"/lib/sub",FILE_READ|FILE_CREATE|FILE_DIR);
	check(r==0,"create a directory");
	if(r==0){
		check(sub->type==FILE_FOLDER,"it really is a directory");
		file_unref(sub),sub=NULL;
	}
	r=file_open(NULL,&fo,"/lib/sub/nested.txt",FILE_RW|FILE_CREATE);
	check(r==0,"create a file inside it");
	if(r==0){
		check(file_write(fo,"n",1,&n)==0&&n==1,"write to the nested file");
		file_unref(fo),fo=NULL;
	}
	// readdir has to list what we made
	if(file_open(NULL,&sub,"/lib",FILE_READ)==0){
		bool has_file=false,has_dir=false;
		for(n=0;n<16;n++){
			if(file_readdir(sub,n,name,sizeof(name))!=0)break;
			if(strcmp(name,"hello.txt")==0)has_file=true;
			if(strcmp(name,"sub")==0)has_dir=true;
		}
		check(n==2,"readdir lists exactly the two entries");
		check(has_file&&has_dir,"readdir lists both by name");
		file_unref(sub),sub=NULL;
	}else check(false,"reopen the mount point");
	// a non empty directory must not be removable
	if(file_open(NULL,&sub,"/lib/sub",FILE_RW)==0){
		check(file_remove(sub)!=0,"a non empty directory is not removed");
		file_unref(sub),sub=NULL;
	}
	if(file_open(NULL,&fo,"/lib/sub/nested.txt",FILE_RW)==0){
		check(file_remove(fo)==0,"remove the nested file");
		file_unref(fo),fo=NULL;
	}
	if(file_open(NULL,&sub,"/lib/sub",FILE_RW)==0){
		check(file_remove(sub)==0,"the now empty directory is removed");
		file_unref(sub),sub=NULL;
	}
	check(file_open(NULL,&sub,"/lib/sub",FILE_READ)!=0,"the removed directory is gone");
	if(sub)file_unref(sub),sub=NULL;
	done:
	if(fo)file_unref(fo);
	// unmounting has to bring the original read only filesystem back
	check(filesystem_umount(dir)==0,"unmount the tmpfs");
	file_unref(dir);
	check(
		file_open(NULL,&fo,"/lib/libc.so",FILE_READ)==0,
		"the underlying filesystem reappears after unmount"
	);
	if(fo)file_unref(fo);
	check(
		file_open(NULL,&fo,"/lib/hello.txt",FILE_READ)!=0,
		"the tmpfs contents are gone after unmount"
	);
	if(fo)file_unref(fo);
	file_unref(root);
}

static void test_initramfs(void){
	file*fo=NULL;
	size_t n=0,size=0;
	char buff[64],motd[64];
	bool motd_valid;
	static const char passwd[]="root::0:0:root:/:/bin/sh\n";
	/*
	 * These files only exist when an initrd was unpacked, so a bare boot
	 * skips the whole group rather than reporting failures.
	 */
	if(file_open(NULL,&fo,"/etc/motd",FILE_READ)!=0){
		log_info("no initramfs on this boot, skipping");
		return;
	}
	motd_valid=file_get_size(fo,&size)==0&&size>0&&size<sizeof(motd);
	check(motd_valid,
		"the unpacked message has a valid size");
	memzero(motd,sizeof(motd));
	check(motd_valid&&file_read(fo,motd,size,&n)==0&&n==size,
		"read an unpacked file");
	if(!motd_valid)size=0;
	file_unref(fo),fo=NULL;
	// a nested path from the archive has to resolve
	check(file_open(NULL,&fo,"/etc/passwd",FILE_READ)==0,
		"a second file in the same directory");
	if(fo){
		memzero(buff,sizeof(buff));
		check(file_read(fo,buff,sizeof(passwd)-1,&n)==0&&
		   n==sizeof(passwd)-1&&memcmp(buff,passwd,sizeof(passwd)-1)==0,
			"stable file contents survived the archive");
	}
	if(fo)file_unref(fo),fo=NULL;
	// a symbolic link in the archive must survive extraction as a link
	check(file_open(NULL,&fo,"/etc/motd.link",FILE_READ)==0,"follow an unpacked symbolic link");
	if(fo){
		memzero(buff,sizeof(buff));
		check(size>0&&file_read(fo,buff,size,&n)==0&&n==size&&
		   memcmp(buff,motd,size)==0,
			"the unpacked symbolic link reaches its target");
		file_unref(fo),fo=NULL;
	}
	check(file_open(NULL,&fo,"/etc/motd.link",FILE_PATH|FILE_NOFOLLOW)==0&&fo->type==FILE_SYMLINK,
		"the archive retained the symbolic link type");
	if(fo)file_unref(fo),fo=NULL;
	// the archived mount point is now covered by devtmpfs
	if(file_open(NULL,&fo,"/dev",FILE_READ)==0){
		check(fo->type==FILE_FOLDER,"the archived /dev mount point is a directory");
		check(fo->fs&&fo->fs->drv&&!strcmp(fo->fs->drv->name,"devtmpfs"),"devtmpfs covers the archived /dev");
		file_unref(fo),fo=NULL;
	}else check(false,"open the devtmpfs mount");
	// the unpacked root is writable, unlike the read only kifs image
	if(file_open(NULL,&fo,"/scratch.txt",FILE_RW|FILE_CREATE)==0){
		check(file_write(fo,"w",1,&n)==0&&n==1,"the unpacked root is writable");
		file_unref(fo),fo=NULL;
		if(file_open(NULL,&fo,"/scratch.txt",FILE_RW)==0){
			check(file_remove(fo)==0,"and the file can be removed again");
			file_unref(fo),fo=NULL;
		}
	}else check(false,"create a file in the unpacked root");
	// the binaries came across intact
	if(file_open(NULL,&fo,"/init",FILE_ROX)==0){
		memzero(buff,sizeof(buff));
		check(file_read(fo,buff,4,&n)==0&&n==4,"read the unpacked init");
		check(memcmp(buff,"\177ELF",4)==0,"the unpacked init is still an ELF");
		file_unref(fo),fo=NULL;
	}else check(false,"open the unpacked init");
}

typedef struct selftest_tty_class{
	const char*prefix;
	unsigned major;
	unsigned minor;
	unsigned index;
	unsigned count;
}selftest_tty_class;

static selftest_tty_class*find_tty_class(
	selftest_tty_class*classes,size_t count,const serial_tty*meta
){
	size_t i;
	for(i=0;i<count;i++)if(
		classes[i].major==meta->major&&
		classes[i].minor==meta->minor&&
		!strcmp(classes[i].prefix,meta->name_prefix)
	)return &classes[i];
	return NULL;
}

static void test_driver_ttys(file*dev){
	selftest_tty_class classes[16];
	size_t class_count=0;
	unsigned registered=0;
	list_ext*item;
	bool valid=true;
	memzero(classes,sizeof(classes));
	if((item=list_first_ext(drv_devices)))do{
		LIST_DATA_DECLARE(backend,item,device*);
		serial_driver*driver;
		const serial_tty*meta;
		selftest_tty_class*class;
		unsigned i;
		if(!backend||backend->status!=DEVICE_STARTED||!backend->driver)
			continue;
		if(backend->driver->type!=DRIVER_SERIAL)continue;
		driver=(serial_driver*)backend->driver;
		meta=&driver->tty;
		if(!meta->name_prefix||!meta->name_prefix[0]||!meta->count)continue;
		class=find_tty_class(classes,class_count,meta);
		if(!class){
			if(class_count>=ARRAYLEN(classes)){
				valid=false;
				continue;
			}
			class=&classes[class_count++];
			class->prefix=meta->name_prefix;
			class->major=meta->major;
			class->minor=meta->minor;
			class->index=meta->index;
		}
		for(i=0;i<meta->count;i++){
			char name[32];
			file*tty=NULL;
			snprintf(name,sizeof(name),"%s%u",class->prefix,class->index++);
			if(file_open(dev,&tty,name,FILE_PATH)!=0||!tty||
			   tty->type!=FILE_CHAR||
			   tty->rdev!=makedev(class->major,class->minor+class->count))
				valid=false;
			if(tty)file_unref(tty);
			class->count++;
			registered++;
		}
	}while((item=list_next_ext(item)));
	check(registered>0&&valid,"devtmpfs contains every driver-declared tty");
}

static void test_special_nodes(void){
	int r;
	file*dev=NULL,*fo=NULL,*node=NULL;
	size_t n=0,i;
	char buff[32];
	bool zero=true;
	if(file_open(NULL,&dev,"/dev",FILE_READ)!=0){
		check(false,"open devtmpfs");
		return;
	}
	check(dev->fs&&dev->fs->drv&&!strcmp(dev->fs->drv->name,"devtmpfs"),"/dev is backed by devtmpfs");
	if(file_open(dev,&fo,"null",FILE_RW)==0){
		check(fo->type==FILE_CHAR&&fo->rdev==makedev(1,3),"/dev/null is character device 1:3");
		check(file_write(fo,"discard",7,&n)==0&&n==7,"/dev/null discards writes");
		check(file_read(fo,buff,sizeof(buff),&n)==0&&n==0,"/dev/null reads as EOF");
		file_unref(fo),fo=NULL;
	}else check(false,"open /dev/null");
	if(file_open(dev,&fo,"zero",FILE_READ)==0){
		memset(buff,0x5a,sizeof(buff));
		r=file_read(fo,buff,sizeof(buff),&n);
		for(i=0;i<sizeof(buff);i++)if(buff[i]!=0)zero=false;
		check(r==0&&n==sizeof(buff)&&zero,"/dev/zero supplies zero bytes");
		file_unref(fo),fo=NULL;
	}else check(false,"open /dev/zero");
	if(file_open(dev,&fo,"full",FILE_WRITE)==0){
		check(file_write(fo,"x",1,&n)==ENOSPC,"/dev/full rejects writes with ENOSPC");
		file_unref(fo),fo=NULL;
	}else check(false,"open /dev/full");
	check(file_open(dev,&fo,"console",FILE_PATH)==0&&fo->type==FILE_CHAR&&fo->rdev==makedev(5,1),
		"/dev/console is character device 5:1");
	if(fo)file_unref(fo),fo=NULL;
	test_driver_ttys(dev);

	check(file_symlink(dev,NULL,"selftest-zero","zero")==0,"create a relative symbolic link");
	check(file_open(dev,&fo,"selftest-zero",FILE_READ)==0&&fo->type==FILE_CHAR&&fo->rdev==makedev(1,5),
		"a relative symbolic link follows to its device");
	if(fo)file_unref(fo),fo=NULL;
	if(file_open(dev,&node,"selftest-zero",FILE_PATH|FILE_NOFOLLOW)==0){
		memzero(buff,sizeof(buff));
		check(node->type==FILE_SYMLINK,"O_NOFOLLOW exposes the symbolic link itself");
		check(file_readlink(node,buff,sizeof(buff),&n)==0&&n==4&&!memcmp(buff,"zero",4),"readlink returns its target");
		check(file_remove(node)==0,"remove the symbolic link");
		file_unref(node),node=NULL;
	}else check(false,"open the symbolic link without following it");

	check(file_symlink(dev,NULL,"selftest-loop-a","selftest-loop-b")==0,"create the first loop link");
	check(file_symlink(dev,NULL,"selftest-loop-b","selftest-loop-a")==0,"create the second loop link");
	check(file_open(dev,&fo,"selftest-loop-a",FILE_READ)==ELOOP,"a symbolic link loop stops at ELOOP");
	if(fo)file_unref(fo),fo=NULL;
	if(file_open(dev,&node,"selftest-loop-a",FILE_PATH|FILE_NOFOLLOW)==0){
		file_remove(node);
		file_unref(node),node=NULL;
	}
	if(file_open(dev,&node,"selftest-loop-b",FILE_PATH|FILE_NOFOLLOW)==0){
		file_remove(node);
		file_unref(node),node=NULL;
	}

	check(file_mknod(dev,NULL,"selftest-block",FILE_BLOCK,0600,makedev(240,0))==0,
		"create a block special node");
	check(file_open(dev,&fo,"selftest-block",FILE_READ)==ENXIO,"an unregistered block device refuses open");
	if(fo)file_unref(fo),fo=NULL;
	if(file_open(dev,&node,"selftest-block",FILE_PATH)==0){
		check(node->type==FILE_BLOCK&&node->rdev==makedev(240,0),"block metadata retains its device number");
		file_remove(node);
		file_unref(node),node=NULL;
	}else check(false,"open block device metadata");
	file_unref(dev);
}

/*
 * A tmpfs file large enough to span several pages, filled with a pattern that
 * makes a page landing in the wrong place obvious. The node holds its data as
 * a list of pages, so everything interesting happens at the boundaries.
 */
static void test_tmpfs_large(void){
	file*dir=NULL,*fo=NULL;
	size_t i,n=0,size=0,len=9*PAGE_SIZE+123;
	unsigned char*buff;
	bool ok=true;
	if(file_open(NULL,&dir,"/lib",FILE_READ)!=0){
		check(false,"large: open a mount point");
		return;
	}
	if(filesystem_mount(dir,"tmpfs","big",NULL,NULL)!=0){
		check(false,"large: mount a tmpfs");
		file_unref(dir);
		return;
	}
	if(!(buff=malloc(PAGE_SIZE))){
		check(false,"large: allocate a transfer buffer");
		goto done;
	}
	if(file_open(NULL,&fo,"/lib/big.bin",FILE_RW|FILE_CREATE)!=0){
		check(false,"large: create the file");
		free(buff);
		goto done;
	}
	// write it a page at a time, each page carrying its own index
	for(i=0;i*PAGE_SIZE<len;i++){
		size_t chunk=MIN(PAGE_SIZE,len-i*PAGE_SIZE);
		memset(buff,(int)(i+1),chunk);
		if(file_write(fo,buff,chunk,&n)!=0||n!=chunk)ok=false;
	}
	check(ok,"write a file across several pages");
	check(file_get_size(fo,&size)==0&&size==len,"the size covers every page");
	// and read it back the same way
	ok=true;
	check(file_set_pos(fo,0)==0,"large: seek back");
	for(i=0;i*PAGE_SIZE<len;i++){
		size_t j,chunk=MIN(PAGE_SIZE,len-i*PAGE_SIZE);
		memzero(buff,PAGE_SIZE);
		if(file_read(fo,buff,chunk,&n)!=0||n!=chunk){
			ok=false;
			break;
		}
		for(j=0;j<chunk;j++)if(buff[j]!=(unsigned char)(i+1))ok=false;
	}
	check(ok,"every page reads back what was written to it");
	/*
	 * A read that straddles a page boundary is the case a per page loop
	 * gets wrong, so ask for one explicitly.
	 */
	memzero(buff,PAGE_SIZE);
	check(file_pread(fo,PAGE_SIZE-8,buff,16)==0,"read across a page boundary");
	ok=true;
	for(i=0;i<8;i++)if(buff[i]!=1)ok=false;
	for(i=8;i<16;i++)if(buff[i]!=2)ok=false;
	check(ok,"a straddling read takes bytes from both pages");
	// the same for a write
	memset(buff,0xEE,16);
	check(file_pwrite(fo,2*PAGE_SIZE-8,buff,16)==0,"write across a page boundary");
	memzero(buff,PAGE_SIZE);
	check(file_pread(fo,2*PAGE_SIZE-8,buff,16)==0,"read the straddling write back");
	ok=true;
	for(i=0;i<16;i++)if(buff[i]!=0xEE)ok=false;
	check(ok,"a straddling write lands in both pages");
	// reading past the end returns nothing rather than stale memory
	check(file_set_pos(fo,(off_t)len)==0,"seek to the end");
	n=1;
	check(file_read(fo,buff,16,&n)==0&&n==0,"a read at the end returns no bytes");
	// truncating to zero has to release every page
	check(file_truncate(fo,0)==0,"truncate the whole file away");
	check(file_get_size(fo,&size)==0&&size==0,"the file is empty again");
	free(buff);
	if(file_remove(fo)!=0)check(false,"large: remove the file");
	file_unref(fo);
	done:
	check(filesystem_umount(dir)==0,"large: unmount");
	file_unref(dir);
}

// many entries in one directory, and paths nested more deeply than one level
static void test_tmpfs_many(void){
	file*dir=NULL,*fo=NULL,*cur=NULL;
	char name[FILE_NAME_MAX],path[256];
	size_t i,n=0,found=0;
	bool ok=true;
	if(file_open(NULL,&dir,"/lib",FILE_READ)!=0){
		check(false,"many: open a mount point");
		return;
	}
	if(filesystem_mount(dir,"tmpfs","many",NULL,NULL)!=0){
		check(false,"many: mount a tmpfs");
		file_unref(dir);
		return;
	}
	// a directory with more entries than a single readdir batch
	for(i=0;i<32;i++){
		snprintf(path,sizeof(path),"/lib/f%"FMT_S,i);
		if(file_open(NULL,&fo,path,FILE_RW|FILE_CREATE)!=0){
			ok=false;
			break;
		}
		if(file_write(fo,&i,sizeof(i),&n)!=0||n!=sizeof(i))ok=false;
		file_unref(fo),fo=NULL;
	}
	check(ok,"create many files in one directory");
	if(file_open(NULL,&cur,"/lib",FILE_READ)==0){
		for(i=0;i<64;i++){
			if(file_readdir(cur,i,name,sizeof(name))!=0)break;
			found++;
		}
		file_unref(cur),cur=NULL;
	}
	check(found==32,"readdir lists every one of them");
	// each has to still hold its own value, so no two share a node
	ok=true;
	for(i=0;i<32;i++){
		size_t v=~(size_t)0;
		snprintf(path,sizeof(path),"/lib/f%"FMT_S,i);
		if(file_open(NULL,&fo,path,FILE_READ)!=0){
			ok=false;
			break;
		}
		if(file_read(fo,&v,sizeof(v),&n)!=0||n!=sizeof(v)||v!=i)ok=false;
		file_unref(fo),fo=NULL;
	}
	check(ok,"every file kept its own contents");
	// four levels of nesting, created one at a time
	ok=true;
	for(i=1;i<=4;i++){
		size_t j;
		path[0]=0;
		strncat(path,"/lib",sizeof(path)-1);
		for(j=0;j<i;j++)strncat(path,"/d",sizeof(path)-strlen(path)-1);
		if(file_open(NULL,&cur,path,FILE_READ|FILE_CREATE|FILE_DIR)!=0){
			ok=false;
			break;
		}
		file_unref(cur),cur=NULL;
	}
	check(ok,"create a deeply nested path one level at a time");
	check(
		file_open(NULL,&fo,"/lib/d/d/d/d/leaf",FILE_RW|FILE_CREATE)==0,
		"create a file at the bottom of it"
	);
	if(fo){
		check(file_write(fo,"leaf",4,&n)==0&&n==4,"write to the deep file");
		file_unref(fo),fo=NULL;
	}
	// and resolving the same path again has to find it
	check(file_open(NULL,&fo,"/lib/d/d/d/d/leaf",FILE_READ)==0,"resolve the deep path again");
	if(fo)file_unref(fo),fo=NULL;
	check(file_open(NULL,&fo,"/lib/d/d/d/nosuch/leaf",FILE_READ)!=0,"a wrong deep path is not found");
	if(fo)file_unref(fo),fo=NULL;
	check(filesystem_umount(dir)==0,"many: unmount");
	file_unref(dir);
}

/*
 * A directory big enough that tmpfs switches it from a linear scan to a name
 * hash, and big enough that a readdir restarting from the head every call
 * would be visibly quadratic. Both of those thresholds are internal to the
 * driver, so this drives it from the outside and checks the behaviour is
 * unchanged: every name still resolves, the listing is complete and holds no
 * duplicates, and removal takes entries back out of the hash as well as the
 * list.
 */
static void test_tmpfs_large_dir(void){
	file*dir=NULL,*fo=NULL,*cur=NULL;
	char name[FILE_NAME_MAX],path[256];
	size_t i,found=0;
	bool ok=true,dup=false;
	// one bit per entry, to catch a listing that repeats or skips one
	uint64_t seen=0;
	if(file_open(NULL,&dir,"/lib",FILE_READ)!=0){
		check(false,"large dir: open a mount point");
		return;
	}
	if(filesystem_mount(dir,"tmpfs","bigdir",NULL,NULL)!=0){
		check(false,"large dir: mount a tmpfs");
		file_unref(dir);
		return;
	}
	// past the point where the driver builds a hash, and past one growth
	for(i=0;i<64;i++){
		snprintf(path,sizeof(path),"/lib/e%02"FMT_S,i);
		if(file_open(NULL,&fo,path,FILE_RW|FILE_CREATE)!=0){
			ok=false;
			break;
		}
		file_unref(fo),fo=NULL;
	}
	check(ok,"create enough entries to need a hash");
	// every one of them still resolves by name
	ok=true;
	for(i=0;i<64;i++){
		snprintf(path,sizeof(path),"/lib/e%02"FMT_S,i);
		if(file_open(NULL,&fo,path,FILE_READ)!=0){
			ok=false;
			break;
		}
		file_unref(fo),fo=NULL;
	}
	check(ok,"every name resolves through the hash");
	check(file_open(NULL,&fo,"/lib/e99",FILE_READ)!=0,"a name that is not there is not found");
	if(fo)file_unref(fo),fo=NULL;
	// the listing has to be complete and free of repeats
	if(file_open(NULL,&cur,"/lib",FILE_READ)==0){
		for(i=0;i<256;i++){
			unsigned idx;
			if(file_readdir(cur,i,name,sizeof(name))!=0)break;
			found++;
			if(name[0]!='e')continue;
			idx=(unsigned)((name[1]-'0')*10+(name[2]-'0'));
			if(idx>=64)continue;
			if(seen&(UL(1)<<idx))dup=true;
			seen|=UL(1)<<idx;
		}
		file_unref(cur),cur=NULL;
	}
	check(found==64,"the listing holds every entry exactly once");
	check(!dup,"and repeats none of them");
	check(seen==UINT64_MAX,"and covers the whole range of names");
	/*
	 * Removing has to take an entry out of the hash as well as the list,
	 * or a stale chain entry would keep answering lookups for a node that
	 * has gone.
	 */
	for(i=0;i<32;i++){
		snprintf(path,sizeof(path),"/lib/e%02"FMT_S,i);
		if(file_open(NULL,&fo,path,FILE_RW)!=0)continue;
		file_remove(fo);
		file_unref(fo),fo=NULL;
	}
	ok=true;
	for(i=0;i<32;i++){
		snprintf(path,sizeof(path),"/lib/e%02"FMT_S,i);
		if(file_open(NULL,&fo,path,FILE_READ)==0){
			ok=false;
			file_unref(fo),fo=NULL;
		}
	}
	check(ok,"a removed entry stops being found");
	ok=true;
	for(i=32;i<64;i++){
		snprintf(path,sizeof(path),"/lib/e%02"FMT_S,i);
		if(file_open(NULL,&fo,path,FILE_READ)!=0){
			ok=false;
			break;
		}
		file_unref(fo),fo=NULL;
	}
	check(ok,"the survivors are all still there");
	// and the listing agrees
	found=0;
	if(file_open(NULL,&cur,"/lib",FILE_READ)==0){
		for(i=0;i<256;i++){
			if(file_readdir(cur,i,name,sizeof(name))!=0)break;
			found++;
		}
		file_unref(cur),cur=NULL;
	}
	check(found==32,"the listing shrank with the directory");
	check(filesystem_umount(dir)==0,"large dir: unmount");
	file_unref(dir);
}

void fs_self_test(void){
	passed=0,failed=0;
	log_info("=== filesystem self test start ===");
	fs_driver_dump();
	test_path();
	test_resolve();
	test_flags();
	test_ioctl_result();
	test_read();
	test_read_all();
	test_readdir();
	test_map();
	test_mount();
	test_shared_folder();
	test_refcount();
	test_tmpfs();
	test_tmpfs_large();
	test_tmpfs_many();
	test_tmpfs_large_dir();
	test_special_nodes();
	test_initramfs();
	check(fat_selftest()==0,"FAT12/FAT16/FAT32 image regressions");
	filesystem_dump_mounts();
	log_info(
		"=== filesystem self test done: %"FMT_S" passed, %"FMT_S" failed ===",
		passed,failed
	);
}
