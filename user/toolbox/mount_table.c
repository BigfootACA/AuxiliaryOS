/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"mount_table.h"
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<syscall.h>
#include<sys/stat.h>
#include<unistd.h>

#define SYS_STATMOUNT 457
#define SYS_LISTMOUNT 458
#define STATMOUNT_BUFFER_SIZE 16384
#define LISTMOUNT_BATCH 128

static char*mount_table_read_all(const char*path){
	int fd=open(path,O_RDONLY);
	char*buffer=NULL;
	size_t capacity=0,used=0;
	if(fd<0)return NULL;
	for(;;){
		ssize_t length;
		if(used+4097U>capacity){
			char*next;
			capacity=capacity?capacity*2U:4096U;
			if(capacity<used+4097U)capacity=used+4097U;
			if(!(next=realloc(buffer,capacity))){free(buffer);buffer=NULL;break;}
			buffer=next;
		}
		length=read(fd,buffer+used,capacity-used-1U);
		if(length<0&&errno==EINTR)continue;
		if(length<0){free(buffer);buffer=NULL;break;}
		if(!length)break;
		used+=(size_t)length;
	}
	if(fd!=STDIN_FILENO)(void)close(fd);
	if(!buffer)return NULL;
	buffer[used]=0;
	return buffer;
}

static bool mount_table_parse_ull(
	const char*text,unsigned long long*value,int base
){
	char*end;
	unsigned long long parsed;
	if(!text||*text<'0'||*text>'9')return false;
	errno=0;
	parsed=strtoull(text,&end,base);
	if(errno||*end)return false;
	if(value)*value=parsed;
	return true;
}

static void unescape_mount_field(char*text){
	char*read=text,*write=text;
	while(*read){
		if(read[0]=='\\'&&read[1]>='0'&&read[1]<='7'&&
		   read[2]>='0'&&read[2]<='7'&&read[3]>='0'&&read[3]<='7'){
			*write++=(char)(((read[1]-'0')<<6)|((read[2]-'0')<<3)|(read[3]-'0'));
			read+=4;
		}else *write++=*read++;
	}
	*write=0;
}

static bool parse_decimal_part(const char*text,size_t length,unsigned long long*out){
	unsigned long long value=0;
	if(!length)return false;
	for(size_t i=0;i<length;i++){
		unsigned digit=(unsigned char)text[i]-'0';
		if(digit>9||value>(UINT64_MAX-digit)/10)return false;
		value=value*10+digit;
	}
	*out=value;
	return true;
}

static bool parse_mount_device(const char*text,dev_t*out){
	const char*colon=strchr(text,':');
	unsigned long long ma,mi;
	if(!colon||!parse_decimal_part(text,(size_t)(colon-text),&ma)||
	   !parse_decimal_part(colon+1,strlen(colon+1),&mi)||
	   ma>UINT_MAX||mi>UINT_MAX)return false;
	*out=makedev((unsigned)ma,(unsigned)mi);
	return true;
}

static void parse_mount_flags(char*options,uint64_t*flags){
	char*save=NULL;
	for(char*option=strtok_r(options,",",&save);option;
	    option=strtok_r(NULL,",",&save)){
		if(!strcmp(option,"ro"))*flags|=MS_RDONLY;
		else if(!strcmp(option,"nosuid"))*flags|=MS_NOSUID;
		else if(!strcmp(option,"nodev"))*flags|=MS_NODEV;
		else if(!strcmp(option,"noexec"))*flags|=MS_NOEXEC;
		else if(!strcmp(option,"sync"))*flags|=MS_SYNCHRONOUS;
		else if(!strcmp(option,"noatime"))*flags|=MS_NOATIME;
		else if(!strcmp(option,"nodiratime"))*flags|=MS_NODIRATIME;
		else if(!strcmp(option,"relatime"))*flags|=MS_RELATIME;
	}
}

