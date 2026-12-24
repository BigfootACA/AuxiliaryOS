/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"optical.h"
#include<kernel/task/perm.h>

#define OPTICAL_LOOKUP_DEPTH 64U
#define OPTICAL_LOOKUP_BYTES (256U*1024U*1024U)

static int optical_lookup_budget(file*parent){
	uint64_t total=0;
	for(file*current=parent;current&&current->fs==parent->fs;current=current->parent){
		optical_node*ancestor=current->userdata;
		if(!ancestor||ancestor->type!=FILE_FOLDER)continue;
		if(ancestor->inline_size>UINT64_MAX-total)return EFBIG;
		total+=ancestor->inline_size;
		if(ancestor->extent_capacity>(UINT64_MAX-total)/sizeof(*ancestor->extents))return EFBIG;
		total+=ancestor->extent_capacity*sizeof(*ancestor->extents);
		if(total>OPTICAL_LOOKUP_BYTES)return EFBIG;
	}
	return 0;
}

static void attach(file*handle,optical_node*node){
	handle->userdata=optical_node_get(node);
	if(node->type==FILE_NORMAL)handle->f_mapping=&node->mapping;
	handle->type=node->type;
	handle->mode=node->mode;
	handle->rdev=node->rdev;
	handle->ino=node->ino;
}

static bool optical_ancestor_cycle(file*parent,optical_node*node){
	if(!node||node->type!=FILE_FOLDER)return false;
	unsigned depth=0;
	for(file*current=parent;current&&current->fs==parent->fs;current=current->parent){
		if(++depth>OPTICAL_LOOKUP_DEPTH)return true;
		optical_node*ancestor=current->userdata;
		if(ancestor&&ancestor->super==node->super&&ancestor->type==FILE_FOLDER&&
			ancestor->location==node->location)return true;
	}
	return false;
}

static void optical_release_claim(optical_super*super){
	gendisk*disk=super->disk;
	if(!super->claim_held)return;
	if(super->exclusive||super->shared_range)
		blk_release_range(disk,super,0,disk->capacity);
	else if(disk->parent)blk_release_range(disk,super,0,disk->capacity);
	else blk_release_shared(disk);
}

int optical_lookup_check(file*parent,optical_node*node){
	int r=optical_lookup_budget(parent);
	if(r)return r;
	return optical_ancestor_cycle(parent,node)?ELOOP:0;
}

int optical_mount(filesystem*fs,file*root,const optical_format*format){
	return optical_mount_mode(fs,root,format,false);
}

int optical_mount_mode(filesystem*fs,file*root,const optical_format*format,bool exclusive){
	if(!fs||!root||!format)return EINVAL;
	optical_super*super=fs->userdata;
	if(super){
		int error=optical_check_media(super);
		if(error)return error;
		attach(root,super->root);
		return 0;
	}
	gendisk*disk=fs->source;
	if(!disk)return ENODEV;
	if(disk->capacity>UINT64_MAX/BLOCK_SECTOR_SIZE)return EOVERFLOW;
	if(!(super=zalloc(sizeof(*super))))return ENOMEM;
	super->disk=disk;
	super->bytes=disk->capacity*BLOCK_SECTOR_SIZE;
	super->generation=blk_disk_media_generation(disk);
	super->mount_options=fs->mount_options;
	super->format=format;
	super->exclusive=exclusive;
	super->claim_held=!fs->probe_only;
	int error=!super->claim_held?0:exclusive?blk_claim_range(disk,super,0,disk->capacity):
		disk->parent?blk_claim_range_shared(disk,super,0,disk->capacity):
		blk_claim_shared(disk);
	if(error){
		free(super);
		return error;
	}
	error=format->probe(super);
	if(!error)error=optical_check_media(super);
	if(!error&&(!super->root||super->root->type!=FILE_FOLDER||!super->block_size))error=EIO;
	if(error){
		optical_node_put(super->root);
		if(format->destroy)format->destroy(super);
		optical_release_claim(super);
		free(super);
		return error;
	}
	fs->dev=disk->dev;
	fs->mount_flags|=MS_NOSUID|MS_NODEV;
	if(!exclusive)fs->mount_flags|=MS_RDONLY;
	fs->userdata=super;
	attach(root,super->root);
	return 0;
}

int optical_umount(filesystem*fs){
	if(!fs)return EINVAL;
	optical_super*super=fs->userdata;
	if(!super)return 0;
	fs->userdata=NULL;
	optical_node_put(super->root);
	if(super->format->destroy)super->format->destroy(super);
	optical_release_claim(super);
	explicit_bzero(super,sizeof(*super));
	free(super);
	return 0;
}

int optical_close(file*handle){
	if(!handle)return EINVAL;
	optical_node_put(handle->userdata);
	handle->userdata=NULL;
	return 0;
}

int optical_open(file*parent,file**output,const char*name,file_flag flags){
	if(!parent||!output||!name||!parent->userdata)return EINVAL;
	*output=NULL;
	if(flags&FILE_WRITE)return EROFS;
	return optical_lookup(parent,parent->userdata,output,name);
}

