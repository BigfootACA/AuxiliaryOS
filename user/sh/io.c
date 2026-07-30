/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

/* Input helpers shared by script and builtin processing. */
#include"sh.h"

int sh_read_line_fd(int fd,char*buf,size_t length){
	char c;
	ssize_t result=0;
	size_t used=0;
	while(used+1<length&&(result=read(fd,&c,1))>0){
		if(c=='\n')break;
		buf[used++]=c;
	}
	buf[used]=0;
	return used||result>0?0:-1;
}

char*sh_read_all(int fd){
	char*buffer=NULL;
	char*next;
	size_t used=0,capacity=0;
	ssize_t got;
	while(true){
		if(used+2049>capacity){
			size_t next_capacity=capacity?capacity*2:2048;
			if(!(next=realloc(buffer,next_capacity))){
				free(buffer);
				errno=ENOMEM;
				return NULL;
			}
			buffer=next;
			capacity=next_capacity;
		}
		got=read(fd,buffer+used,capacity-used-1);
		if(got<0&&errno==EINTR)continue;
		if(got<0){
			free(buffer);
			return NULL;
		}
		if(got==0)break;
		used+=(size_t)got;
	}
	if(!buffer&&!(buffer=malloc(1)))return NULL;
	buffer[used]=0;
	return buffer;
}

char*sh_read_file(const char*path){
	char*text;
	int fd=open(path,O_RDONLY);
	if(fd<0)return NULL;
	text=sh_read_all(fd);
	close(fd);
	return text;
}
