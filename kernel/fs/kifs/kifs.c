/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Read only files from a selected source, with writable root aliases.
 */
#define TAG "kifs"
#include<errno.h>
#include<defines.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<fs-magic.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/mm/memory.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ns/file-cap.h>
#include<kernel/fs/fs-config.h>
#include<kernel/task/perm.h>
#include<kernel/fs/accounts.h>
#include"kifs-source.h"

static const kifs_source*primary;
static const kifs_source*fallback;

static size_t node_size(const kifs_node*n){
	return kifs_node_size(n);
}

static const kifs_node*node_by_path(const char*path){
	const kifs_node*node;
	if(primary&&(node=primary->lookup(path)))return node;
	if(fallback&&(node=fallback->lookup(path)))return node;
	return NULL;
}

int kifs_image_file(const char*path,const void**data,size_t*size){
	const kifs_node*node;
	if(!path||!data||!size)RET(EINVAL);
	if(!(node=node_by_path(path)))RET(ENOENT);
	if(node->type!=FILE_NORMAL)RET(EINVAL);
	*data=node->data;
	*size=node_size(node);
	return 0;
}

static const kifs_node*node_at(size_t index){
	size_t count=primary?primary->count():0;
	if(index<count)return primary->at(index);
	if(!fallback)return NULL;
	return fallback->at(index-count);
}

static size_t nodes_count(void){
	return (primary?primary->count():0)+(fallback?fallback->count():0);
}

static size_t nodes_bytes(void){
	return (primary?primary->bytes():0)+(fallback?fallback->bytes():0);
}

static bool node_seen_before(size_t index,const char*path){
	for(size_t i=0;i<index;i++){
		const kifs_node*node=node_at(i);
		if(node&&!strcmp(node->path,path))return true;
	}
	return false;
}

