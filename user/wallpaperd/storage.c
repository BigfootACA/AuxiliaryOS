/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wallpaperd.h"
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<stddef.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<sys/random.h>
#include<sys/stat.h>
#include<unistd.h>

#define WALLPAPER_STATE_PATH_MAX 256U

typedef struct wallpaper_disk_header{
	uint32_t magic;
	uint32_t version;
	uint32_t kind;
	uint32_t preset;
	uint32_t width;
	uint32_t height;
	uint32_t payload_length;
	uint32_t checksum;
	char id[WALLPAPER_ID_LENGTH];
}__attribute__((packed))wallpaper_disk_header;

_Static_assert(sizeof(wallpaper_disk_header)==64U,"wallpaper header is fixed");

static uint32_t wallpaper_checksum(const wallpaper_disk_header*header){
	const uint8_t*bytes=(const uint8_t*)header;
	uint32_t hash=2166136261U;
	for(size_t index=0;index<sizeof(*header);index++){
		uint8_t byte=index>=offsetof(wallpaper_disk_header,checksum)&&
			index<offsetof(wallpaper_disk_header,checksum)+sizeof(header->checksum)?0:bytes[index];
		hash^=byte;hash*=16777619U;
	}
	return hash;
}

static bool wallpaper_id_valid_n(const char*id,size_t length){
	if(!id||length!=WALLPAPER_ID_LENGTH)return false;
	for(size_t index=0;index<length;index++)
		if(!((id[index]>='0'&&id[index]<='9')||
			(id[index]>='a'&&id[index]<='f')))return false;
	return true;
}

static bool wallpaper_id_valid(const char*id){
	return id&&wallpaper_id_valid_n(id,strlen(id));
}

static int write_all(int fd,const void*buffer,size_t length){
	const uint8_t*bytes=buffer;
	while(length){
		ssize_t written=write(fd,bytes,length);
		if(written<0){if(errno==EINTR)continue;return -1;}
		if(!written){errno=EIO;return -1;}
		bytes+=written;length-=(size_t)written;
	}
	return 0;
}

static int read_all(int fd,void*buffer,size_t length){
	uint8_t*bytes=buffer;
	while(length){
		ssize_t got=read(fd,bytes,length);
		if(got<0){if(errno==EINTR)continue;return -1;}
		if(!got){errno=EIO;return -1;}
		bytes+=got;length-=(size_t)got;
	}
	return 0;
}

