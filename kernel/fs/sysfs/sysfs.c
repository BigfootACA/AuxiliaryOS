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
#include"sysfs-private.h"
#include<stdlib.h>
#include<limits.h>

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
	// where cgroup2 is mounted
	{"/fs/cgroup",FILE_FOLDER,SYSFS_DIR_MODE},
	{"/kernel",FILE_FOLDER,SYSFS_DIR_MODE},
	{"/module",FILE_FOLDER,SYSFS_DIR_MODE},
	{"/power",FILE_FOLDER,SYSFS_DIR_MODE},
};

static const sysfs_node*sysfs_node_by_path(const char*path){
	for(size_t i=0;i<ARRAYLEN(sysfs_nodes);i++)
		if(!strcmp(sysfs_nodes[i].path,path))return &sysfs_nodes[i];
	return NULL;
}

int sysfs_register_attribute(const sysfs_attribute*attribute){
	if(!attribute||!attribute->path||
		(!attribute->read&&!attribute->symlink_target))return EINVAL;
	if(attribute->read&&attribute->symlink_target)return EINVAL;
	if(attribute->symlink_target&&(!attribute->symlink_target[0]||attribute->write))
		return EINVAL;
	const char*path=attribute->path;
	size_t length=strnlen(path,FILE_PATH_MAX);
	if(length>=FILE_PATH_MAX)return ENAMETOOLONG;
	if(!length||path[0]!='/'||path[length-1]=='/')return EINVAL;
	if(strstr(path,"//"))return EINVAL;
	const char*slash=strrchr(path,'/');
	if(!strcmp(slash+1,".")||!strcmp(slash+1,".."))return EINVAL;
	if(strlen(slash+1)>=FILE_NAME_MAX)return ENAMETOOLONG;
	if(attribute->symlink_target){
		if(attribute->mode&~0777U)return EINVAL;
	}else if(attribute->mode&~(attribute->write?0664U:0444U))return EINVAL;
	if(sysfs_node_by_path(path))return EEXIST;
	char*parent=strdup(path);
	if(!parent)return ENOMEM;
	const sysfs_node *directory = NULL;
	/* Missing intermediate directories exist implicitly below a static one. */
	for (char *cut = strrchr(parent, '/'); cut && !directory; cut = strrchr(parent, '/')) {
		parent[cut == parent ? 1 : (size_t)(cut - parent)] = 0;
		directory = sysfs_node_by_path(parent);
		if (cut == parent)
			break;
	}
	free(parent);
	if(!directory||directory->type!=FILE_FOLDER)return ENOENT;
	/* Top-level directories are fixed; only their subtrees may grow. */
	if (directory == sysfs_nodes && strchr(path + 1, '/'))
		return ENOENT;
	return sysfs_attribute_publish(attribute);
}

/* Dynamic directory nodes are heap copies outside the static table. */
struct sysfs_dynamic_node {
	sysfs_node node;
	char path[];
};

static bool sysfs_static_node(const sysfs_node *node)
{
	return node >= sysfs_nodes && node < sysfs_nodes + ARRAYLEN(sysfs_nodes);
}

