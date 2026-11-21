/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"atomic-write.h"
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

int user_atomic_write_stream(const char*path,user_atomic_writer writer,void*context){
	struct stat status;
	char*temporary;
	size_t length;
	int descriptor,saved;
	if(!path||!path[0]||!writer){errno=EINVAL;return -1;}
	length=strlen(path);
	if(length>SIZE_MAX-12U){errno=ENAMETOOLONG;return -1;}
	if(!(temporary=malloc(length+12U)))return -1;
	memcpy(temporary,path,length);
	memcpy(temporary+length,".tmp.XXXXXX",12U);
	if((descriptor=mkstemp(temporary))<0){free(temporary);return -1;}
	if(lstat(path,&status)==0){
		if(S_ISLNK(status.st_mode)){errno=ELOOP;goto failed;}
		if(S_ISREG(status.st_mode)&&fchmod(descriptor,status.st_mode&0777)<0)
			goto failed;
	}else if(errno!=ENOENT)goto failed;
	if(writer(descriptor,context)<0)goto failed;
	if(close(descriptor)<0){descriptor=-1;goto failed;}
	descriptor=-1;
	if(rename(temporary,path)<0)goto failed;
	free(temporary);
	return 0;
failed:
	saved=errno;
	if(descriptor>=0)close(descriptor);
	unlink(temporary);
	free(temporary);
	errno=saved;
	return -1;
}


struct write_buffer{
	const uint8_t*data;
	size_t size;
};

static int write_buffer(int descriptor,void*context){
	const struct write_buffer*buffer=context;
	size_t offset=0;
	while(offset<buffer->size){
		ssize_t count=write(descriptor,buffer->data+offset,buffer->size-offset);
		if(count<0&&errno==EINTR)continue;
		if(count<=0){if(!count)errno=EIO;return -1;}
		offset+=(size_t)count;
	}
	return 0;
}

int user_atomic_write(const char*path,const void*data,size_t size){
	struct write_buffer buffer={data,size};
	if(!data&&size){errno=EINVAL;return -1;}
	return user_atomic_write_stream(path,write_buffer,&buffer);
}
