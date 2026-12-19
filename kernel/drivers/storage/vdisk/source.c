/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "vdisk-source"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<kernel/core/log.h>
#include<kernel/storage/block.h>
#include<kernel/fs/filesystem.h>
#include"vdisk-private.h"

#ifdef CONFIG_FULL_SELFTEST
static unsigned long vdisk_block_parent_opens;

size_t vdisk_source_test_block_parent_opens(void){
	return __atomic_load_n(&vdisk_block_parent_opens,__ATOMIC_ACQUIRE);
}
#endif

static bool file_source_type(file*fo){
	return fo&&(fo->type==FILE_NORMAL||fo->type==FILE_BLOCK);
}

int vdisk_source_open_file(file*fo,bool writable,vdisk_source**out){
	vdisk_source*src;
	uint64_t size=0;
	int r;
	if(!fo||!out)return EINVAL;
	*out=NULL;
	if(!file_source_type(fo))return EINVAL;
	if(!(fo->flags&FILE_READ))return EACCES;
	if(writable){
		if(fo->type==FILE_NORMAL&&(file_mount_flags(fo)&MS_RDONLY))return EROFS;
		if(!(fo->flags&FILE_WRITE))return EACCES;
	}
	if((r=file_get_size64(fo,&size)))return r;
	if(!(src=zalloc(sizeof(*src))))return ENOMEM;
	src->file=file_ref(fo);
	src->size=size;
	src->writable=writable&&(fo->flags&FILE_WRITE);
	src->block=fo->type==FILE_BLOCK;
	src->rdev=fo->rdev;
	src->fs_dev=fo->fs?fo->fs->dev:0;
	src->ino=fo->ino;
	src->mount_id=fo->mount_id;
	strlcpy(src->name,fo->name,sizeof(src->name));
	if(!file_get_path(fo,src->path,sizeof(src->path)))src->path[0]=0;
	*out=src;
	return 0;
}

void vdisk_source_close(vdisk_source*source){
	if(!source)return;
	if(source->file)file_unref(source->file);
	free(source);
}

uint64_t vdisk_source_size(vdisk_source*source){
	return source?source->size:0;
}

bool vdisk_source_writable(vdisk_source*source){
	return source&&source->writable;
}

const char*vdisk_source_path(vdisk_source*source){
	return source?source->path:NULL;
}

int vdisk_source_read(vdisk_source*source,uint64_t offset,void*buff,
	size_t length){
	if(!source||(!buff&&length))return EINVAL;
	if(!length)return 0;
	if(offset>source->size||length>source->size-offset)return EUCLEAN;
	if(offset>INT64_MAX)return EOVERFLOW;
	return file_pread(source->file,(off_t)offset,buff,length);
}

int vdisk_source_write(vdisk_source*source,uint64_t offset,const void*buff,
	size_t length){
	if(!source||(!buff&&length))return EINVAL;
	if(!source->writable)return EROFS;
	if(!length)return 0;
	if(offset>source->size||length>source->size-offset)return EIO;
	if(offset>INT64_MAX)return EOVERFLOW;
	return file_pwrite(source->file,(off_t)offset,buff,length);
}

int vdisk_source_flush(vdisk_source*source){
	if(!source)return EINVAL;
	if(!source->writable)return 0;
	return file_sync(source->file);
}

bool vdisk_source_same(const vdisk_source*a,const vdisk_source*b){
	if(!a||!b)return false;
	if(a->block!=b->block)return false;
	if(a->block)return a->rdev==b->rdev;
	if(a->fs_dev&&b->fs_dev&&a->fs_dev==b->fs_dev&&
	   a->ino&&a->ino==b->ino)return true;
	return a->path[0]&&b->path[0]&&!strcmp(a->path,b->path);
}

static bool path_has_dotdot(const char*path){
	const char*p=path;
	while(p&&*p){
		while(*p=='/')p++;
		if(!*p)break;
		const char*sep=strchrnul(p,'/');
		size_t n=(size_t)(sep-p);
		if(n==2&&p[0]=='.'&&p[1]=='.')return true;
		p=sep;
	}
	return false;
}

