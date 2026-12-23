/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_LIBBCDEDIT_HIVE_REPLACE_H
#define AUXILIARYOS_USER_LIBBCDEDIT_HIVE_REPLACE_H

#include"../file-stamp.h"
#include<errno.h>
#include<fcntl.h>
#include<hivex.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/file.h>
#include<sys/stat.h>
#include<unistd.h>

static inline char*hive_resolve_path(const char*path){
	char*link=malloc(4096),*result=strdup(path);
	if(!link||!result){free(link),free(result);return NULL;}
	for(unsigned depth=0;result&&depth<40;depth++){
		struct stat status;
		ssize_t length;
		char*slash,*next;
		if(lstat(result,&status)<0||!S_ISLNK(status.st_mode)){
			free(link);return result;
		}
		length=readlink(result,link,4095);
		if(length<0||length>=4095){
			free(link),free(result);return errno=EINVAL,NULL;
		}
		link[length]=0;
		if(link[0]=='/')next=strdup(link);
		else if((slash=strrchr(result,'/'))){
			if(slash==result)next=asprintf(&next,"/%s",link)<0?NULL:next;
			else if(asprintf(&next,"%.*s/%s",(int)(slash-result),result,link)<0)next=NULL;
		}else if(asprintf(&next,"%s",link)<0)next=NULL;
		free(result),result=next;
	}
	free(link),free(result),errno=ELOOP;
	return NULL;
}

/* The directory which names path, to be flushed after a rename into it. */
static inline int hive_open_parent(const char*path){
	const char*slash=strrchr(path,'/');
	char*directory;
	int descriptor,saved;
	if(!slash)directory=strdup(".");
	else directory=strndup(path,slash==path?1:(size_t)(slash-path));
	if(!directory)return -1;
	descriptor=open(directory,O_RDONLY|O_DIRECTORY);
	saved=errno,free(directory),errno=saved;
	return descriptor;
}

/*
 * Replace the file behind path with the hive, so that a power cut leaves either
 * the old or the new file complete. stamp names the file as it was read; the
 * replacement is refused with ESTALE when it has changed since, and stamp names
 * the new file afterwards. Savers using this function take turns by locking the
 * file; anyone else can still write between the check and the rename.
 *
 * Returns 0, or -1 with the old file kept, or 1 when only the directory flush
 * failed: the complete new file is in place, but its name may not be durable.
 */
static inline int hive_replace_file(
	hive_h*hive,const char*path,char*stamp,size_t stamp_size
){
	char*temp=NULL,*resolved;
	char current[USER_FILE_STAMP_MAX];
	struct stat status,written;
	int descriptor=-1,directory=-1,lock=-1,result=-1,saved;
	bool created=false;
	if(!(resolved=hive_resolve_path(path)))return -1;
	if(stat(resolved,&status)<0)goto done;
	if(asprintf(&temp,"%s.tmp.XXXXXX",resolved)<0){temp=NULL;goto done;}
	if((descriptor=mkstemp(temp))<0)goto done;
	created=true;
	if(hivex_commit(hive,temp,0)<0||fstat(descriptor,&written)<0)goto done;
	/* Change only what differs: FAT has one owner and mode and cannot set them. */
	if((written.st_uid!=status.st_uid||written.st_gid!=status.st_gid)&&
		(fchown(descriptor,status.st_uid,status.st_gid)<0||fstat(descriptor,&written)<0))goto done;
	if(((written.st_mode^status.st_mode)&07777)&&
		fchmod(descriptor,status.st_mode&07777)<0)goto done;
	if(fsync(descriptor)<0||(directory=hive_open_parent(resolved))<0)goto done;
	if((lock=open(resolved,O_RDONLY|O_CLOEXEC))<0)goto done;
	/* Without locks the stamp alone decides; a held lock still refuses. */
	if(flock(lock,LOCK_EX|LOCK_NB)<0&&errno!=EOPNOTSUPP&&errno!=ENOLCK&&errno!=ENOSYS)
		goto done;
	if(user_file_stamp(resolved,current,sizeof(current))<0)goto done;
	if(strcmp(current,stamp)){errno=ESTALE;goto done;}
	if(rename(temp,resolved)<0)goto done;
	created=false;
	/* A stamp which cannot be taken refuses the next save. */
	result=fsync(directory)<0?1:0;
	saved=errno;
	if(user_file_stamp(resolved,stamp,stamp_size)<0)stamp[0]=0;
	errno=saved;
done:
	saved=errno;
	if(lock>=0)close(lock);
	if(descriptor>=0)close(descriptor);
	if(directory>=0)close(directory);
	if(created)unlink(temp);
	free(temp),free(resolved);
	errno=saved;
	return result;
}

#endif
