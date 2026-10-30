/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>
#include"network.h"

int net_read_regular(const char*path,void*buffer,size_t capacity,size_t*length){
	struct stat st;
	ssize_t got;
	int fd,r=0;
	if(length)*length=0;
	if((fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW))<0)return -1;
	if(fstat(fd,&st)<0||!S_ISREG(st.st_mode)||st.st_size<0||
	   (size_t)st.st_size>capacity){errno=E2BIG;r=-1;goto done;}
	got=read(fd,buffer,(size_t)st.st_size);
	if(got<0)r=-1;
	else if((off_t)got!=st.st_size){errno=EIO;r=-1;}
	else if(length)*length=(size_t)got;
done:{int saved=errno;close(fd);errno=saved;}return r;
}

static int fsync_directory(const char*path){
	char directory[NETD_PATH_MAX];
	char*slash;
	size_t length=strlcpy(directory,path,sizeof(directory));
	int fd,r;
	if(length>=sizeof(directory)){errno=ENAMETOOLONG;return -1;}
	slash=strrchr(directory,'/');
	if(!slash)strlcpy(directory,".",sizeof(directory));
	else if(slash==directory)slash[1]=0;
	else *slash=0;
	if((fd=open(directory,O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)return -1;
	r=fsync(fd);
	{int saved=errno;close(fd);errno=saved;}
	return r;
}

int net_write_atomic(const char*path,const void*data,size_t length,
	mode_t mode){
	char temporary[NETD_PATH_MAX];
	const uint8_t*bytes=data;
	size_t done=0;
	int fd=-1,r=-1,saved;
	if(snprintf(temporary,sizeof(temporary),"%s.tmp.%ld",path,
		(long)getpid())>= (int)sizeof(temporary)){errno=ENAMETOOLONG;return -1;}
	if((fd=open(temporary,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,
		mode))<0)return -1;
	while(done<length){
		ssize_t wrote=write(fd,bytes+done,length-done);
		if(wrote<0){if(errno==EINTR)continue;goto done;}
		if(!wrote){errno=EIO;goto done;}
		done+=(size_t)wrote;
	}
	if(fsync(fd)<0||fchmod(fd,mode)<0)goto done;
	if(close(fd)<0){fd=-1;goto done;}
	fd=-1;
	if(rename(temporary,path)<0)goto done;
	if(fsync_directory(path)<0)goto done;
	r=0;
done:
	saved=errno;
	if(fd>=0)close(fd);
	if(r<0)unlink(temporary);
	errno=saved;
	return r;
}