int vdisk_source_open_relative(vdisk_source*base,const char*path,
	bool writable,vdisk_source**out){
	file*dir=NULL,*cur=NULL,*next=NULL,*opened=NULL;
	char*pending=NULL,*link=NULL,*joined=NULL,*comp=NULL;
	unsigned links=0;
	int r;
	if(!base||!path||!out)return EINVAL;
	*out=NULL;
	if(!path[0]||strlen(path)>=FILE_PATH_MAX||path[0]=='/'||
	   path_has_dotdot(path))return EINVAL;
	if(!base->file||!(dir=base->file->parent)||dir->type!=FILE_FOLDER)
		return EINVAL;
	pending=malloc(FILE_PATH_MAX);
	link=malloc(FILE_PATH_MAX);
	joined=malloc(FILE_PATH_MAX);
	comp=malloc(FILE_NAME_MAX);
	if(!pending||!link||!joined||!comp){r=ENOMEM;goto out;}
	strlcpy(pending,path,FILE_PATH_MAX);
	cur=file_ref(dir);
	for(;;){
		char*p=pending,*sep;
		const char*rest;
		size_t n;
		while(*p=='/')p++;
		if(!*p){r=EINVAL;goto out;}
		sep=strchrnul(p,'/');
		n=(size_t)(sep-p);
		if(n>=FILE_NAME_MAX){r=EINVAL;goto out;}
		memcpy(comp,p,n);comp[n]=0;
		rest=sep;
		while(*rest=='/')rest++;
		if(!strcmp(comp,"..")){r=EINVAL;goto out;}
		if(!strcmp(comp,".")){
			if(!*rest){r=EINVAL;goto out;}
			strlcpy(pending,rest,FILE_PATH_MAX);
			continue;
		}
		if((r=file_lookup(cur,&next,comp,
		   FILE_PATH|FILE_NOFOLLOW|FILE_PRIVATE)))goto out;
		if(next->type==FILE_SYMLINK){
			size_t used=0;
			if(links++>=16){r=EINVAL;goto out;}
			if((r=file_readlink(next,link,FILE_PATH_MAX,&used))||
			   !used||used>=FILE_PATH_MAX||link[0]=='/'){
				r=EINVAL;goto out;
			}
			link[used]=0;
			if(path_has_dotdot(link)){r=EINVAL;goto out;}
			if(*rest){
				int wrote=snprintf(joined,FILE_PATH_MAX,"%s/%s",
					link,rest);
				if(wrote<0||(size_t)wrote>=FILE_PATH_MAX){
					r=EINVAL;goto out;
				}
			}else strlcpy(joined,link,FILE_PATH_MAX);
			strlcpy(pending,joined,FILE_PATH_MAX);
			file_unref(next);next=NULL;
			continue;
		}
		if(!*rest){
			if(next->type!=FILE_NORMAL){r=EINVAL;goto out;}
			file_unref(next);next=NULL;
			r=file_open(cur,&opened,comp,
				FILE_READ|FILE_NOFOLLOW|FILE_PRIVATE);
			if(r==ELOOP)r=EINVAL;
			if(r)goto out;
#ifdef CONFIG_FULL_SELFTEST
			if(opened->type==FILE_BLOCK)
				__atomic_add_fetch(&vdisk_block_parent_opens,1,
					__ATOMIC_ACQ_REL);
#endif
			break;
		}
		if(next->type!=FILE_FOLDER){r=EINVAL;goto out;}
		file_unref(cur);cur=next;next=NULL;
		strlcpy(pending,rest,FILE_PATH_MAX);
	}
	r=vdisk_source_open_file(opened,writable,out);
	if(!r&&(*out)->block){
		vdisk_source_close(*out);
		*out=NULL;
		r=EINVAL;
	}
out:
	if(opened)file_unref(opened);
	if(next)file_unref(next);
	if(cur)file_unref(cur);
	free(comp);free(joined);free(link);free(pending);
	return r;
}
