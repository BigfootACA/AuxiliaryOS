/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"zipfs.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/task/perm.h>
#include"zipfs-name.h"

int zipfs_open_entry(zipfs_state*state,zipfs_node*node,zip_file_t**out){
	zip_file_t*file;
	zip_error_t*error;
	if(unlikely(!state||!node||!out))RET(EINVAL);
	*out=NULL;
	if(unlikely(node->type==FILE_FOLDER))RET(EISDIR);
	if(unlikely(node->index==UINT64_MAX))RET(EIO);
	if(unlikely(node->encryption!=ZIP_EM_NONE))RET(ENOKEY);
	if(unlikely(node->method!=ZIP_CM_STORE&&(!state->strict||node->method!=ZIP_CM_DEFLATE)))RET(ENOTSUP);
	if(!(file=zip_fopen_index(state->archive,node->index,0)))
		return zipfs_error(NULL,zip_error_code_zip(zip_get_error(state->archive)),
			zip_error_code_system(zip_get_error(state->archive)));
	if(zip_file_is_seekable(file)<=0&&node->method!=ZIP_CM_DEFLATE){
		error=zip_file_get_error(file);
		int r=zipfs_error(file,zip_error_code_zip(error),zip_error_code_system(error));
		zip_fclose(file);
		return r==0?ENOTSUP:r;
	}
	*out=file;
	return 0;
}

static int zipfs_file_error(zip_file_t*file){
	zip_error_t*error=zip_file_get_error(file);
	return zipfs_error(file,zip_error_code_zip(error),zip_error_code_system(error));
}

static void zipfs_content_free(zipfs_content*content){
	for(size_t i=0;i<content->count;i++)free_page(content->pages[i]);
	free(content);
}

/* The last open to go takes the content with it. state->lock is held. */
static void zipfs_content_put(zipfs_node*node){
	if(--node->content->users)return;
	zipfs_content_free(node->content);
	node->content=NULL;
}

/* Decompress the whole entry for the opens that will share it. state->lock is held. */
static int zipfs_cache_entry(zipfs_handle*handle){
	zipfs_node*node=handle->node;
	zipfs_content*content;
	size_t used=0;
	if(unlikely(node->size>SIZE_MAX-PAGE_SIZE))RET(EFBIG);
	size_t count=((size_t)node->size+PAGE_SIZE-1U)/PAGE_SIZE;
	if(!(content=zalloc(sizeof(*content)+count*sizeof(content->pages[0]))))RET(ENOMEM);
	while(content->count<count){
		if(!(content->pages[content->count]=zipfs_page_new())){
			zipfs_content_free(content);
			RET(ENOMEM);
		}
		content->count++;
	}
	while(used<(size_t)node->size){
		size_t at=used%PAGE_SIZE,part=MIN((size_t)node->size-used,PAGE_SIZE-at);
		zip_int64_t got=zip_fread(handle->file,(uint8_t*)page_to_virt(content->pages[used/PAGE_SIZE])+at,part);
		if(got<=0){
			zipfs_content_free(content);
			RET(EIO);
		}
		used+=(size_t)got;
	}
	char extra;
	if(zip_fread(handle->file,&extra,1)!=0){
		zipfs_content_free(content);
		RET(EIO);
	}
	int r=zip_fclose(handle->file);
	handle->file=NULL;
	if(r){
		zipfs_content_free(content);
		RET(EIO);
	}
	content->users=1;
	node->content=handle->content=content;
	return 0;
}

static void zipfs_content_read(const zipfs_content*content,void*buffer,size_t offset,size_t length){
	while(length){
		size_t at=offset%PAGE_SIZE,part=MIN(length,PAGE_SIZE-at);
		memcpy(buffer,(const uint8_t*)page_to_virt(content->pages[offset/PAGE_SIZE])+at,part);
		buffer=(uint8_t*)buffer+part,offset+=part,length-=part;
	}
}

