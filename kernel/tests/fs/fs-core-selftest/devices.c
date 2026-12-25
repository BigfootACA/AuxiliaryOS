/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "fs-core-selftest-private.h"

#ifndef FILE_PRIVATE
#define FILE_PRIVATE 0x2000
#endif

void test_private_mount_boundary(void){
	file*underlying=NULL,*mountpoint=NULL,*fresh=NULL,*private=NULL,
		*private_dir=NULL;
	int r;
	if(file_open(NULL,&underlying,"/usr/lib",FILE_READ)!=0){
		check(false,"open a directory before installing the alias boundary");
		return;
	}
	if(file_open(NULL,&mountpoint,"/usr/lib",FILE_READ)!=0){
		check(false,"open a separate mount handle for the alias boundary");
		file_unref(underlying);
		return;
	}
	r=filesystem_mount(mountpoint,"tmpfs","private-boundary",NULL,NULL);
	check(!r,"mount an alias filesystem for private resolution");
	if(r)goto out;
	r=file_open_private(
		underlying,&private_dir,"private-dir",
		FILE_READ|FILE_DIR|FILE_CREATE|FILE_PRIVATE|FILE_NOFOLLOW,0755
	);
	check(!r&&private_dir&&private_dir->type==FILE_FOLDER,
		"private lookup creates a missing directory");
	if(private_dir){
		check(file_remove(private_dir)==0,
			"private lookup directory can be removed");
		file_unref(private_dir),private_dir=NULL;
	}
	r=file_open(NULL,&fresh,"/usr/lib/private.txt",FILE_READ|FILE_CREATE);
	check(!r,"create a file through the mounted alias");
	if(fresh)file_unref(fresh),fresh=NULL;
	r=file_open(underlying,&private,"private.txt",FILE_READ|FILE_NOFOLLOW|FILE_PRIVATE);
	check(r==ENOENT&&!private,"private lookup does not cross a mount alias");
	if(private)file_unref(private),private=NULL;
	r=file_open(NULL,&private,"/usr/lib/private.txt",FILE_READ);
	check(!r,"ordinary lookup still reaches the mounted alias");
	if(private)file_unref(private),private=NULL;
	check(!filesystem_umount(mountpoint),"remove the alias after the private lookup test");
out:
	if(fresh)file_unref(fresh);
	if(private)file_unref(private);
	if(private_dir)file_unref(private_dir);
	if(mountpoint)file_unref(mountpoint);
	file_unref(underlying);
}

