/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"text-editor-private.h"
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/xattr.h>
#include<unistd.h>

#define EDITOR_LINKS_MAX 40

/* Too large for the stack. */
struct editor_paths{
	char target[GUI_TEXT_EDITOR_PATH_MAX];
	char scratch[GUI_TEXT_EDITOR_PATH_MAX+32U];
};

/* The file the path names at the end of its links, which need not exist. */
static int editor_follow(const char*path,struct editor_paths*paths){
	char*out=paths->target,*link=paths->scratch;
	size_t size=sizeof(paths->target);
	if(strlcpy(out,path,size)>=size){errno=ENAMETOOLONG;return -1;}
	for(int depth=0;depth<EDITOR_LINKS_MAX;depth++){
		ssize_t length=readlink(out,link,size-1U);
		char*slash;
		size_t keep;
		if(length<0)return errno==EINVAL||errno==ENOENT?0:-1;
		link[length]=0;
		slash=strrchr(out,'/');
		keep=link[0]!='/'&&slash?(size_t)(slash-out)+1U:0;
		if((size_t)length>=size-1U||keep+(size_t)length>=size){errno=ENAMETOOLONG;return -1;}
		memcpy(out+keep,link,(size_t)length+1U);
	}
	errno=ELOOP;
	return -1;
}

static int editor_write_all(int fd,const char*data,size_t length){
	size_t offset=0;
	while(offset<length){
		ssize_t count=write(fd,data+offset,length-offset);
		if(count<0&&errno==EINTR)continue;
		if(count<=0){
			if(!count)errno=EIO;
			return -1;
		}
		offset+=(size_t)count;
	}
	return 0;
}

static void editor_sync_directory(struct editor_paths*paths){
	char*directory=paths->scratch,*slash;
	int fd;
	strlcpy(directory,paths->target,sizeof(paths->scratch));
	slash=strrchr(directory,'/');
	if(!slash)strlcpy(directory,".",sizeof(paths->scratch));
	else slash[slash==directory?1:0]=0;
	if((fd=open(directory,O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)return;
	(void)fsync(fd);
	(void)close(fd);
}

/*
 * Writes over the old content. What grows is written first: without room for it
 * the file gets its old size back, and what is left to write has its room.
 */
static int editor_overwrite(const char*path,const char*data,size_t length){
	struct stat info;
	size_t old;
	int fd,saved=0;
	if((fd=open(path,O_WRONLY|O_CLOEXEC))<0)return -1;
	if(fstat(fd,&info)<0){
		saved=errno;
		(void)close(fd);
		errno=saved;
		return -1;
	}
	old=(size_t)info.st_size;
	if(length>old&&(lseek(fd,info.st_size,SEEK_SET)<0||
		editor_write_all(fd,data+old,length-old)<0||fsync(fd)<0)){
		saved=errno;
		(void)ftruncate(fd,info.st_size);
	}else if(lseek(fd,0,SEEK_SET)<0||editor_write_all(fd,data,length<old?length:old)<0||
		(length<old&&ftruncate(fd,(off_t)length)<0)||fsync(fd)<0)saved=errno;
	if(close(fd)<0&&!saved)saved=errno;
	if(saved){errno=saved;return -1;}
	return 0;
}

/*
 * Writes beside the target and renames over it. 0 is saved, 1 means only writing
 * in place can keep the file what it is, -1 failed with the old content whole.
 */
static int editor_replace(
	struct editor_paths*paths,const struct stat*old,const char*data,size_t length
){
	char*temporary=paths->scratch;
	int fd,saved=0;
	snprintf(temporary,sizeof(paths->scratch),"%s.%ld.tmp",paths->target,(long)getpid());
	if((fd=open(temporary,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,old?0600:0666))<0)return 1;
	if(old&&(fchown(fd,old->st_uid,old->st_gid)<0||fchmod(fd,old->st_mode&07777)<0)){
		(void)close(fd);
		(void)unlink(temporary);
		return 1;
	}
	if(editor_write_all(fd,data,length)<0||fsync(fd)<0)saved=errno;
	if(close(fd)<0&&!saved)saved=errno;
	if(saved){
		(void)unlink(temporary);
		errno=saved;
		return -1;
	}
	if(rename(temporary,paths->target)<0){
		(void)unlink(temporary);
		return 1;
	}
	editor_sync_directory(paths);
	return 0;
}

/* 0 is saved, 1 is for the backend: no regular file whose content could be lost. */
static int editor_save_target(
	const char*path,struct editor_paths*paths,const char*data,size_t length
){
	struct stat info;
	int result=1;
	if(editor_follow(path,paths)<0)return -1;
	if(stat(paths->target,&info)<0)
		return errno==ENOENT?editor_replace(paths,NULL,data,length):-1;
	if(!S_ISREG(info.st_mode))return 1;
	if(access(paths->target,W_OK)<0)return -1;
	/* A new inode would leave the other names and the attributes behind. */
	if(info.st_nlink<=1&&listxattr(paths->target,NULL,0)<=0)
		result=editor_replace(paths,&info,data,length);
	return result>0?editor_overwrite(paths->target,data,length):result;
}

int text_editor_atomic_save(
	void*opaque,const char*path,const char*data,size_t length
){
	struct editor_paths*paths;
	int result,saved;
	(void)opaque;
	if(!path||!path[0]||(!data&&length)){errno=EINVAL;return -1;}
	if(!(paths=malloc(sizeof(*paths))))return -1;
	result=editor_save_target(path,paths,data,length);
	saved=errno;
	free(paths);
	errno=saved;
	return result>0?gui_text_editor_posix_backend()->save(NULL,path,data,length):result;
}
