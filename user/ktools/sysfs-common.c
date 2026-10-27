/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"sysfs-common.h"
#include<limits.h>

#define KTOOL_SYSFS_READ_MAX (1024U*1024U)

typedef struct linux_dirent64{
	uint64_t ino;
	int64_t off;
	uint16_t reclen;
	uint8_t type;
	char name[];
}linux_dirent64;

static_assert(offsetof(linux_dirent64,name)==19,
	"Linux getdents64 name offset mismatch");

const char*ktool_sysroot="";

void ktool_set_sysroot(const char*root){
	ktool_sysroot=root&&*root?root:"";
}

int ktool_sysfs_path(char*out,size_t size,const char*path){
	const char*root=ktool_sysroot;
	int used;
	if(!out||!size||!path)return errno=EINVAL,-1;
	if(!root||!strcmp(root,"/"))used=snprintf(out,size,"%s",path);
	else used=snprintf(out,size,"%s%s",root,path);
	if(used<0||(size_t)used>=size)return errno=ENAMETOOLONG,-1;
	return 0;
}

char*ktool_sysfs_read(const char*path,size_t*length){
	char real[KTOOL_PATH_MAX],*data=NULL;
	size_t cap=256,len=0;
	ssize_t got;
	int fd;
	if(ktool_sysfs_path(real,sizeof(real),path)<0)return NULL;
	if((fd=open(real,O_RDONLY|O_CLOEXEC|O_NOFOLLOW))<0)return NULL;
	if(!(data=malloc(cap)))goto fail;
	for(;;){
		char*next;
		if(len+1>=cap){
			if(cap>=KTOOL_SYSFS_READ_MAX){
				do got=read(fd,data+len,1);while(got<0&&errno==EINTR);
				if(got<0)goto fail;
				if(got){errno=EOVERFLOW;goto fail;}
				break;
			}
			cap=cap>KTOOL_SYSFS_READ_MAX/2?KTOOL_SYSFS_READ_MAX:cap*2;
			if(!(next=realloc(data,cap)))goto fail;
			data=next;
		}
		got=read(fd,data+len,cap-len-1);
		if(got<0&&errno==EINTR)continue;
		if(got<0)goto fail;
		if(!got)break;
		if((size_t)got>cap-len-1){errno=EIO;goto fail;}
		len+=(size_t)got;
	}
	data[len]=0;
	if(length)*length=len;
	close(fd);
	return data;
fail:
	{
		int saved=errno;
		if(data)free(data);
		close(fd);
		errno=saved;
	}
	return NULL;
}

static char*trim(char*text,size_t length){
	char*end=text+length;
	while(text<end&&isspace((unsigned char)*text))text++;
	while(end>text&&isspace((unsigned char)end[-1]))*--end=0;
	*end=0;
	return text;
}

int ktool_sysfs_read_ll(const char*path,long long*value){
	char*text,*number,*end;
	size_t length;
	long long parsed;
	if(!value)return errno=EINVAL,-1;
	if(!(text=ktool_sysfs_read(path,&length)))return -1;
	if(memchr(text,0,length)){free(text);return errno=EINVAL,-1;}
	number=trim(text,length);
	errno=0;
	parsed=strtoll(number,&end,0);
	if(errno||end==number||*end){
		free(text);
		return errno=errno?:EINVAL,-1;
	}
	free(text);
	*value=parsed;
	return 0;
}

int ktool_sysfs_write(const char*path,const char*text){
	char real[KTOOL_PATH_MAX];
	size_t len;
	int fd,r;
	if(!text)return errno=EINVAL,-1;
	if(ktool_sysfs_path(real,sizeof(real),path)<0)return -1;
	if((fd=open(real,O_WRONLY|O_CLOEXEC|O_NOFOLLOW))<0)return -1;
	len=strlen(text);
	r=ktool_write_all(fd,text,len);
	{
		int saved=errno;
		if(close(fd)<0&&r==0)r=-1,saved=errno;
		errno=saved;
	}
	return r;
}

static int compare_names(const void*a,const void*b){
	return strcmp(*(const char*const*)a,*(const char*const*)b);
}

char**ktool_sysfs_list(const char*path,const char*prefix,size_t*count){
	char real[KTOOL_PATH_MAX],**names=NULL;
	size_t used=0,cap=0,prefix_len=prefix?strlen(prefix):0;
	union{uint64_t alignment;char bytes[2048];}buffer;
	ssize_t length,offset;
	int fd;
	if(!count)return errno=EINVAL,NULL;
	*count=0;
	if(ktool_sysfs_path(real,sizeof(real),path)<0)return NULL;
	if((fd=open(real,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW))<0)return NULL;
	errno=0;
	while((length=getdents64(fd,buffer.bytes,sizeof(buffer.bytes)))>0)
		for(offset=0;offset<length;){
			linux_dirent64*entry;
			char*copy;
			size_t header=offsetof(linux_dirent64,name);
			if((size_t)(length-offset)<header||
			   (entry=(linux_dirent64*)(buffer.bytes+offset))->reclen<header+1||
			   entry->reclen>(size_t)(length-offset)||
			   (entry->reclen&7)||!memchr(entry->name,0,entry->reclen-header)){
				errno=EIO;goto fail;
			}
			offset+=entry->reclen;
			if(!strcmp(entry->name,".")||!strcmp(entry->name,".."))continue;
			if(prefix_len&&strncmp(entry->name,prefix,prefix_len))continue;
			if(used==cap){
				char**next;
				cap=cap?cap*2:16;
				if(!(next=realloc(names,cap*sizeof(*names))))goto fail;
				names=next;
			}
			if(!(copy=strdup(entry->name)))goto fail;
			names[used++]=copy;
	}
	if(length<0)goto fail;
	close(fd);
	if(!names&&!(names=calloc(1,sizeof(*names))))return NULL;
	qsort(names,used,sizeof(*names),compare_names);
	*count=used;
	return names;
fail:
	{
		int saved=errno;
		close(fd);
		ktool_sysfs_free_list(names,used);
		errno=saved;
	}
	return NULL;
}

void ktool_sysfs_free_list(char**list,size_t count){
	if(list)for(size_t i=0;i<count;i++)free(list[i]);
	free(list);
}

bool ktool_sysfs_name_is(const char*name,const char*prefix,const char*const*suffix){
	size_t length,prefix_len;
	if(!name||!prefix||!suffix)return false;
	length=strlen(name),prefix_len=strlen(prefix);
	if(length<=prefix_len||strncmp(name,prefix,prefix_len))return false;
	name+=prefix_len;
	while(*name>='0'&&*name<='9')name++;
	for(size_t i=0;suffix[i];i++)if(!strcmp(name,suffix[i]))return true;
	return false;
}

int ktool_print_text(FILE*stream,const char*text){
	if(!stream||!text)return -1;
	for(const unsigned char*at=(const unsigned char*)text;*at;at++){
		int r;
		if(*at=='\\')r=fputs("\\\\",stream);
		else if(*at>=0x20&&*at<0x7f)r=fputc(*at,stream);
		else r=fprintf(stream,"\\x%02x",*at);
		if(r<0)return -1;
	}
	return ferror(stream)?-1:0;
}
