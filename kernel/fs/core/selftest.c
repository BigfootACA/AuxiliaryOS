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
	file*d=NULL,*f=NULL;
	/*
	 * A mount is recorded against the resolved path, so mounting anywhere
	 * is now visible to path resolution. This used to be refused because
	 * a mount recorded on one file object could never be seen again.
	 */
	if(file_open(NULL,&d,"/lib",FILE_READ)!=0){
		check(false,"open /lib for the mount test");
		return;
	}
	check(filesystem_mount(d,"tmpfs","scratch",NULL,NULL)==0,"mount on a non root folder");
	// a second mount on the same path has to be refused
	check(
		filesystem_mount(d,"tmpfs","again",NULL,NULL)!=0,
		"mounting over an existing mount is refused"
	);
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
	file_unref(d);
	// the root is already mounted, a second mount there has to fail too
	check(
		filesystem_mount(filesystem_get_root(),"kifs","x",NULL,NULL)!=0,
		"mounting over the root is refused"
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
	char buff[64];
	static const char motd[]="kernel initramfs\n";
	/*
	 * These files only exist when an initrd was unpacked, so a bare boot
	 * skips the whole group rather than reporting failures.
	 */
	if(file_open(NULL,&fo,"/etc/motd",FILE_READ)!=0){
		log_info("no initramfs on this boot, skipping");
		return;
	}
	check(file_get_size(fo,&size)==0&&size==sizeof(motd)-1,"the unpacked size matches");
	memzero(buff,sizeof(buff));
	check(file_read(fo,buff,size,&n)==0&&n==size,"read an unpacked file");
	check(memcmp(buff,motd,sizeof(motd)-1)==0,"its contents survived the archive");
	file_unref(fo),fo=NULL;
	// a nested path from the archive has to resolve
	check(file_open(NULL,&fo,"/etc/passwd",FILE_READ)==0,"a second file in the same directory");
	if(fo)file_unref(fo),fo=NULL;
	// an empty directory from the archive has to exist and list nothing
	if(file_open(NULL,&fo,"/dev",FILE_READ)==0){
		check(fo->type==FILE_FOLDER,"an archived empty directory is a directory");
		check(file_readdir(fo,0,buff,sizeof(buff))!=0,"and it is empty");
		file_unref(fo),fo=NULL;
	}else check(false,"open an archived empty directory");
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

void fs_self_test(void){
	passed=0,failed=0;
	log_info("=== filesystem self test start ===");
	fs_driver_dump();
	test_path();
	test_resolve();
	test_flags();
	test_read();
	test_read_all();
	test_readdir();
	test_map();
	test_mount();
	test_shared_folder();
	test_refcount();
	test_tmpfs();
	test_initramfs();
	filesystem_dump_mounts();
	log_info(
		"=== filesystem self test done: %"FMT_S" passed, %"FMT_S" failed ===",
		passed,failed
	);
}
