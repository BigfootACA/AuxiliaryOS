/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bugreport-file.h"
#include<errno.h>
#include<fcntl.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

int bugreport_open_temp(int dirfd,const char*name){
	return openat(dirfd,name,
		O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
}

static int open_parent(const char*path,char**copy,char**name){
	char *part,*slash;
	int dirfd=-1,next;
	size_t length;
	*copy=NULL;
	*name=NULL;
	if(!path||!*path){errno=EINVAL;return -1;}
	length=strlen(path);
	if(path[length-1]=='/'){errno=EINVAL;return -1;}
	if(!(*copy=strdup(path)))return -1;
	part=*copy;
	if(*part=='/'){
		while(*part=='/')part++;
		dirfd=open("/",O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
	}else dirfd=open(".",O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
	if(dirfd<0)goto fail;
	for(;;){
		slash=strchr(part,'/');
		if(slash)*slash='\0';
		if(!*part||!strcmp(part,"..")){errno=EINVAL;goto fail;}
		if(!strcmp(part,".")){
			if(!slash){errno=EINVAL;goto fail;}
			part=slash+1;
			while(*part=='/')part++;
			if(!*part){errno=EINVAL;goto fail;}
			continue;
		}
		if(!slash){
			*name=part;
			return dirfd;
		}
		if((next=openat(dirfd,part,
		   O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC))<0)goto fail;
		close(dirfd);
		dirfd=next;
		part=slash+1;
		while(*part=='/')part++;
		if(!*part){errno=EINVAL;goto fail;}
	}
fail:
	if(dirfd>=0)close(dirfd);
	free(*copy);
	*copy=NULL;
	return -1;
}

int bugreport_open_output(const char*path){
	char *copy,*name;
	int dirfd,fd=-1,saved;
	if((dirfd=open_parent(path,&copy,&name))<0)return -1;
	fd=openat(dirfd,name,
		O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
	if(fd>=0&&fchmod(fd,0600)<0){
		saved=errno;
		unlinkat(dirfd,name,0);
		close(fd);
		fd=-1;
		errno=saved;
	}
	close(dirfd);
	free(copy);
	return fd;
}

int bugreport_unlink_output(const char*path){
	char *copy,*name;
	int dirfd,result;
	if((dirfd=open_parent(path,&copy,&name))<0)return -1;
	result=unlinkat(dirfd,name,0);
	close(dirfd);
	free(copy);
	return result;
}

int bugreport_create_default_output(char**path){
	char name[]="/tmp/bugreport-XXXXXX";
	int fd,saved;
	if(!path){errno=EINVAL;return -1;}
	*path=NULL;
	if((fd=mkostemp(name,O_CLOEXEC))<0)return -1;
	if(fchmod(fd,0600)<0){
		saved=errno;
		close(fd);
		unlink(name);
		errno=saved;
		return -1;
	}
	if(!(*path=strdup(name))){
		saved=errno;
		close(fd);
		unlink(name);
		errno=saved;
		return -1;
	}
	return fd;
}