static int zipfs_open(file*parent,file**out,const char*name,file_flag flag){
	zipfs_state*state;
	zipfs_node*node;
	zipfs_handle*handle=NULL;
	file*child;
	int r;
	(void)flag;
	if(unlikely(!parent||!out||!name))RET(EINVAL);
	if(unlikely(!(state=zipfs_state_of(parent)))||unlikely(!(node=parent->userdata)))RET(EBADF);
	if(unlikely(node->type!=FILE_FOLDER))RET(ENOTDIR);
	if(unlikely(!(child=file_new_child(parent,name,FILE_NORMAL))))RET(ENOMEM);
	if(unlikely((r=mutex_lock(&state->lock))!=0)){
		file_unref(child);
		return r;
	}
	if((r=zipfs_state_check(state))!=0)goto fail;
	if(!(node=zipfs_child(node,name))){
		r=ENOENT;
		goto fail;
	}
	child->type=node->type,child->mode=node->mode,child->ino=node->ino;
	child->userdata=node;
	if(node->type==FILE_NORMAL){
		if(unlikely(!(handle=zalloc(sizeof(*handle))))){
			r=ENOMEM;
			goto fail;
		}
		handle->node=node,handle->seekable=true;
		if(node->content){
			handle->content=node->content;
			handle->content->users++;
		}else{
			if((r=zipfs_open_entry(state,node,&handle->file))!=0){
				free(handle);
				goto fail;
			}
			if(zip_file_is_seekable(handle->file)<=0&&(r=zipfs_cache_entry(handle))!=0){
				if(handle->file)zip_fclose(handle->file);
				free(handle);
				goto fail;
			}
		}
		child->private=handle;
	}
	mutex_unlock(&state->lock);
	*out=child;
	return 0;
fail:
	mutex_unlock(&state->lock);
	file_unref(child);
	return r;
}

static int zipfs_close(file*fo){
	zipfs_state*state;
	zipfs_handle*handle;
	int r=0,system_error=0,zip_error=0;
	if(!fo||!(handle=fo->private))return 0;
	if(unlikely(!(state=zipfs_state_of(fo)))){
		if(handle->file)zip_fclose(handle->file);
		free(handle);
		return EBADF;
	}
	mutex_lock_uninterruptible(&state->lock);
	if(handle->file){
		zip_error_t*error=zip_file_get_error(handle->file);
		zip_error=zip_error_code_zip(error);
		system_error=zip_error_code_system(error);
		r=zip_fclose(handle->file);
	}
	if(handle->content)zipfs_content_put(handle->node);
	mutex_unlock(&state->lock);
	free(handle);
	fo->private=NULL;
	return r?zipfs_error(NULL,zip_error,system_error):0;
}

static int zipfs_read(
	file*fo,void*buffer,size_t length,size_t*reads,off_t*pos
){
	zipfs_state*state;
	zipfs_handle*handle;
	zip_int64_t count,saved=0;
	off_t offset=0;
	int r,restore=0;
	if(unlikely(!fo||!buffer))RET(EINVAL);
	if(reads)*reads=0;
	if(unlikely(!(state=zipfs_state_of(fo))||!(handle=fo->private)||(!handle->file&&!handle->content)))RET(EBADF);
	if(unlikely((r=mutex_lock(&state->lock))!=0))return r;
	if((r=zipfs_state_check(state))!=0)goto done;
	if(pos){
		if(unlikely(*pos<0)){r=EINVAL;goto done;}
		offset=*pos;
	}
	if(handle->content){
		if(!pos)offset=handle->cache_pos;
		size_t left=offset<(off_t)handle->node->size?
			(size_t)handle->node->size-(size_t)offset:0;
		if(length>left)length=left;
		zipfs_content_read(handle->content,buffer,(size_t)offset,length);
		if(pos)*pos+=(off_t)length;
		else handle->cache_pos+=(off_t)length;
		if(reads)*reads=length;
		goto done;
	}
	if(unlikely(length>(size_t)ZIP_INT64_MAX))length=(size_t)ZIP_INT64_MAX;
	if(pos){
		if(unlikely(!handle->seekable)){r=ENOTSUP;goto done;}
		if((saved=zip_ftell(handle->file))<0){r=zipfs_file_error(handle->file);goto done;}
		if(saved!=(zip_int64_t)offset&&zip_fseek(handle->file,offset,SEEK_SET)!=0){
			r=zipfs_file_error(handle->file);
			goto done;
		}
	}
	if((count=zip_fread(handle->file,buffer,length))<0){
		r=zipfs_file_error(handle->file);
	}else{
		if(unlikely((zip_uint64_t)count>length))r=EIO;
		else{
			if(pos)*pos+=(off_t)count;
			if(reads)*reads=(size_t)count;
		}
	}
	if(pos&&zip_fseek(handle->file,saved,SEEK_SET)!=0)restore=zipfs_file_error(handle->file);
	if(!r&&restore)r=restore;
done:
	mutex_unlock(&state->lock);
	return r;
}