void test_tmpfs(void){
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
	if(file_open(NULL,&dir,"/usr/lib",FILE_READ)!=0){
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
	r=file_open(NULL,&fo,"/usr/lib/hello.txt",FILE_RW|FILE_CREATE);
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
	r=file_open(NULL,&sub,"/usr/lib/sub",FILE_READ|FILE_CREATE|FILE_DIR);
	check(r==0,"create a directory");
	if(r==0){
		check(sub->type==FILE_FOLDER,"it really is a directory");
		file_unref(sub),sub=NULL;
	}
	r=file_open(NULL,&fo,"/usr/lib/sub/nested.txt",FILE_RW|FILE_CREATE);
	check(r==0,"create a file inside it");
	if(r==0){
		check(file_write(fo,"n",1,&n)==0&&n==1,"write to the nested file");
		file_unref(fo),fo=NULL;
	}
	// readdir has to list what we made
	if(file_open(NULL,&sub,"/usr/lib",FILE_READ)==0){
		bool has_file=false,has_dir=false;
		size_t pos=0;
		for(n=0;n<16;n++){
			if(file_readdir(sub,&pos,name,sizeof(name))!=0)break;
			if(strcmp(name,"hello.txt")==0)has_file=true;
			if(strcmp(name,"sub")==0)has_dir=true;
		}
		check(n==2,"readdir lists exactly the two entries");
		check(has_file&&has_dir,"readdir lists both by name");
		file_unref(sub),sub=NULL;
	}else check(false,"reopen the mount point");
	// a non empty directory must not be removable
	if(file_open(NULL,&sub,"/usr/lib/sub",FILE_READ)==0){
		check(file_remove(sub)!=0,"a non empty directory is not removed");
		file_unref(sub),sub=NULL;
	}
	if(file_open(NULL,&fo,"/usr/lib/sub/nested.txt",FILE_RW)==0){
		check(file_remove(fo)==0,"remove the nested file");
		file_unref(fo),fo=NULL;
	}
	if(file_open(NULL,&sub,"/usr/lib/sub",FILE_READ)==0){
		check(file_remove(sub)==0,"the now empty directory is removed");
		file_unref(sub),sub=NULL;
	}
	check(file_open(NULL,&sub,"/usr/lib/sub",FILE_READ)!=0,"the removed directory is gone");
	if(sub)file_unref(sub),sub=NULL;
	done:
	if(fo)file_unref(fo);
	// unmounting has to bring the original read only filesystem back
	check(filesystem_umount(dir)==0,"unmount the tmpfs");
	file_unref(dir);
	check(
		file_open(NULL,&fo,"/usr/lib/libc.so",FILE_READ)==0,
		"the underlying filesystem reappears after unmount"
	);
	if(fo)file_unref(fo);
	check(
		file_open(NULL,&fo,"/usr/lib/hello.txt",FILE_READ)!=0,
		"the tmpfs contents are gone after unmount"
	);
	if(fo)file_unref(fo);
	file_unref(root);
}

void test_initramfs(void){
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
		log_debug("no initramfs on this boot, skipping");
		return;
	}
	motd_valid=file_get_size(fo,&size)==0&&size>0&&size<sizeof(motd);
	check(motd_valid,"the unpacked message has a valid size");
	memzero(motd,sizeof(motd));
	check(motd_valid&&file_read(fo,motd,size,&n)==0&&n==size,"read an unpacked file");
	if(!motd_valid)size=0;
	file_unref(fo),fo=NULL;
	// a nested path from the archive has to resolve
	check(file_open(NULL,&fo,"/etc/passwd",FILE_READ)==0,"a second file in the same directory");
	if(fo){
		memzero(buff,sizeof(buff));
		check(
			file_read(fo,buff,sizeof(passwd)-1,&n)==0&&n==sizeof(passwd)-1&&memcmp(buff,passwd,sizeof(passwd)-1)==0,
			"stable file contents survived the archive"
		);
	}
	if(fo)file_unref(fo),fo=NULL;
	// a symbolic link in the archive must survive extraction as a link
	check(file_open(NULL,&fo,"/etc/motd.link",FILE_READ)==0,"follow an unpacked symbolic link");
	if(fo){
		memzero(buff,sizeof(buff));
		check(size>0&&file_read(fo,buff,size,&n)==0&&n==size&&memcmp(buff,motd,size)==0,"the unpacked symbolic link reaches its target");
		file_unref(fo),fo=NULL;
	}
	check(
		file_open(NULL,&fo,"/etc/motd.link",FILE_PATH|FILE_NOFOLLOW)==0&&fo->type==FILE_SYMLINK,
		"the archive retained the symbolic link type"
	);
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
	if(file_open(NULL,&fo,"/usr/bin/esysmgr",FILE_ROX)==0){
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
			if(file_open(dev,&tty,name,FILE_PATH)!=0||!tty||tty->type!=FILE_CHAR||tty->rdev!=makedev(class->major,class->minor+class->count))
				valid=false;
			if(tty)file_unref(tty);
			class->count++;
			registered++;
		}
	}while((item=list_next_ext(item)));
	check(registered>0&&valid,"devtmpfs contains every driver-declared tty");
}

void test_special_nodes(void){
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
	check(file_open(dev,&fo,"console",FILE_PATH)==0&&fo->type==FILE_CHAR&&fo->rdev==makedev(5,1),"/dev/console is character device 5:1");
	if(fo)file_unref(fo),fo=NULL;
	test_driver_ttys(dev);

	check(file_symlink(dev,NULL,"selftest-zero","zero")==0,"create a relative symbolic link");
	check(
		file_open(dev,&fo,"selftest-zero",FILE_READ)==0&&fo->type==FILE_CHAR&&fo->rdev==makedev(1,5),
		"a relative symbolic link follows to its device"
	);
	if(fo)file_unref(fo),fo=NULL;
	check(
		file_open(dev,&fo,"selftest-zero",FILE_READ|FILE_NOFOLLOW)==ELOOP,
		"O_NOFOLLOW refuses a final symbolic link"
	);
	if(fo)file_unref(fo),fo=NULL;
	check(
		file_open(dev,&fo,"selftest-zero",FILE_READ|FILE_DIR|FILE_NOFOLLOW)==ELOOP,
		"O_NOFOLLOW with O_DIRECTORY still reports ELOOP"
	);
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

	check(file_mknod(dev,NULL,"selftest-block",FILE_BLOCK,0600,makedev(240,0))==0,"create a block special node");
	check(file_open(dev,&fo,"selftest-block",FILE_READ)==ENXIO,"an unregistered block device refuses open");
	if(fo)file_unref(fo),fo=NULL;
	if(file_open(dev,&node,"selftest-block",FILE_PATH)==0){
		check(node->type==FILE_BLOCK&&node->rdev==makedev(240,0),"block metadata retains its device number");
		file_remove(node);
		file_unref(node),node=NULL;
	}else check(false,"open block device metadata");
	file_unref(dev);
}
