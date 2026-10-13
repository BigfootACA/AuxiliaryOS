/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "sysfs"
#include<assert.h>
#include<errno.h>
#include<defines.h>
#include<stddef.h>
#include<string.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<kernel/core/initdata.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/sysfs.h>

#define SYSFS_MAGIC 0x62656572
#define SYSFS_DIR_MODE (S_IRUSR|S_IXUSR|S_IRGRP|S_IXGRP|S_IROTH|S_IXOTH)

typedef struct sysfs_node{
	const char*path;
	file_type type;
	mode_t mode;
}sysfs_node;

static const sysfs_node sysfs_nodes[]={
	{"/",FILE_FOLDER,SYSFS_DIR_MODE},
	{"/block",FILE_FOLDER,SYSFS_DIR_MODE},
	{"/bus",FILE_FOLDER,SYSFS_DIR_MODE},
	{"/class",FILE_FOLDER,SYSFS_DIR_MODE},
	{"/dev",FILE_FOLDER,SYSFS_DIR_MODE},
	{"/devices",FILE_FOLDER,SYSFS_DIR_MODE},
	{"/firmware",FILE_FOLDER,SYSFS_DIR_MODE},
	{"/fs",FILE_FOLDER,SYSFS_DIR_MODE},
	{"/kernel",FILE_FOLDER,SYSFS_DIR_MODE},
	{"/module",FILE_FOLDER,SYSFS_DIR_MODE},
	{"/power",FILE_FOLDER,SYSFS_DIR_MODE},
};

static const sysfs_node*sysfs_node_by_path(const char*path){
	for(size_t i=0;i<ARRAYLEN(sysfs_nodes);i++)
		if(!strcmp(sysfs_nodes[i].path,path))return &sysfs_nodes[i];
	return NULL;
}

static bool sysfs_is_direct_child(const char*parent,const char*child){
	size_t len,child_len;
	if(unlikely(!parent||!child))return false;
	len=strlen(parent);
	if(!strcmp(parent,"/"))return child[0]=='/'&&child[1]&&!strchr(child+1,'/');
	child_len=strlen(child);
	if(child_len<=len)return false;
	if(strncmp(parent,child,len)||child[len]!='/'||!child[len+1])return false;
	return !strchr(child+len+1,'/');
}

static int sysfs_build_path(const sysfs_node*parent,const char*name,char*path,size_t len){
	size_t used;
	if(unlikely(!parent||!name||!path||!len))RET(EINVAL);
	if(unlikely(strlcpy(path,parent->path,len)>=len))RET(ENAMETOOLONG);
	used=strlen(path);
	if(used>1){
		if(unlikely(used+1>=len))RET(ENAMETOOLONG);
		path[used++]='/',path[used]=0;
	}
	if(unlikely(strlcat(path,name,len)>=len))RET(ENAMETOOLONG);
	return 0;
}

static void sysfs_attach(file*fo,const sysfs_node*node){
	fo->userdata=(void*)node;
	fo->type=node->type;
	fo->mode=node->mode;
	fo->ino=(uint64_t)(node-sysfs_nodes)+1;
}

static int sysfs_mount(filesystem*fs,file*root){
	const sysfs_node*node;
	if(unlikely(!fs||!root))RET(EINVAL);
	if(unlikely(!(node=sysfs_node_by_path("/"))))RET(ENOENT);
	sysfs_attach(root,node);
	return 0;
}

static int sysfs_open(file*parent,file**out,const char*name,file_flag flag){
	const sysfs_node*parent_node,*node;
	char path[FILE_PATH_MAX];
	file*fo;
	if(unlikely(!parent||!out||!name))RET(EINVAL);
	if(unlikely(flag&(FILE_WRITE|FILE_CREATE)))RET(EROFS);
	if(unlikely(!(parent_node=parent->userdata)))RET(EBADF);
	if(unlikely(parent_node->type!=FILE_FOLDER))RET(ENOTDIR);
	CHKRET(sysfs_build_path(parent_node,name,path,sizeof(path)));
	if(unlikely(!(node=sysfs_node_by_path(path))))RET(ENOENT);
	if(unlikely(!(fo=file_new_child(parent,name,node->type))))RET(ENOMEM);
	sysfs_attach(fo,node);
	*out=fo;
	return 0;
}

static int sysfs_close(file*fo){
	if(unlikely(!fo))RET(EINVAL);
	fo->userdata=NULL;
	return 0;
}

static int sysfs_readdir(file*fo,size_t index,char*name,size_t len){
	const sysfs_node*parent,*node;
	const char*child;
	size_t count=0;
	if(unlikely(!fo||!name||!len))RET(EINVAL);
	if(unlikely(!(parent=fo->userdata)))RET(EBADF);
	if(unlikely(parent->type!=FILE_FOLDER))RET(ENOTDIR);
	for(size_t i=0;i<ARRAYLEN(sysfs_nodes);i++){
		node=&sysfs_nodes[i];
		if(!sysfs_is_direct_child(parent->path,node->path))continue;
		if(count++!=index)continue;
		child=strrchr(node->path,'/')+1;
		if(unlikely(strlcpy(name,child,len)>=len))RET(ENAMETOOLONG);
		return 0;
	}
	RET(ENOENT);
}

static int sysfs_get_size(file*fo,size_t*size){
	if(unlikely(!fo||!size))RET(EINVAL);
	if(unlikely(!fo->userdata))RET(EBADF);
	*size=0;
	return 0;
}

static int sysfs_statfs(filesystem*fs,struct statfs*st){
	(void)fs;
	if(unlikely(!st))RET(EINVAL);
	st->f_type=SYSFS_MAGIC;
	st->f_bsize=PAGE_SIZE;
	st->f_frsize=PAGE_SIZE;
	st->f_files=ARRAYLEN(sysfs_nodes);
	st->f_namelen=FILE_NAME_MAX-1;
	st->f_flags=ST_RDONLY;
	return 0;
}

static fs_driver sysfs_driver={
	.name="sysfs",
	.sign=SYSFS_MAGIC,
	.fs_mount=sysfs_mount,
	.fs_statfs=sysfs_statfs,
	.fs_open=sysfs_open,
	.fs_close=sysfs_close,
	.fs_readdir=sysfs_readdir,
	.fs_get_size=sysfs_get_size,
};
REGISTER_FILESYSTEM_DRIVER(sysfs_driver);

int sysfs_init(void){
	file*at=NULL;
	filesystem*mounted;
	int r;
	if((mounted=filesystem_lookup_mount("/sys"))){
		r=mounted->drv==&sysfs_driver?0:EBUSY;
		filesystem_unref(mounted);
		return r;
	}
	r=file_open(NULL,&at,"/sys",FILE_READ|FILE_CREATE|FILE_DIR);
	if(unlikely(r!=0))return r;
	if(unlikely(at->type!=FILE_FOLDER)){
		file_unref(at);
		return ENOTDIR;
	}
	r=filesystem_mount_ex(
		at,"sysfs","sysfs",NULL,
		MS_RDONLY|MS_NOSUID|MS_NODEV|MS_NOEXEC,NULL,NULL
	);
	file_unref(at);
	if(unlikely(r!=0))return r;
	log_info("mounted Linux-compatible sysfs at /sys");
	return 0;
}