static uint64_t sysfs_path_ino(const char *path)
{
	uint64_t hash = 0xcbf29ce484222325ULL;

	while (*path)
		hash = (hash ^ (uint8_t)*path++) * 0x100000001b3ULL;
	return hash | (1ULL << 63);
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
	fo->private=NULL;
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

static int sysfs_open_dynamic(file *parent, file **out, const char *name, const char *path)
{
	size_t length = strlen(path) + 1;
	struct sysfs_dynamic_node *dynamic = malloc(sizeof(*dynamic) + length);
	file *fo;

	if (!dynamic)
		return ENOMEM;
	memcpy(dynamic->path, path, length);
	dynamic->node = (sysfs_node) {
		.path = dynamic->path, .type = FILE_FOLDER, .mode = SYSFS_DIR_MODE,
	};
	fo = file_new_child(parent, name, FILE_FOLDER);
	if (!fo) {
		free(dynamic);
		return ENOMEM;
	}
	fo->userdata = &dynamic->node;
	fo->private = NULL;
	fo->type = FILE_FOLDER;
	fo->mode = SYSFS_DIR_MODE;
	fo->ino = sysfs_path_ino(path);
	*out = fo;
	return 0;
}

static int sysfs_open(file*parent,file**out,const char*name,file_flag flag){
	const sysfs_node*parent_node,*node;
	const sysfs_attribute*value=NULL;
	sysfs_attribute_entry*attribute=NULL;
	char path[FILE_PATH_MAX];
	file*fo;
	int error;
	if(unlikely(!parent||!out||!name))RET(EINVAL);
	if(unlikely(flag&FILE_CREATE))RET(EROFS);
	if(unlikely(!(parent_node=parent->userdata)))RET(EBADF);
	if(unlikely(parent_node->type!=FILE_FOLDER))RET(ENOTDIR);
	CHKRET(sysfs_build_path(parent_node,name,path,sizeof(path)));
	node=sysfs_node_by_path(path);
	if (!node) {
		error = sysfs_attribute_acquire(path, &attribute);

		if (error == ENOENT && sysfs_attribute_directory(path))
			return sysfs_open_dynamic(parent, out, name, path);
		if (error)
			return error;
		if ((error=sysfs_attribute_hold(attribute,&value))!=0) {
			sysfs_attribute_release(attribute);
			return error;
		}
	}
	if ((flag & FILE_WRITE) && (!attribute || !value->write)) {
		if(attribute)sysfs_attribute_drop(attribute);
		sysfs_attribute_release(attribute);
		return EACCES;
	}
	fo=file_new_child(parent,name,node?node->type:FILE_NORMAL);
	if(!fo){
		if(attribute)sysfs_attribute_drop(attribute);
		sysfs_attribute_release(attribute);
		RET(ENOMEM);
	}
	if(node)sysfs_attach(fo,node);
	else{
		fo->private=attribute;
		fo->userdata=NULL;
		fo->type=value->symlink_target?FILE_SYMLINK:FILE_NORMAL;
		fo->mode=value->symlink_target?0777:(value->mode?:0444);
		fo->ino=(uint64_t)(uintptr_t)value;
		sysfs_attribute_drop(attribute);
	}
	*out=fo;
	return 0;
}

static int sysfs_close(file*fo){
	if(unlikely(!fo))RET(EINVAL);
	sysfs_attribute_release(fo->private);
	if (fo->userdata && !sysfs_static_node(fo->userdata))
		free(container_of(fo->userdata, struct sysfs_dynamic_node, node));
	fo->private=NULL;
	fo->userdata=NULL;
	return 0;
}

static int sysfs_readdir(file*fo,size_t index,char*name,size_t len,file_dirent_info*info){
	const sysfs_node*parent,*node;
	const char*child;
	size_t count=0;
	int r;
	if(unlikely(!fo||!name||!len))RET(EINVAL);
	if(unlikely(!(parent=fo->userdata)))RET(EBADF);
	if(unlikely(parent->type!=FILE_FOLDER))RET(ENOTDIR);
	for(size_t i=0;i<ARRAYLEN(sysfs_nodes);i++){
		node=&sysfs_nodes[i];
		if(!sysfs_is_direct_child(parent->path,node->path))continue;
		if(count++!=index)continue;
		child=strrchr(node->path,'/')+1;
		if(unlikely(strlcpy(name,child,len)>=len))RET(ENAMETOOLONG);
		info->ino=(uint64_t)(node-sysfs_nodes)+1;
		info->type=file_type_to_dtype(node->type);
		return 0;
	}
	r=sysfs_attribute_child(parent->path,index-count,name,len,info);
	if(!r&&info->type==FILE_DT_DIR){
		char path[FILE_PATH_MAX];
		if((r=sysfs_build_path(parent,name,path,sizeof(path))))return r;
		node=sysfs_node_by_path(path);
		if(node){
			info->ino=(uint64_t)(node-sysfs_nodes)+1;
			info->type=file_type_to_dtype(node->type);
		}else info->ino=sysfs_path_ino(path);
	}
	return r;
}

static int sysfs_get_size(file*fo,size_t*size){
	const sysfs_attribute*attribute;
	int r;
	if(unlikely(!fo||!size))RET(EINVAL);
	if(fo->private){
		if((r=sysfs_attribute_hold(fo->private,&attribute)))return r;
		if(attribute->symlink_target)
			*size=strlen(attribute->symlink_target);
		else{
			*size=0;
			if(attribute->get_size)r=attribute->get_size(attribute->context,size);
			else r=0;
		}
		sysfs_attribute_drop(fo->private);
		return r;
	}
	if(unlikely(!fo->userdata))RET(EBADF);
	*size=0;
	return 0;
}

static int sysfs_read(
	file*fo,void*buffer,size_t length,size_t*done,off_t*pos
){
	const sysfs_attribute*attribute;
	size_t copied=0;
	off_t off=file_io_offset(fo,pos);
	int error;
	if(!fo||(!buffer&&length)||!done)return EINVAL;
	*done=0;
	if(fo->type==FILE_FOLDER)return EISDIR;
	if(!fo->private)return EBADF;
	if(off<0)return EINVAL;
	if(!length)return 0;
	if((error=sysfs_attribute_hold(fo->private,&attribute)))return error;
	if(!attribute->read)error=EINVAL;
	else error=attribute->read(attribute->context,(uint64_t)off,buffer,length,&copied);
	sysfs_attribute_drop(fo->private);
	if(error)return copied?EIO:error;
	if(copied>length||copied>(uint64_t)INT64_MAX-(uint64_t)off)return EOVERFLOW;
	if(!error){
		file_io_advance(fo,pos,copied);
		*done=copied;
	}
	return error;
}

static int sysfs_readlink(file*fo,char*target,size_t length,size_t*used){
	const sysfs_attribute*attribute;
	size_t copy;
	int error;
	if(!fo||!target||!length||!used)return EINVAL;
	*used=0;
	if(!fo->private)return EBADF;
	if((error=sysfs_attribute_hold(fo->private,&attribute)))return error;
	if(!attribute->symlink_target)error=EINVAL;
	else{
		copy=MIN(length,strlen(attribute->symlink_target));
		memcpy(target,attribute->symlink_target,copy);
		*used=copy;
	}
	sysfs_attribute_drop(fo->private);
	return error;
}

static int sysfs_write(
	file*fo,const void*buffer,size_t length,size_t*done,off_t*pos
){
	const sysfs_attribute*attribute;
	int error;
	(void)pos;
	if(!fo||!buffer||!length||!done)return EINVAL;
	*done=0;
	if(fo->type==FILE_FOLDER)return EISDIR;
	if(!fo->private)return EBADF;
	if((error=sysfs_attribute_hold(fo->private,&attribute)))return error;
	if(!attribute->write)error=EACCES;
	else error=attribute->write(attribute->context,buffer,length);
	sysfs_attribute_drop(fo->private);
	if(!error)*done=length;
	return error;
}

/* Shell redirection opens with O_TRUNC; as on Linux, an attribute has no length to cut. */
static int sysfs_truncate(file*fo,uint64_t size){
	const sysfs_attribute*attribute;
	int error;
	(void)size;
	if(!fo)return EINVAL;
	if(fo->type==FILE_FOLDER)return EISDIR;
	if(!fo->private)return EACCES;
	if((error=sysfs_attribute_hold(fo->private,&attribute)))return error;
	error=attribute->write?0:EACCES;
	sysfs_attribute_drop(fo->private);
	return error;
}

static int sysfs_statfs(filesystem*fs,struct statfs*st){
	(void)fs;
	if(unlikely(!st))RET(EINVAL);
	st->f_type=SYSFS_MAGIC;
	st->f_bsize=PAGE_SIZE;
	st->f_frsize=PAGE_SIZE;
	st->f_files=ARRAYLEN(sysfs_nodes)+sysfs_attribute_count();
	st->f_namelen=FILE_NAME_MAX-1;
	return 0;
}

static int sysfs_get_perm(file*fo,file_perm*perm){
	const sysfs_attribute*attribute;
	if(!fo||!perm)return EINVAL;
	if(!fo->private){
		perm->uid=0;
		perm->gid=0;
		perm->mode=fo->mode&07777;
		return 0;
	}
	if(sysfs_attribute_hold(fo->private,&attribute))return ENODEV;
	perm->uid=0;
	perm->gid=attribute->gid;
	perm->mode=attribute->mode&07777;
	sysfs_attribute_drop(fo->private);
	return 0;
}

static fs_driver sysfs_driver={
	.name="sysfs",
	.sign=SYSFS_MAGIC,
	.fs_mount=sysfs_mount,
	.fs_statfs=sysfs_statfs,
	.fs_get_perm=sysfs_get_perm,
	.fs_open=sysfs_open,
	.fs_close=sysfs_close,
	.fs_read=sysfs_read,
	.fs_readlink=sysfs_readlink,
	.fs_write=sysfs_write,
	.fs_truncate=sysfs_truncate,
	.fs_readdir=sysfs_readdir,
	.fs_get_size=sysfs_get_size,
};
REGISTER_FILESYSTEM_DRIVER(sysfs_driver);

int sysfs_init(void){
	file*at=NULL;
	filesystem*mounted;
	int r;
	if((r=filesystem_lookup_mount_checked("/sys",&mounted))!=0)return r;
	if(mounted){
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
		MS_NOSUID|MS_NODEV|MS_NOEXEC,NULL,NULL
	);
	file_unref(at);
	if(unlikely(r!=0))return r;
	log_info("mounted Linux-compatible sysfs at /sys");
	return 0;
}
