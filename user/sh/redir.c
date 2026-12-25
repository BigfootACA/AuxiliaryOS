/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

/* File descriptor redirection and PATH lookup. */
#include"sh.h"
#include<sys/mman.h>

static int redirect_dup(redir*entry,const char*word){
	int source;
	if(!strcmp(word,"-"))return close(entry->fd);
	source=atoi(word);
	return dup2(source,entry->fd);
}

static int redirect_file(redir*entry,const char*word){
	int flags,fd;
	if(entry->type==TOK_IN)flags=O_RDONLY;
	else{
		flags=O_WRONLY|O_CREAT;
		flags|=entry->type==TOK_APPEND?O_APPEND:O_TRUNC;
	}
	fd=open(word,flags,0666);
	if(fd<0){
		sh_fdprintf(2,"sh: %s: %s\n",word,strerror(errno));
		return -1;
	}
	if(dup2(fd,entry->fd)<0){
		close(fd);
		return -1;
	}
	if(fd!=entry->fd)close(fd);
	return 0;
}

static int redirect_heredoc(redir*entry){
	char*word=NULL;
	int error=0,fd=-1,result=-1;
	size_t length,written=0;
	word=entry->heredoc_quoted?strdup(entry->heredoc):
		sh_expand_heredoc(entry->heredoc);
	if(!word){
		errno=ENOMEM;
		goto done;
	}
	if((fd=memfd_create("sh-heredoc",MFD_CLOEXEC))<0)goto done;
	length=strlen(word);
	while(written<length){
		ssize_t count=write(fd,word+written,length-written);
		if(count<0&&errno==EINTR)continue;
		if(count<=0){
			if(!count)errno=EIO;
			goto done;
		}
		written+=(size_t)count;
	}
	if(lseek(fd,0,SEEK_SET)<0)goto done;
	if(fcntl(fd,F_SETFD,0)<0)goto done;
	if(fd!=entry->fd){
		if(dup2(fd,entry->fd)<0)goto done;
		close(fd);
	}
	fd=-1;
	result=0;
	done:
	error=errno;
	if(fd>=0)close(fd);
	free(word);
	if(result<0){
		sh_fdprintf(2,"sh: here-document: %s\n",strerror(error));
		errno=error;
	}
	return result;
}

int sh_apply_redirs(redir*redirs,int saved[10]){
	redir*entry;
	for(entry=redirs;entry;entry=entry->next){
		char*word;
		int result;
		if(entry->fd<0||entry->fd>=10)return -1;
		if(saved&&saved[entry->fd]==SH_FD_UNSAVED){
			saved[entry->fd]=dup(entry->fd);
			if(saved[entry->fd]<0){
				if(errno==EBADF)saved[entry->fd]=SH_FD_CLOSED;
				else{
					saved[entry->fd]=SH_FD_SAVE_FAILED;
					return -1;
				}
			}
		}
		if(entry->heredoc)result=redirect_heredoc(entry);
		else{
			word=sh_expand_word(entry->word);
			if(!word)return -1;
			if(entry->type==TOK_DUPIN||entry->type==TOK_DUPOUT)
				result=redirect_dup(entry,word);
			else result=redirect_file(entry,word);
			free(word);
		}
		if(result<0)return -1;
	}
	return 0;
}

void sh_restore_redirs(int saved[10]){
	int fd;
	for(fd=0;fd<10;fd++)if(saved[fd]!=SH_FD_UNSAVED&&
		saved[fd]!=SH_FD_SAVE_FAILED
	){
		if(saved[fd]>=0){
			dup2(saved[fd],fd);
			close(saved[fd]);
		}else close(fd);
	}
}

int sh_exec_external(const char*file,char*const argv[],char*const env[]){
	char path[1024];
	const char*part;
	const char*end;
	size_t length;
	int error=ENOENT;
	if(strchr(file,'/'))return execve(file,argv,env);
	part=sh_get_var("PATH");
	if(!*part)part="/bin:/sbin";
	while(true){
		end=strchrnul(part,':');
		length=(size_t)(end-part);
		if(length==0){
			part=".";
			length=1;
		}
		if(length+strlen(file)+2<sizeof(path)){
			memcpy(path,part,length);
			path[length]='/';
			strlcpy(path+length+1,file,sizeof(path)-length-1);
			execve(path,argv,env);
			if(errno!=ENOENT&&errno!=ENOTDIR)error=errno;
		}
		if(!*end)break;
		part=end+1;
	}
	errno=error;
	return -1;
}