static int append_linux_mount(
	struct toolbox_mount_info**entries,size_t*count,size_t*capacity,
	char*line
){
	char*cursor=line,*token,*id,*device,*target,*options,*type,*source,*super_options;
	struct toolbox_mount_info*entry,*next;
	unsigned long long mount_id;
	dev_t parsed_device;
	/* mountinfo: id parent major:minor root mountpoint options ... - type source ... */
	if(!(id=strsep(&cursor," "))||!strsep(&cursor," ")||
	   !(device=strsep(&cursor," "))||!strsep(&cursor," ")||
	   !(target=strsep(&cursor," "))||!(options=strsep(&cursor," ")))return 0;
	do token=strsep(&cursor," ");while(token&&strcmp(token,"-"));
	if(!token||!(type=strsep(&cursor," "))||!(source=strsep(&cursor," ")))return 0;
	super_options=strsep(&cursor," ");
	if(!mount_table_parse_ull(id,&mount_id,10))return 0;
	if(*count==*capacity){
		size_t new_capacity=*capacity?*capacity*2:16;
		if(new_capacity<*capacity||new_capacity>SIZE_MAX/sizeof(**entries)){
			errno=EOVERFLOW;return -1;
		}
		if(!(next=realloc(*entries,new_capacity*sizeof(**entries))))return -1;
		*entries=next,*capacity=new_capacity;
	}
	entry=&(*entries)[(*count)++];
	memset(entry,0,sizeof(*entry));
	entry->size=sizeof(*entry);
	entry->mount_id=mount_id;
	if(parse_mount_device(device,&parsed_device))entry->dev=parsed_device;
	unescape_mount_field(target);
	unescape_mount_field(source);
	if(super_options)unescape_mount_field(super_options);
	strlcpy(entry->target,target,sizeof(entry->target));
	strlcpy(entry->source,source,sizeof(entry->source));
	strlcpy(entry->filesystemtype,type,sizeof(entry->filesystemtype));
	if(super_options)strlcpy(entry->options,super_options,sizeof(entry->options));
	parse_mount_flags(options,&entry->flags);
	return 0;
}

static int linux_mount_table(struct toolbox_mount_info**entries,size_t*count){
	char*data=mount_table_read_all("/proc/self/mountinfo"),*line,*next;
	struct toolbox_mount_info*result=NULL;
	size_t used=0,capacity=0;
	if(!data)return -1;
	for(line=data;line&&*line;line=next){
		next=strchr(line,'\n');
		if(next)*next++=0;
		if(append_linux_mount(&result,&used,&capacity,line)<0){
			free(result);free(data);return -1;
		}
	}
	free(data);
	*entries=result,*count=used;
	return 0;
}

static const char*statmount_string(
	const struct statmount*mount,size_t buffer_size,uint32_t offset
){
	size_t string_size;
	if(mount->size<offsetof(struct statmount,str)||mount->size>buffer_size)return NULL;
	string_size=mount->size-offsetof(struct statmount,str);
	if(offset>=string_size)return NULL;
	if(!memchr(mount->str+offset,0,string_size-offset))return NULL;
	return mount->str+offset;
}

static void statmount_flags(const struct statmount*mount,uint64_t*flags){
	if(mount->mnt_attr&MOUNT_ATTR_RDONLY)*flags|=MS_RDONLY;
	if(mount->mnt_attr&MOUNT_ATTR_NOSUID)*flags|=MS_NOSUID;
	if(mount->mnt_attr&MOUNT_ATTR_NODEV)*flags|=MS_NODEV;
	if(mount->mnt_attr&MOUNT_ATTR_NOEXEC)*flags|=MS_NOEXEC;
	if(mount->mnt_attr&MOUNT_ATTR_NOATIME)*flags|=MS_NOATIME;
	if(mount->mnt_attr&MOUNT_ATTR_NODIRATIME)*flags|=MS_NODIRATIME;
	if(mount->mnt_attr&MOUNT_ATTR_STRICTATIME)*flags|=MS_STRICTATIME;
	if(mount->mnt_attr&MOUNT_ATTR_NOSYMFOLLOW)*flags|=MS_NOSYMFOLLOW;
}

