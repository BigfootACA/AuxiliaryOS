/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"text-editor-private.h"
#include<errno.h>
#include<fcntl.h>
#include<stdlib.h>
#include<unistd.h>

static int text_editor_posix_load(
	void*opaque,const char*path,char**data,size_t*length,size_t limit
){
	char*buffer;
	size_t used=0,capacity=limit<4096?limit:4096;
	int fd,saved=0;
	(void)opaque;
	if(!path||!data||!length||!limit){errno=EINVAL;return -1;}
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return -1;
	if(!(buffer=malloc(capacity+1))){saved=errno;goto fail;}
	for(;;){
		ssize_t count;
		if(used==limit){
			char extra;
			do count=read(fd,&extra,1);while(count<0&&errno==EINTR);
			if(count<0){saved=errno;goto fail_buffer;}
			if(count){saved=EFBIG;goto fail_buffer;}
			break;
		}
		if(used==capacity){
			size_t next=capacity>limit/2?limit:capacity*2;
			char*grown;
			if(!(grown=realloc(buffer,next+1))){saved=errno;goto fail_buffer;}
			buffer=grown,capacity=next;
		}
		do count=read(fd,buffer+used,capacity-used);while(count<0&&errno==EINTR);
		if(count<0){saved=errno;goto fail_buffer;}
		if(!count)break;
		used+=(size_t)count;
	}
	buffer[used]='\0';
	if(close(fd)<0){saved=errno;free(buffer);errno=saved;return -1;}
	*data=buffer,*length=used;
	return 0;
fail_buffer:
	free(buffer);
fail:
	(void)close(fd);
	errno=saved?:EIO;
	return -1;
}

static int text_editor_posix_save(
	void*opaque,const char*path,const char*data,size_t length
){
	size_t offset=0;
	int fd,saved=0;
	(void)opaque;
	if(!path||!path[0]||(!data&&length)){errno=EINVAL;return -1;}
	if((fd=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0666))<0)return -1;
	while(offset<length){
		ssize_t count=write(fd,data+offset,length-offset);
		if(count<0){
			if(errno==EINTR)continue;
			saved=errno;
			break;
		}
		if(!count){saved=EIO;break;}
		offset+=(size_t)count;
	}
	if(!saved&&fsync(fd)<0)saved=errno;
	if(close(fd)<0&&!saved)saved=errno;
	if(saved){errno=saved;return -1;}
	return 0;
}

const gui_text_editor_backend_ops*gui_text_editor_posix_backend(void){
	static const gui_text_editor_backend_ops backend={
		.load=text_editor_posix_load,
		.save=text_editor_posix_save,
	};
	return &backend;
}
