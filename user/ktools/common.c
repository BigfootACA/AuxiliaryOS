/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"ktools.h"

const char*ktool_basename(const char*path){
	const char*base;
	if(!path||!*path)return path?:"";
	base=strrchr(path,'/');
	return base?base+1:path;
}

void ktool_error(const char*fmt,...){
	va_list va;
	char*message=NULL;
	int length;
	va_start(va,fmt);
	length=(int)vasprintf(&message,fmt,va);
	va_end(va);
	if(length<0||!message)return;
	ktool_write_all(2,ktool_name,strlen(ktool_name));
	ktool_write_all(2,": ",2);
	ktool_write_all(2,message,(size_t)length);
	ktool_write_all(2,"\n",1);
	free(message);
}

void ktool_perror(const char*path){
	int saved=errno;
	if(path)ktool_error("%s: %s",path,strerror(saved));
	else ktool_error("%s",strerror(saved));
}

bool ktool_parse_u64(const char*value,uint64_t*out,int base){
	unsigned long long parsed;
	char*end;
	if(!value||!*value||*value=='-')return false;
	errno=0;
	parsed=strtoull(value,&end,base);
	if(errno||*end)return false;
	if(out)*out=(uint64_t)parsed;
	return true;
}

int ktool_write_all(int fd,const void*buf,size_t len){
	const char*at=buf;
	while(len){
		ssize_t done=write(fd,at,len);
		if(done<0&&errno==EINTR)continue;
		if(done<=0){if(!done)errno=EIO;return -1;}
		at+=done,len-=(size_t)done;
	}
	return 0;
}