static int query_statmount(uint64_t id,struct toolbox_mount_info*entry){
	struct mnt_id_req request={
		.size=MNT_ID_REQ_SIZE_VER1,
		.mnt_id=id,
		.param=STATMOUNT_SB_BASIC|STATMOUNT_MNT_BASIC|STATMOUNT_MNT_POINT|
			STATMOUNT_FS_TYPE|STATMOUNT_MNT_OPTS|STATMOUNT_SB_SOURCE,
	};
	struct statmount*mount=calloc(1,STATMOUNT_BUFFER_SIZE);
	const char*source,*target,*type;
	intn_t result;
	if(!mount)return -1;
	result=syscall(SYS_STATMOUNT,(uintn_t)&request,(uintn_t)mount,
		STATMOUNT_BUFFER_SIZE,0);
	if(result<0){free(mount);errno=(int)-result;return -1;}
	if((mount->mask&(request.param&~STATMOUNT_MNT_OPTS))!=
	   (request.param&~STATMOUNT_MNT_OPTS)){free(mount);errno=ENOTSUP;return -1;}
	source=statmount_string(mount,STATMOUNT_BUFFER_SIZE,mount->sb_source);
	target=statmount_string(mount,STATMOUNT_BUFFER_SIZE,mount->mnt_point);
	type=statmount_string(mount,STATMOUNT_BUFFER_SIZE,mount->fs_type);
	if(!source||!target||!type){free(mount);errno=EIO;return -1;}
	memset(entry,0,sizeof(*entry));
	entry->size=sizeof(*entry);
	entry->mount_id=mount->mnt_id;
	entry->dev=makedev(mount->sb_dev_major,mount->sb_dev_minor);
	strlcpy(entry->source,source,sizeof(entry->source));
	strlcpy(entry->target,target,sizeof(entry->target));
	strlcpy(entry->filesystemtype,type,sizeof(entry->filesystemtype));
	if(mount->mask&STATMOUNT_MNT_OPTS){
		const char*options=statmount_string(
			mount,STATMOUNT_BUFFER_SIZE,mount->mnt_opts
		);
		if(!options){free(mount);errno=EIO;return -1;}
		strlcpy(entry->options,options,sizeof(entry->options));
	}
	statmount_flags(mount,&entry->flags);
	entry->flags|=mount->sb_flags&(
		MS_RDONLY|MS_SYNCHRONOUS|MS_DIRSYNC|MS_LAZYTIME
	);
	free(mount);
	return 0;
}

static int statmount_table(struct toolbox_mount_info**entries,size_t*count){
	struct toolbox_mount_info*result=NULL,*grown;
	struct mnt_id_req request={.size=MNT_ID_REQ_SIZE_VER1,.mnt_id=LSMT_ROOT};
	uint64_t ids[LISTMOUNT_BATCH];
	size_t used=0,capacity=0;
	for(;;){
		intn_t found=syscall(SYS_LISTMOUNT,(uintn_t)&request,(uintn_t)ids,
			LISTMOUNT_BATCH,0);
		if(found<0){free(result);errno=(int)-found;return -1;}
		if((uintn_t)found>LISTMOUNT_BATCH){free(result);errno=EIO;return -1;}
		if(used+(size_t)found>capacity){
			capacity=used+(size_t)found;
			if(capacity>SIZE_MAX/sizeof(*result)){
				free(result);errno=EOVERFLOW;return -1;
			}
			if(!(grown=realloc(result,capacity*sizeof(*result)))){
				free(result);return -1;
			}
			result=grown;
		}
		for(intn_t i=0;i<found;i++){
			if(query_statmount(ids[i],&result[used])<0){
				if(errno==ENOENT)continue;
				free(result);return -1;
			}
			used++;
		}
		if(found<LISTMOUNT_BATCH)break;
		request.param=ids[found-1];
	}
	*entries=result,*count=used;
	return 0;
}

int mount_table_snapshot(struct toolbox_mount_info**entries,size_t*count){
	if(!entries||!count){errno=EINVAL;return -1;}
	*entries=NULL,*count=0;
	if(statmount_table(entries,count)==0)return 0;
	if(errno!=ENOSYS&&errno!=ENOTSUP&&errno!=EOPNOTSUPP&&errno!=EINVAL)return -1;
	return linux_mount_table(entries,count);
}

bool mount_path_contains(const char*mountpoint,const char*path){
	size_t length;
	if(!mountpoint||!path)return false;
	length=strlen(mountpoint);
	if(!length||strncmp(mountpoint,path,length))return false;
	if(length==1&&mountpoint[0]=='/')return path[0]=='/';
	return path[length]==0||path[length]=='/';
}

const struct toolbox_mount_info*mount_table_for_path(
	const struct toolbox_mount_info*entries,size_t count,const char*path
){
	const struct toolbox_mount_info*best=NULL;
	size_t best_length=0;
	for(size_t i=0;i<count;i++){
		size_t length=strlen(entries[i].target);
		if(length>best_length&&mount_path_contains(entries[i].target,path))
			best=&entries[i],best_length=length;
	}
	return best;
}