int optical_lookup(file*parent,optical_node*directory,file**output,const char*name){
	if(directory->type!=FILE_FOLDER)return ENOTDIR;
	optical_super*super=directory->super;
	uint64_t cursor=0;
	optical_entry entry;
	int error;
	if((error=optical_lookup_budget(parent)))return error;
	while(!(error=super->format->next(directory,&cursor,&entry))){
		bool equal;
		if(super->format->name_equal)equal=super->format->name_equal(super,name,entry.name);
		else equal=super->format->case_insensitive?!strcasecmp(name,entry.name):!strcmp(name,entry.name);
		if(!equal)continue;
		optical_node*node=NULL;
		if(super->format->load_entry)error=super->format->load_entry(directory,entry.location,&node);
		else error=super->format->load(super,entry.location,&node);
		if(error)return error;
		if(optical_ancestor_cycle(parent,node)){
			optical_node_put(node);
			return ELOOP;
		}
		node->mapping.size=node->size;
		file*handle=file_new_child(parent,entry.name,node->type);
		if(!handle){
			optical_node_put(node);
			return ENOMEM;
		}
		attach(handle,node);
		optical_node_put(node);
		*output=handle;
		return 0;
	}
	return error;
}

int optical_readdir(file*handle,size_t index,char*name,size_t capacity,file_dirent_info*info){
	if(!handle||!handle->userdata||!name||!capacity)return EINVAL;
	optical_node*directory=handle->userdata;
	if(directory->type!=FILE_FOLDER)return ENOTDIR;
	uint64_t cursor=0;
	optical_entry entry;
	for(size_t ordinal=0;;ordinal++){
		memzero(&entry,sizeof(entry));
		int error=directory->super->format->next(directory,&cursor,&entry);
		if(error)return error;
		if(ordinal!=index)continue;
		if(strlen(entry.name)>=capacity)return ENAMETOOLONG;
		strlcpy(name,entry.name,capacity);
		info->ino=entry.ino?:entry.location+2;
		info->type=entry.type;
		return 0;
	}
}

int optical_file_read(
	file*handle,void*data,size_t length,size_t*done,off_t*pos
){
	if(!done)return EINVAL;
	*done=0;
	if(!handle||!handle->userdata)return EINVAL;
	off_t off=file_io_offset(handle,pos);
	if(off<0)return EINVAL;
	optical_node*node=handle->userdata;
	if(node->type==FILE_FOLDER)return EISDIR;
	if(node->type!=FILE_NORMAL)return EINVAL;
	int error=optical_cached_read(handle,(uint64_t)off,data,length,done);
	if(!error)file_io_advance(handle,pos,*done);
	return error;
}

int optical_file_size(file*handle,size_t*size){
	if(!handle||!handle->userdata||!size)return EINVAL;
	optical_node*node=handle->userdata;
	int error=optical_check_media(node->super);
	if(error)return error;
	if(node->size>SIZE_MAX)return EOVERFLOW;
	*size=(size_t)node->size;
	return 0;
}

int optical_times(file*handle,file_times*times){
	if(!handle||!handle->userdata||!times)return EINVAL;
	optical_node*node=handle->userdata;
	int error=optical_check_media(node->super);
	if(!error)*times=node->times;
	return error;
}

int optical_metadata(file*handle,file_metadata*metadata){
	if(!handle||!handle->userdata||!metadata)return EINVAL;
	optical_node*node=handle->userdata;
	int error=optical_check_media(node->super);
	if(error)return error;
	*metadata=(file_metadata){
		.fields=FILE_METADATA_ALL,
		.mode=node->mode&07777,
		.times=node->times,
		.birth=node->birth,
		.attributes=FILE_ATTRIBUTE_READ_ONLY,
		.allocated_size=node->allocated,
	};
	return 0;
}

int optical_get_perm(file*handle,file_perm*perm){
	if(!handle||!handle->userdata||!perm)return EINVAL;
	optical_node*node=handle->userdata;
	int error=optical_check_media(node->super);
	if(error)return error;
	*perm=(file_perm){
		.uid=node->owner_valid?node->uid:0,
		.gid=node->owner_valid?node->gid:0,
		.mode=node->mode&07777,
		.acl=perm_acl_get(node->access_acl),
	};
	return 0;
}

int optical_get_default_acl(file*handle,struct perm_acl**acl){
	if(!handle||!handle->userdata||!acl)return EINVAL;
	optical_node*node=handle->userdata;
	int error=optical_check_media(node->super);
	if(error)return error;
	*acl=perm_acl_get(node->default_acl);
	return 0;
}

int optical_readlink(file*handle,char*target,size_t capacity,size_t*used){
	if(!handle||!handle->userdata||!target||!used)return EINVAL;
	optical_node*node=handle->userdata;
	if(node->type!=FILE_SYMLINK||!node->link)return EINVAL;
	int error=optical_check_media(node->super);
	if(error)return error;
	*used=MIN(strlen(node->link),capacity);
	memcpy(target,node->link,*used);
	return 0;
}

int optical_statfs(filesystem*fs,struct statfs*stats){
	if(!fs||!fs->userdata||!stats)return EINVAL;
	optical_super*super=fs->userdata;
	int error=optical_check_media(super);
	if(error)return error;
	memzero(stats,sizeof(*stats));
	stats->f_type=fs->drv->sign;
	stats->f_bsize=super->block_size;
	stats->f_frsize=super->block_size;
	stats->f_blocks=super->blocks;
	stats->f_bfree=super->free_blocks;
	stats->f_bavail=super->free_blocks;
	stats->f_ffree=super->free_files;
	stats->f_namelen=FILE_NAME_MAX-1;
	stats->f_flags=ST_RDONLY;
	return 0;
}

int optical_label(filesystem*fs,char*label,size_t capacity){
	if(!fs||!fs->userdata||!label||!capacity)return EINVAL;
	optical_super*super=fs->userdata;
	int error=optical_check_media(super);
	if(error)return error;
	if(strlen(super->label)>=capacity)return ENAMETOOLONG;
	strlcpy(label,super->label,capacity);
	return 0;
}
