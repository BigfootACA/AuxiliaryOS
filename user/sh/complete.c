/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

/* Interactive command and path completion. */
#include"sh.h"

struct sh_dirent64{
	uint64_t ino;
	int64_t off;
	uint16_t reclen;
	uint8_t type;
	char name[];
};

static bool command_position(const char*buf,size_t start){
	while(start&&(buf[start-1]==' '||buf[start-1]=='\t'))start--;
	return start==0||strchr(";|&(",buf[start-1])!=NULL;
}

static int add_match(
	char***matches,size_t*count,size_t*capacity,const char*name
){
	char**next;
	if(*count==*capacity){
		size_t next_capacity=*capacity?*capacity*2:16;
		if(!(next=realloc(*matches,next_capacity*sizeof(*next))))return -1;
		*matches=next;
		*capacity=next_capacity;
	}
	if(!((*matches)[*count]=strdup(name)))return -1;
	(*count)++;
	return 0;
}

static size_t common_prefix(char**matches,size_t count){
	size_t common=strlen(matches[0]);
	size_t i;
	for(i=1;i<count;i++){
		size_t length=0;
		while(length<common&&matches[0][length]==matches[i][length])
			length++;
		common=length;
	}
	return common;
}

static void show_matches(
	char**matches,size_t count,const char*prompt,
	const char*buf,size_t length,size_t position
){
	size_t i;
	write(1,"\r\n",2);
	for(i=0;i<count;i++){
		write(1,matches[i],strlen(matches[i]));
		write(1,i+1==count?"\r\n":"  ",2);
	}
	sh_redraw_line(prompt,buf,length,position);
}

void sh_complete_line(
	char*buf,size_t*length,size_t*position,size_t size,const char*prompt
){
	char directory[1024];
	char data[1024];
	char**matches=NULL;
	size_t start=*position,slash=(size_t)-1,leaf;
	size_t count=0,capacity=0,common,add,i;
	ssize_t got,offset;
	bool match_directory=false;
	int fd=-1;
	while(
		start&&buf[start-1]!=' '&&buf[start-1]!='\t'&&
		!strchr(";|&()<>",buf[start-1])
	)start--;
	for(i=start;i<*position;i++){
		if(buf[i]=='\''||buf[i]=='"'||buf[i]=='\\'){
			write(1,"\a",1);
			return;
		}
		if(buf[i]=='/')slash=i;
	}
	if(slash!=(size_t)-1){
		size_t prefix=slash-start;
		if(prefix==0)strlcpy(directory,"/",sizeof(directory));
		else{
			if(prefix>=sizeof(directory))goto bell;
			memcpy(directory,buf+start,prefix);
			directory[prefix]=0;
		}
		leaf=slash+1;
	}else{
		strlcpy(
			directory,command_position(buf,start)?"/bin":".",
			sizeof(directory)
		);
		leaf=start;
	}
	if((fd=open(directory,O_RDONLY|O_DIRECTORY))<0)goto bell;
	while((got=getdents64(fd,data,sizeof(data)))>0){
		for(offset=0;offset<got;){
			struct sh_dirent64*entry=(void*)(data+offset);
			size_t record_length=entry->reclen;
			size_t name_limit,name_length;
			size_t prefix=*position-leaf;
			if(record_length<offsetof(struct sh_dirent64,name)+1||record_length>(size_t)got-(size_t)offset)break;
			name_limit=record_length-offsetof(struct sh_dirent64,name);
			name_length=strnlen(entry->name,name_limit);
			offset+=(ssize_t)record_length;
			if(name_length>=name_limit)continue;
			if(!strcmp(entry->name,".")||!strcmp(entry->name,".."))continue;
			if(name_length<prefix||memcmp(entry->name,buf+leaf,prefix))continue;
			if(!count)match_directory=entry->type==4;
			if(add_match(&matches,&count,&capacity,entry->name)<0)goto out;
		}
	}
	if(!count)goto bell;
	common=common_prefix(matches,count);
	add=common-(*position-leaf);
	if(count==1)add++;
	if(*length+add>=size)goto bell;
	if(add){
		size_t base=*position-leaf;
		memmove(buf+*position+add,buf+*position,*length-*position+1);
		memcpy(buf+*position,matches[0]+base,common-base);
		if(count==1)buf[*position+add-1]=match_directory?'/':' ';
		*position+=add;
		*length+=add;
	}else if(count>1){
		show_matches(matches,count,prompt,buf,*length,*position);
	}
	goto out;
	bell:
	write(1,"\a",1);
	out:
	if(fd>=0)close(fd);
	for(i=0;i<count;i++)free(matches[i]);
	free(matches);
}
