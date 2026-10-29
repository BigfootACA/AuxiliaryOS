/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Read only files linked into the kernel, with writable root aliases.
 */
#define TAG "kifs"
#include<errno.h>
#include<defines.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/mm/memory.h>
#include<kernel/fs/filesystem.h>

#define KIFS_FILE(id,path,dir,file,mode) \
	extern const char fs_kifs_##id##_data[]; \
	extern const uint64_t fs_kifs_##id##_len;
#define KIFS_TEXT(id,path,text) \
	static const char fs_kifs_##id##_data[]=text; \
	static const uint64_t fs_kifs_##id##_len=sizeof(text)-1;
#define KIFS_DIR(path)
#define KIFS_LINK(path,target)
#include"contents.h"
#undef KIFS_FILE
#undef KIFS_TEXT
#undef KIFS_DIR
#undef KIFS_LINK

typedef struct kifs_node{
	const char*path;
	file_type type;
	const void*data;
	const uint64_t*len;
	mode_t mode;
}kifs_node;

#define KIFS_FILE(id,path,dir,file,mode) \
	{path,FILE_NORMAL,fs_kifs_##id##_data,&fs_kifs_##id##_len,mode},
#define KIFS_TEXT(id,path,text) KIFS_FILE(id,path,,,0444)
#define KIFS_DIR(path) {path,FILE_FOLDER,NULL,NULL,0555},
#define KIFS_LINK(path,target) {path,FILE_SYMLINK,target,&(const uint64_t){sizeof(target)-1},0777},
static const kifs_node kifs_nodes[]={
#include"contents.h"
};
#undef KIFS_FILE
#undef KIFS_TEXT
#undef KIFS_DIR
#undef KIFS_LINK

static size_t node_size(const kifs_node*n){
	return n&&n->len?(size_t)*n->len:0;
}

static const kifs_node*node_by_path(const char*path){
	for(size_t i=0;i<ARRAYLEN(kifs_nodes);i++)
		if(!strcmp(kifs_nodes[i].path,path))return &kifs_nodes[i];
	return NULL;
}

static bool is_direct_child(const char*folder,const char*child){
	size_t len=strlen(folder);
	if(!strcmp(folder,"/"))return child[0]=='/'&&child[1]&&!strchr(child+1,'/');
	return !strncmp(child,folder,len)&&child[len]=='/'&&child[len+1]&&!strchr(child+len+1,'/');
}

static int kifs_open(file*parent,file**out,const char*name,file_flag flag){
	file*fo;
	const kifs_node*node,*dir=parent?parent->userdata:NULL;
	char path[FILE_PATH_MAX];
	if(!dir||!out||!name)RET(EINVAL);
	if(has_bit(flag,FILE_WRITE))RET(EROFS);
	if(snprintf(path,sizeof(path),"%s%s%s",dir->path,strcmp(dir->path,"/")?"/":"",name)>=sizeof(path))RET(ENAMETOOLONG);
	if(!(node=node_by_path(path)))RET(ENOENT);
	if(!(fo=file_new_child(parent,name,node->type)))RET(ENOMEM);
	fo->mode=node->mode;
	fo->ino=(uint64_t)(node-kifs_nodes)+1;
	fo->userdata=(void*)node;
	*out=fo;
	return 0;
}

static int kifs_close(file*fo){
	if(!fo)RET(EINVAL);
	fo->userdata=NULL;
	return 0;
}

static int kifs_readlink(file*fo,char*target,size_t len,size_t*used){
	const kifs_node*node=fo?fo->userdata:NULL;
	size_t size=node_size(node);
	if(!node||!target||!used||node->type!=FILE_SYMLINK)RET(EINVAL);
	if(size>len)RET(ENAMETOOLONG);
	memcpy(target,node->data,size);
	*used=size;
	return 0;
}

static int kifs_read(file*fo,void*buff,size_t to_read,size_t*reads,off_t*pos){
	const kifs_node*node=fo?fo->userdata:NULL;
	size_t size=node_size(node);
	off_t off=file_io_offset(fo,pos);
	if(!node||!buff||!reads||off<0)RET(EINVAL);
	if(node->type!=FILE_NORMAL)RET(EISDIR);
	if((size_t)off>=size){*reads=0;return 0;}
	if(to_read>size-(size_t)off)to_read=size-(size_t)off;
	memcpy(buff,(const char*)node->data+off,to_read);
	file_io_advance(fo,pos,to_read);
	*reads=to_read;
	return 0;
}

static int kifs_get_size(file*fo,size_t*size){
	if(!fo||!fo->userdata||!size)RET(EINVAL);
	*size=node_size(fo->userdata);
	return 0;
}

static int kifs_readdir(file*fo,size_t index,char*name,size_t len){
	const kifs_node*node=fo?fo->userdata:NULL;
	size_t n=0;
	if(!node||!name)RET(EINVAL);
	if(node->type!=FILE_FOLDER)RET(ENOTDIR);
	for(size_t i=0;i<ARRAYLEN(kifs_nodes);i++){
		const char*child=kifs_nodes[i].path;
		if(!is_direct_child(node->path,child)||n++!=index)continue;
		if(strlcpy(name,strrchr(child,'/')+1,len)>=len)RET(ENAMETOOLONG);
		return 0;
	}
	RET(ENOENT);
}

static int kifs_map(file*fo,uintptr_t*addr,off_t off,size_t len,file_flag flag){
	const kifs_node*node=fo?fo->userdata:NULL;
	size_t size=node_size(node);
	if(!node||!addr)RET(EINVAL);
	if(has_bit(flag,FILE_WRITE))RET(EROFS);
	if(node->type!=FILE_NORMAL)RET(EISDIR);
	if(off<0||(size_t)off>size||len>size-(size_t)off)RET(EINVAL);
	*addr=(uintptr_t)node->data+off;
	return 0;
}

static int kifs_statfs(filesystem*fs,struct statfs*st){
	size_t bytes=0;
	(void)fs;
	if(!st)RET(EINVAL);
	for(size_t i=0;i<ARRAYLEN(kifs_nodes);i++)bytes+=node_size(&kifs_nodes[i]);
	st->f_type=0x42494746;
	st->f_bsize=PAGE_SIZE;
	st->f_frsize=PAGE_SIZE;
	st->f_blocks=round_up(bytes,PAGE_SIZE)/PAGE_SIZE;
	st->f_files=ARRAYLEN(kifs_nodes);
	st->f_namelen=FILE_NAME_MAX-1;
	st->f_flags=ST_RDONLY;
	return 0;
}

static int kifs_mount(filesystem*fs,file*root){
	(void)fs;
	if(!root)RET(EINVAL);
	root->userdata=(void*)&kifs_nodes[0];
	root->mode=kifs_nodes[0].mode;
	root->ino=1;
	return 0;
}

static fs_driver kifs_driver={
	.name="kifs",.sign=0x42494746,
	.fs_mount=kifs_mount,
	.fs_statfs=kifs_statfs,.fs_open=kifs_open,.fs_readlink=kifs_readlink,
	.fs_close=kifs_close,.fs_read=kifs_read,.fs_readdir=kifs_readdir,
	.fs_get_size=kifs_get_size,.fs_map=kifs_map,
};
REGISTER_FILESYSTEM_DRIVER(kifs_driver);

static int root_alias(file*root,const kifs_node*node){
	char path[FILE_PATH_MAX],target[FILE_PATH_MAX];
	file*parent=NULL;
	char*base;
	int r;
	/* /usr/bin and /usr/lib stay writable for optional test archives. */
	snprintf(path,sizeof(path),"%s%s",strncmp(node->path,"/etc",4)?"/usr":"",node->path);
	base=strrchr(path,'/');
	*base++=0;
	if((r=file_open(root,&parent,*path?path:"/",FILE_READ)))return r;
	if(node->type==FILE_FOLDER)r=file_mkdir(parent,NULL,base,0755);
	else if(node->type==FILE_SYMLINK)r=file_symlink(parent,NULL,base,node->data);
	else if(node->mode&0222){
		file*fo=NULL;
		size_t wrote=0,size=node_size(node);
		/* Writable defaults must also support O_NOFOLLOW consumers. */
		r=file_create(parent,&fo,base,FILE_WRITE,node->mode);
		if(!r)
			r=file_write(fo,node->data,size,&wrote);
		if(!r&&wrote!=size)
			r=EIO;
		file_unref(fo);
	}
	else{
		snprintf(target,sizeof(target),"/kifs%s",node->path);
		r=file_symlink(parent,NULL,base,target);
	}
	file_unref(parent);
	return r;
}

int kifs_init(void){
	static const char*const dirs[]={"kifs","usr","dev","proc","sys","run","tmp","var"};
	file*root=filesystem_get_root(),*mount=NULL,*run=NULL;
	int r;
	if(!root)RET(ENOENT);
	CHKRET(filesystem_mount(root,"tmpfs","rootfs",NULL,NULL));
	for(size_t i=0;i<ARRAYLEN(dirs);i++)CHKRET(file_mkdir(root,NULL,dirs[i],!strcmp(dirs[i],"tmp")?01777:0755));
	CHKRET(file_open(root,&mount,"kifs",FILE_READ));
	r=filesystem_mount_ex(mount,"kifs","kifs",NULL,MS_RDONLY,NULL,NULL);
	file_unref(mount);
	if(r)return r;
	for(size_t i=1;i<ARRAYLEN(kifs_nodes);i++)CHKRET(root_alias(root,&kifs_nodes[i]));
	CHKRET(file_symlink(root,NULL,"bin","usr/bin"));
	CHKRET(file_symlink(root,NULL,"sbin","usr/bin"));
	CHKRET(file_symlink(root,NULL,"lib","usr/lib"));
	CHKRET(file_open(root,&mount,"usr",FILE_READ));
	r=file_symlink(mount,NULL,"sbin","bin");
	file_unref(mount);
	if(r)return r;
	CHKRET(file_open(root,&run,"run",FILE_READ));
	r=filesystem_mount(run,"tmpfs","tmpfs",NULL,NULL);
	file_unref(run);
	return r;
}
