/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "inode-test"
#include<kernel/fs/inode.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<stdlib.h>
#include<errno.h>

static unsigned held,released,passed,failed;

static void*hold(file*fo){held++;return fo->userdata;}
static void release(void*data){(void)data;released++;}
static fs_driver driver={.name="inode-test",.fs_inode_get=hold,.fs_inode_put=release};

static bool check(bool good,const char*message){
	if(good)passed++;else failed++,log_error("FAIL: %s",message);
	return good;
}

static void tmpfs_checks(void){
	filesystem*sb=filesystem_new();
	file*root=file_new(),*a=NULL,*b=NULL;
	struct inode*held_inode=NULL,*found;
	if(!sb||!root){filesystem_unref(sb);file_unref(root);check(false,"allocate tmpfs inode fixture");return;}
	root->fs=sb;root->type=FILE_FOLDER;root->flags=FILE_RW;sb->anonymous=true;
	sb->drv=fs_driver_lookup("tmpfs");
	if(!check(sb->drv&&!sb->drv->fs_mount(sb,root),"mount tmpfs inode fixture"))goto out;
	if(!check(!file_create(root,&a,"shared",FILE_RW,0600)&&
		!file_lookup(root,&b,"shared",FILE_READ),"open two tmpfs descriptions"))goto out;
	if(!check(a!=b&&a->f_inode&&a->f_inode==b->f_inode,"tmpfs descriptions share an inode"))goto out;
	uint64_t ino=a->ino;
	held_inode=igrab(a->f_inode);
	check(!file_remove(a),"unlink with live descriptions");
	check(!file_pwrite(a,0,"x",1),"unlinked inode remains writable");
	char byte=0;
	check(!file_pread(b,0,&byte,1)&&byte=='x',"unlinked inode remains readable through another description");
	file_unref(a);a=NULL;file_unref(b);b=NULL;
	found=ilookup(sb,ino);
	check(found==held_inode,"explicit reference retains the unlinked inode");
	iput(found);iput(held_inode);held_inode=NULL;
	found=ilookup(sb,ino);
	check(!found,"last unlinked inode reference is reclaimed");
	iput(found);
out:
	iput(held_inode);file_unref(a);file_unref(b);file_unref(root);
}

static int inode_selftest(void){
	filesystem*sb=filesystem_new(),*other=filesystem_new();
	file*a=file_new(),*b=file_new(),*c=file_new();
	passed=failed=held=released=0;
	if(!sb||!other||!a||!b||!c)goto nomem;
	sb->drv=other->drv=&driver;
	a->fs=filesystem_ref(sb);b->fs=filesystem_ref(sb);c->fs=filesystem_ref(other);
	a->ino=b->ino=c->ino=37;
	a->userdata=b->userdata=c->userdata=&driver;
	if(!check(!file_attach_inode(a)&&!file_attach_inode(b)&&!file_attach_inode(c),"attach shared inodes"))goto out;
	check(a->f_inode==b->f_inode&&a->f_inode!=c->f_inode,"identity includes superblock and inode number");
	struct inode*node=ilookup(sb,37);
	check(node==a->f_inode,"hashed lookup references the shared inode");
	iput(node);
	check(held==2&&!released,"one backing reference per inode");
	file_unref(a);a=NULL;
	check(!released,"another description keeps the inode alive");
	file_unref(b);b=NULL;
	node=ilookup(sb,37);
	check(!node&&released==1,"last reference evicts and unhashes the inode");
	iput(node);
	tmpfs_checks();
out:
	file_unref(a);file_unref(b);file_unref(c);
	filesystem_unref(sb);filesystem_unref(other);
	log_info("inode self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
nomem:
	file_unref(a);file_unref(b);file_unref(c);filesystem_unref(sb);filesystem_unref(other);
	return ENOMEM;
}

REGISTER_DRIVER_SELFTEST(inode,"inode","shared inode lifetime",inode_selftest,SELFTEST_DEFAULT);