static int zipfs_set_pos(file*fo,off_t pos){
	zipfs_state*state;
	zipfs_handle*handle;
	int r;
	if(unlikely(!fo||pos<0))RET(EINVAL);
	if(unlikely(!(state=zipfs_state_of(fo))||!(handle=fo->private)||(!handle->file&&!handle->content)))RET(EBADF);
	if(unlikely((r=mutex_lock(&state->lock))!=0))return r;
	if((r=zipfs_state_check(state))!=0)goto done;
	if(handle->content)handle->cache_pos=pos;
	else if(!handle->seekable)r=ENOTSUP;
	else if(zip_fseek(handle->file,pos,SEEK_SET)!=0)r=zipfs_file_error(handle->file);
done:
	mutex_unlock(&state->lock);
	return r;
}

static int zipfs_get_pos(file*fo,off_t*pos){
	zipfs_state*state;
	zipfs_handle*handle;
	zip_int64_t offset;
	int r;
	if(unlikely(!fo||!pos))RET(EINVAL);
	if(unlikely(!(state=zipfs_state_of(fo))||!(handle=fo->private)||(!handle->file&&!handle->content)))RET(EBADF);
	if(unlikely((r=mutex_lock(&state->lock))!=0))return r;
	if((r=zipfs_state_check(state))!=0)goto done;
	if(handle->content)*pos=handle->cache_pos;
	else if(!handle->seekable)r=ENOTSUP;
	else if((offset=zip_ftell(handle->file))<0)r=zipfs_file_error(handle->file);
	else *pos=(off_t)offset;
done:
	mutex_unlock(&state->lock);
	return r;
}

static int zipfs_get_size(file*fo,size_t*size){
	zipfs_node*node;
	if(unlikely(!fo||!size))RET(EINVAL);
	if(unlikely(!(node=fo->userdata)))RET(EBADF);
	if(unlikely(node->size>SIZE_MAX))RET(EFBIG);
	*size=(size_t)node->size;
	return 0;
}

static int zipfs_permission(file*fo,const struct perm_cred*cred,uint32_t want){
	if(!fo)RET(EINVAL);
	file_perm perm;
	int r;
	if(!cred)RET(EINVAL);
	if(want&PERM_WRITE)RET(EROFS);
	if(want&(PERM_EXEC|PERM_RUN)){
		if(!cred->uid)return 0;
		if(fo->type!=FILE_FOLDER)return EROFS;
		zipfs_state*state=zipfs_state_of(fo);
		if((want&PERM_EXEC)&&(!state||!state->strict))return EROFS;
	}
	if((r=file_get_perm(fo,&perm)))return r;
	r=perm_check(cred,perm.uid,perm.gid,perm.mode,perm.acl,
		want&~(PERM_ACCESS|PERM_CHDIR));
	file_perm_fini(&perm);
	return r;
}

static int zipfs_get_times(file*fo,file_times*times){
	zipfs_node*node;
	if(unlikely(!fo||!times))RET(EINVAL);
	if(unlikely(!(node=fo->userdata)))RET(EBADF);
	memzero(times,sizeof(*times));
	times->access=node->mtime;
	times->modify=node->mtime;
	times->change=node->mtime;
	return 0;
}

static int zipfs_mount(filesystem*fs,file*root){
	const char*source=fs->source_name,*start=source,*end;
	char path[FILE_PATH_MAX];
	size_t length;
	bool strict=!strcmp(fs->drv->name,"pkgzip");
	if(!strncmp(source,"zip://[",7)){
		start=source+7;
		end=strchr(start,']');
		if(!end)return EINVAL;
		length=(size_t)(end-start);
	}else if(!strncmp(source,"pkgzip://[",10)){
		start=source+10;
		end=strchr(start,']');
		if(!end)return EINVAL;
		length=(size_t)(end-start);
	}else length=strlen(source);
	if(!length||length>=sizeof(path))return ENAMETOOLONG;
	memcpy(path,start,length);path[length]=0;
	return zipfs_mount_url_mode(fs,root,NULL,path,length,strict);
}

static int zipfs_mount_url_strict(filesystem*fs,file*root,file*backing,const char*description,size_t length){
	return zipfs_mount_url_mode(fs,root,backing,description,length,true);
}