static uint64_t node_ino(const kifs_node*want){
	for(size_t i=0;i<nodes_count();i++){
		const kifs_node*node=node_at(i);
		if(node==want)return i+1;
	}
	return 0;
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
	fs_config_apply(node->path,NULL,NULL,&fo->mode);
	fo->ino=node_ino(node);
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

static int kifs_getxattr(file*fo,const char*name,void*value,size_t size,size_t*len){
	const kifs_node*node=fo?fo->userdata:NULL;
	if(!node||!name||!len)return EINVAL;
	if(strcmp(name,FILE_CAP_XATTR)||!node->capability)return ENODATA;
	*len=node->capability_size;
	if(value&&size<*len)return ERANGE;
	if(value)memcpy(value,node->capability,*len);
	return 0;
}

static int kifs_get_perm(file*fo,file_perm*perm){
	const kifs_node*node=fo?fo->userdata:NULL;
	if(!node||!perm)RET(EINVAL);
	perm->uid=node->uid;
	perm->gid=node->gid;
	perm->mode=node->mode&07777;
	fs_config_apply(node->path,&perm->uid,&perm->gid,&perm->mode);
	return 0;
}

static int kifs_readdir(file*fo,size_t index,char*name,size_t len,file_dirent_info*info){
	const kifs_node*node=fo?fo->userdata:NULL;
	size_t n=0;
	if(!node||!name)RET(EINVAL);
	if(node->type!=FILE_FOLDER)RET(ENOTDIR);
	for(size_t i=0;i<nodes_count();i++){
		const kifs_node*child=node_at(i);
		if(!child||node_seen_before(i,child->path)||
			!is_direct_child(node->path,child->path)||n++!=index)continue;
		if(strlcpy(name,strrchr(child->path,'/')+1,len)>=len)RET(ENAMETOOLONG);
		info->ino=i+1;
		info->type=file_type_to_dtype(child->type);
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
	bytes=nodes_bytes();
	st->f_type=KIFS_SUPER_MAGIC;
	st->f_bsize=PAGE_SIZE;
	st->f_frsize=PAGE_SIZE;
	st->f_blocks=round_up(bytes,PAGE_SIZE)/PAGE_SIZE;
	st->f_files=nodes_count();
	st->f_namelen=FILE_NAME_MAX-1;
	st->f_flags=ST_RDONLY;
	return 0;
}

static int kifs_mount(filesystem*fs,file*root){
	(void)fs;
	if(!root)RET(EINVAL);
	if(!(root->userdata=(void*)node_by_path("/")))return ENOENT;
	root->mode=((const kifs_node*)root->userdata)->mode;
	root->ino=node_ino(root->userdata);
	return 0;
}

static fs_driver kifs_driver={
	.name="kifs",.sign=KIFS_SUPER_MAGIC,
	.fs_mount=kifs_mount,
	.fs_statfs=kifs_statfs,.fs_open=kifs_open,.fs_readlink=kifs_readlink,
	.fs_close=kifs_close,.fs_read=kifs_read,.fs_readdir=kifs_readdir,
	.fs_get_size=kifs_get_size,.fs_map=kifs_map,
	.fs_get_perm=kifs_get_perm,
	.fs_getxattr=kifs_getxattr,
};
REGISTER_FILESYSTEM_DRIVER(kifs_driver);

static int root_alias(file*root,const kifs_node*node){
	char path[FILE_PATH_MAX],target[FILE_PATH_MAX];
	file*parent=NULL;
	char*base;
	uid_t uid=node->uid;
	gid_t gid=node->gid;
	mode_t mode=node->mode;
	int r;
	fs_config_apply(node->path,&uid,&gid,&mode);
	/* /usr/bin and /usr/lib stay writable for optional test archives. */
	snprintf(path,sizeof(path),"%s%s",strncmp(node->path,"/etc",4)?"/usr":"",node->path);
	base=strrchr(path,'/');
	*base++=0;
	if((r=file_open(root,&parent,*path?path:"/",FILE_READ)))return r;
	if(node->type==FILE_FOLDER)r=file_mkdir(parent,NULL,base,0755);
	else if(node->type==FILE_SYMLINK)r=file_symlink(parent,NULL,base,node->data);
	else if(node->root_mask||(mode&0222)){
		file*fo=NULL;
		size_t wrote=0,size=node->root_mask?0:node_size(node);
		/* Writable defaults must also support O_NOFOLLOW consumers. */
		r=file_create(parent,&fo,base,FILE_WRITE,node->root_mask?0644:mode);
		if(!r)
			r=file_write(fo,node->data,size,&wrote);
		if(!r&&wrote!=size)
			r=EIO;
		if(!r)r=file_chown(fo,uid,gid);
		if(!r)r=file_chmod(fo,node->root_mask?0644:mode);
		if(fo)file_unref(fo);
	}
	else{
		snprintf(target,sizeof(target),"/kifs%s",node->path);
		r=file_symlink(parent,NULL,base,target);
	}
	file_unref(parent);
	return r;
}

int kifs_init(void){
	static const char*const dirs[]={
		"kifs","usr","dev","proc","sys","run","tmp","var","media"
	};
	file*root=filesystem_get_root(),*mount=NULL,*run=NULL;
	const kifs_node*node;
	int r;
	if(!root)RET(ENOENT);
#ifdef CONFIG_KIFS_BUILTIN
	primary=&kifs_source_builtin;
#else
	primary=&kifs_source_cpio;
	fallback=&kifs_source_builtin;
#endif
	if (primary->init) {
		r = primary->init();
		if (r)
			return r;
	}
	if(!(node=node_by_path("/"))){
		log_error("the selected source has no root directory");
		RET(ENOENT);
	}
	CHKRET(filesystem_mount(root,"tmpfs","rootfs",NULL,NULL));
	for(size_t i=0;i<ARRAYLEN(dirs);i++)CHKRET(file_mkdir(root,NULL,dirs[i],!strcmp(dirs[i],"tmp")?01777:0755));
	/*
	 * The media root is the storage service's: it is the one that
	 * mounts the volumes, and it is the one that names their mount
	 * points. Nobody else may put anything there.
	 */
	{
		file*media=NULL;
		if((r=file_open(root,&media,"media",FILE_READ))){
			RET(r);
		}
		r=file_chown(media,AUX_ACCOUNT_STORAGED_UID,AUX_GROUP_STORAGED_GID);
		file_unref(media);
		if(r)RET(r);
	}
	CHKRET(file_open(root,&mount,"kifs",FILE_READ));
	r=filesystem_mount_ex(mount,"kifs","kifs",NULL,MS_RDONLY,NULL,NULL);
	file_unref(mount);
	if(r)return r;
	for(size_t i=1;i<nodes_count();i++){
		if(!(node=node_at(i))||node_seen_before(i,node->path))continue;
		if((r=root_alias(root,node))){
			log_error("cannot create the root alias for %s: %s",
				node->path,strerror(r));
			return r;
		}
	}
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