static int wallpaper_open_dir(wallpaper_store*store,const char*path){
	const char*cursor;
	int parent=-1,next=-1;
	if(!store||!path||path[0]!='/'||strlen(path)>=WALLPAPER_STATE_PATH_MAX){
		errno=EINVAL;return -1;
	}
	if((parent=open("/",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC))<0)return -1;
	cursor=path+1;
	while(*cursor){
		const char*end;
		char component[256];
		size_t length;
		while(*cursor=='/')cursor++;
		if(!*cursor)break;
		end=strchr(cursor,'/');
		length=end?(size_t)(end-cursor):strlen(cursor);
		if(!length||length>=sizeof(component)||
			(length==1U&&cursor[0]=='.')||
			(length==2U&&cursor[0]=='.'&&cursor[1]=='.')){
			errno=EINVAL;goto fail;
		}
		memcpy(component,cursor,length);component[length]=0;
		next=openat(parent,component,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
		if(next<0&&errno==ENOENT){
			if(mkdirat(parent,component,0700)<0&&errno!=EEXIST)goto fail;
			if(store->fault==WALLPAPER_STORE_FAULT_PARENT_SYNC){
				errno=EIO;goto fail;
			}
			if(fsync(parent)<0)goto fail;
			next=openat(parent,component,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
		}
		if(next<0)goto fail;
		{
			struct stat info;
			if(fstat(next,&info)<0||!S_ISDIR(info.st_mode)){errno=ENOTDIR;goto fail;}
		}
		if(store->fault==WALLPAPER_STORE_FAULT_RECOVERY_SYNC||fsync(parent)<0)goto fail;
		close(parent);parent=next;next=-1;
		cursor+=length;
	}
	if(store->fault==WALLPAPER_STORE_FAULT_RECOVERY_SYNC||fsync(parent)<0)goto fail;
	return parent;
fail:
	{
		int saved=errno;
		if(next>=0)close(next);
		if(parent>=0)close(parent);
		errno=saved;
	}
	return -1;
}

static int wallpaper_dir_validate(int fd,bool strict){
	struct stat info;
	if(fstat(fd,&info)<0)return -1;
	if(!S_ISDIR(info.st_mode)||!info.st_nlink||
		(strict&&(info.st_uid!=0||info.st_gid!=0||(info.st_mode&0777)!=0700))){
		errno=EINVAL;return -1;
	}
	return 0;
}

static void wallpaper_store_cleanup_temps(wallpaper_store*store){
	union{uint64_t align;uint8_t bytes[2048];}buffer;
	struct wallpaper_dirent{uint64_t inode;int64_t offset;uint16_t length;uint8_t type;char name[];};
	ssize_t length;
	if(!store||store->dirfd<0)return;
	while((length=getdents64(store->dirfd,buffer.bytes,sizeof(buffer.bytes)))>0){
		for(ssize_t offset=0;offset<length;){
			struct wallpaper_dirent*entry=(void*)(buffer.bytes+offset);
			if(entry->length<offsetof(struct wallpaper_dirent,name)+1U||
				offset+entry->length>length)break;
			offset+=entry->length;
			if(!strncmp(entry->name,".tmp-",5))
				(void)unlinkat(store->dirfd,entry->name,0);
		}
	}
	(void)lseek(store->dirfd,0,SEEK_SET);
}

int wallpaper_store_open(wallpaper_store*store,const char*path,bool strict){
	int fd,saved;
	wallpaper_store_fault fault;
	if(!store||!path||path[0]!='/'){errno=EINVAL;return -1;}
	fault=store->fault;
	memset(store,0,sizeof(*store));store->dirfd=-1;store->strict=strict;store->fault=fault;
	if((fd=wallpaper_open_dir(store,path))<0)return -1;
	if(wallpaper_dir_validate(fd,strict)<0){saved=errno;close(fd);errno=saved;return -1;}
	store->dirfd=fd;
	wallpaper_store_cleanup_temps(store);
	if(fsync(fd)<0){saved=errno;wallpaper_store_close(store);errno=saved;return -1;}
	return 0;
}

void wallpaper_store_close(wallpaper_store*store){
	if(!store)return;
	if(store->dirfd>=0)close(store->dirfd);
	memset(store,0,sizeof(*store));store->dirfd=-1;
}

static int wallpaper_disk_decode(const wallpaper_disk_header*header,wallpaper_record*record){
	if(header->magic!=WALLPAPER_DISK_MAGIC||header->version!=WALLPAPER_DISK_VERSION||
		header->kind!=1U||header->preset>SHELL_PREFS_WALLPAPER_LIVE||
		header->payload_length||!wallpaper_id_valid_n(header->id,sizeof(header->id))||
		header->checksum!=wallpaper_checksum(header)){errno=EINVAL;return -1;}
	memset(record,0,sizeof(*record));memcpy(record->id,header->id,WALLPAPER_ID_LENGTH);
	record->id[WALLPAPER_ID_LENGTH]=0;record->preset=(shell_prefs_wallpaper)header->preset;
	return 0;
}

int wallpaper_store_load(wallpaper_store*store,wallpaper_record*record,bool*exists){
	wallpaper_disk_header header;
	struct stat info;
	int fd,saved;
	if(!store||store->dirfd<0||!record||!exists){errno=EINVAL;return -1;}
	*exists=false;
	if((fd=openat(store->dirfd,"current",O_RDONLY|O_NOFOLLOW|O_CLOEXEC))<0){
		if(errno==ENOENT)return 0;
		return -1;
	}
	if(fstat(fd,&info)<0||!S_ISREG(info.st_mode)||info.st_nlink!=1||
		(store->strict&&(info.st_uid!=0||info.st_gid!=0||(info.st_mode&0777)!=0600))||
		info.st_size!=(off_t)sizeof(header)){
		saved=EINVAL;close(fd);errno=saved;return -1;
	}
	if(read_all(fd,&header,sizeof(header))<0){saved=errno;close(fd);errno=saved;return -1;}
	close(fd);
	if(wallpaper_disk_decode(&header,record)<0)return -1;
	*exists=true;
	return 0;
}

int wallpaper_store_keep_invalid(wallpaper_store*store){
	if(!store||store->dirfd<0){errno=EINVAL;return -1;}
	if(!renameat2(store->dirfd,"current",store->dirfd,"current.invalid",RENAME_NOREPLACE)||
		errno==ENOENT||errno==EEXIST)return 0;
	return -1;
}

void wallpaper_store_set_fault(wallpaper_store*store,wallpaper_store_fault fault){
	if(store)store->fault=fault;
}

static int wallpaper_sync(wallpaper_store*store,int fd,wallpaper_store_fault fault){
	if(store->fault==fault){errno=EIO;return -1;}
	return fsync(fd);
}

int wallpaper_store_commit(wallpaper_store*store,const wallpaper_record*record){
	wallpaper_disk_header header={0};
	char temporary[64];
	uint64_t random;
	int fd,saved,result=-1;
	if(!store||store->dirfd<0||!record||record->image||
		!wallpaper_id_valid(record->id)||record->preset<SHELL_PREFS_WALLPAPER_AUTO||
		record->preset>SHELL_PREFS_WALLPAPER_LIVE){errno=EINVAL;return -1;}
	store->uncertain=false;
	if(getrandom(&random,sizeof(random),0)!=(ssize_t)sizeof(random))return -1;
	if(store->fault==WALLPAPER_STORE_FAULT_NO_SPACE){errno=ENOSPC;return -1;}
	if(snprintf(temporary,sizeof(temporary),".tmp-%ld-%016llx",(long)getpid(),(unsigned long long)random)<0){errno=EOVERFLOW;return -1;}
	header.magic=WALLPAPER_DISK_MAGIC;header.version=WALLPAPER_DISK_VERSION;header.kind=1U;
	header.preset=record->preset;memcpy(header.id,record->id,WALLPAPER_ID_LENGTH);header.checksum=wallpaper_checksum(&header);
	fd=openat(store->dirfd,temporary,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
	if(fd<0)return -1;
	if(fchmod(fd,0600)<0||write_all(fd,&header,sizeof(header))<0||wallpaper_sync(store,fd,WALLPAPER_STORE_FAULT_FILE_SYNC)<0)goto done;
	if(close(fd)<0){fd=-1;goto done;}
	fd=-1;
	if(store->fault==WALLPAPER_STORE_FAULT_RENAME){errno=EIO;goto done;}
	if(renameat(store->dirfd,temporary,store->dirfd,"current")<0)goto done;
	store->uncertain=true;
	if(store->fault==WALLPAPER_STORE_FAULT_DIR_SYNC){errno=EIO;goto done_after_rename;}
	if(wallpaper_sync(store,store->dirfd,WALLPAPER_STORE_FAULT_DIR_SYNC)<0)goto done_after_rename;
	store->uncertain=false;
	result=0;
done_after_rename:
	if(result<0){saved=errno;errno=saved;}
done:
	saved=errno;
	if(fd>=0)close(fd);
	if(result<0)(void)unlinkat(store->dirfd,temporary,0);
	errno=saved;
	return result;
}