static int zipfs_readdir(file*fo,size_t index,char*name,size_t length,file_dirent_info*info){
	zipfs_state*state;
	zipfs_node*node,*child;
	size_t at=0;
	int r;
	if(unlikely(!fo||!name||!length))RET(EINVAL);
	if(unlikely(!(state=zipfs_state_of(fo))||!(node=fo->userdata)))RET(EBADF);
	if(unlikely(node->type!=FILE_FOLDER))RET(ENOTDIR);
	if(unlikely((r=mutex_lock(&state->lock))!=0))return r;
	if((r=zipfs_state_check(state))!=0)goto done;
	for(child=node->children;child&&at<index;child=child->next)at++;
	if(!child)r=ENOENT;
	else{
		strlcpy(name,child->name,length);
		info->ino=child->ino;
		info->type=file_type_to_dtype(child->type);
	}
done:
	mutex_unlock(&state->lock);
	return r;
}

static int zipfs_readlink(file*fo,char*target,size_t length,size_t*used){
	zipfs_state*state;
	zipfs_node*node;
	zip_file_t*file=NULL;
	char*value;
	size_t at=0;
	int r;
	if(unlikely(!fo||!target||!length))RET(EINVAL);
	if(used)*used=0;
	if(unlikely(!(state=zipfs_state_of(fo))||!(node=fo->userdata)))RET(EBADF);
	if(unlikely(node->type!=FILE_SYMLINK))RET(EINVAL);
	if(unlikely(!(value=malloc(PATH_MAX))))RET(ENOMEM);
	if(unlikely((r=mutex_lock(&state->lock))!=0)){
		free(value);
		return r;
	}
	if((r=zipfs_state_check(state))!=0)goto done;
	if((r=zipfs_open_entry(state,node,&file))!=0)goto done;
	while(at<PATH_MAX){
		zip_int64_t count=zip_fread(file,value+at,PATH_MAX-at);
		if(count<0){
			r=zipfs_file_error(file);
			goto done;
		}
		if(!count)break;
		at+=(size_t)count;
	}
	if(unlikely(at==PATH_MAX)){
		char extra;
		zip_int64_t count=zip_fread(file,&extra,1);
		r=count<0?zipfs_file_error(file):ENAMETOOLONG;
		goto done;
	}
	if(unlikely(!at))r=EINVAL;
	else if(!zipfs_utf8_valid(value,at))r=EINVAL;
	else{
		size_t copy=MIN(length,at);
		for(size_t index=0;index<at;index++)if(!value[index]||(uint8_t)value[index]<' '||(uint8_t)value[index]==0x7fU){
			r=EINVAL;
			goto done;
		}
		memcpy(target,value,copy);
		if(used)*used=copy;
	}
done:
	if(file)zip_fclose(file);
	mutex_unlock(&state->lock);
	free(value);
	return r;
}

static fs_driver zipfs_driver={
	.name="zip",
	.fs_url_mount=zipfs_mount_url,
	.fs_mount=zipfs_mount,
	.fs_umount=zipfs_umount,
	.fs_open=zipfs_open,
	.fs_permission=zipfs_permission,
	.fs_close=zipfs_close,
	.fs_read=zipfs_read,
	.fs_readdir=zipfs_readdir,
	.fs_readlink=zipfs_readlink,
	.fs_set_pos=zipfs_set_pos,
	.fs_get_pos=zipfs_get_pos,
	.fs_get_size=zipfs_get_size,
	.fs_get_times=zipfs_get_times,
};

static fs_driver pkgzip_driver={
	.name="pkgzip",
	.fs_url_mount=zipfs_mount_url_strict,
	.fs_mount=zipfs_mount,
	.fs_umount=zipfs_umount,
	.fs_open=zipfs_open,
	.fs_permission=zipfs_permission,
	.fs_close=zipfs_close,
	.fs_read=zipfs_read,
	.fs_readdir=zipfs_readdir,
	.fs_readlink=zipfs_readlink,
	.fs_set_pos=zipfs_set_pos,
	.fs_get_pos=zipfs_get_pos,
	.fs_get_size=zipfs_get_size,
	.fs_get_times=zipfs_get_times,
};

REGISTER_FILESYSTEM_DRIVER(zipfs_driver);
REGISTER_FILESYSTEM_DRIVER(pkgzip_driver);
