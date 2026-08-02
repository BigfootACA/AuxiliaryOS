/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"mtd-common.h"

struct linux_dirent64{
	uint64_t ino;
	int64_t off;
	uint16_t reclen;
	uint8_t type;
	char name[];
};

static_assert(offsetof(struct linux_dirent64,name)==19,
	"Linux getdents64 name offset mismatch");

static bool mtd_node_index(const char*name,unsigned*out){
	uint64_t value;
	const char*p;
	if(strncmp(name,"mtd",3)||!name[3])return false;
	for(p=name+3;*p;p++)if(!isdigit((unsigned char)*p))return false;
	if(!ktool_parse_u64(name+3,&value,10)||value>UINT32_MAX)return false;
	if(out)*out=(unsigned)value;
	return true;
}

int ktool_mtd_open(const char*spec,int flags,char*path,size_t path_size){
	int length;
	if(!spec||!*spec){errno=EINVAL;return -1;}
	if(!strncmp(spec,"mtd:",4)){
		/* Linux resolves names through sysfs/procfs, neither exists here. */
		errno=EOPNOTSUPP;
		return -1;
	}
	length=snprintf(path,path_size,"%s",spec);
	if(length<0||(size_t)length>=path_size){errno=ENAMETOOLONG;return -1;}
	return open(path,flags);
}

int ktool_mtd_get_info(int fd,struct mtd_info_user*info){
	if(!info){errno=EINVAL;return -1;}
	memset(info,0,sizeof(*info));
	return ioctl(fd,MEMGETINFO,info);
}

static int append_device(
	ktool_mtd_device**devices,size_t*count,const char*name,unsigned index
){
	ktool_mtd_device*next;
	struct stat st;
	char path[64];
	int fd,length;
	length=snprintf(path,sizeof(path),"/dev/%s",name);
	if(length<0||(size_t)length>=sizeof(path))return 0;
	if(stat(path,&st)<0||!S_ISCHR(st.st_mode)||major(st.st_rdev)!=KTOOL_MTD_MAJOR||
	   (minor(st.st_rdev)&1)||minor(st.st_rdev)/2!=index)return 0;
	if((fd=open(path,O_RDONLY))<0)return 0;
	next=realloc(*devices,(*count+1)*sizeof(**devices));
	if(!next){close(fd);return -1;}
	*devices=next;
	memset(&next[*count],0,sizeof(next[*count]));
	strlcpy(next[*count].path,path,sizeof(next[*count].path));
	next[*count].index=index;
	if(ktool_mtd_get_info(fd,&next[*count].info)<0){close(fd);return 0;}
	close(fd),(*count)++;
	return 0;
}

int ktool_mtd_scan(ktool_mtd_device**devices,size_t*count){
	union{uint64_t alignment;char bytes[2048];}buffer;
	ssize_t length,offset;
	int fd;
	if(!devices||!count){errno=EINVAL;return -1;}
	*devices=NULL,*count=0;
	if((fd=open("/dev",O_RDONLY|O_DIRECTORY))<0)return -1;
	while((length=getdents64(fd,buffer.bytes,sizeof(buffer.bytes)))>0){
		for(offset=0;offset<length;){
			struct linux_dirent64*entry;
			unsigned index;
			if((size_t)(length-offset)<offsetof(struct linux_dirent64,name)){
				errno=EIO;goto fail;
			}
			entry=(void*)(buffer.bytes+offset);
			if(entry->reclen<offsetof(struct linux_dirent64,name)+1||
			   entry->reclen>(size_t)(length-offset)||(entry->reclen&7)||
			   !memchr(entry->name,0,
			   entry->reclen-offsetof(struct linux_dirent64,name))){
				errno=EIO;goto fail;
			}
			offset+=entry->reclen;
			if(mtd_node_index(entry->name,&index)&&
			   append_device(devices,count,entry->name,index)<0)goto fail;
		}
	}
	if(length<0)goto fail;
	close(fd);
	for(size_t i=1;i<*count;i++){
		ktool_mtd_device item=(*devices)[i];
		size_t at=i;
		while(at&&(*devices)[at-1].index>item.index){
			(*devices)[at]=(*devices)[at-1],at--;
		}
		(*devices)[at]=item;
	}
	return 0;
	fail:
	close(fd),free(*devices),*devices=NULL,*count=0;
	return -1;
}

void ktool_mtd_scan_free(ktool_mtd_device*devices){free(devices);}

bool ktool_mtd_parse_size(const char*value,uint64_t*out){
	unsigned long long parsed,multiplier=1;
	char*end;
	if(!value||!*value||*value=='-')return false;
	errno=0;
	parsed=strtoull(value,&end,0);
	if(errno||end==value)return false;
	if(*end){
		if((end[0]=='k'||end[0]=='K')&&!end[1])multiplier=1024;
		else if((end[0]=='m'||end[0]=='M')&&!end[1])multiplier=1024*1024;
		else if((end[0]=='g'||end[0]=='G')&&!end[1])multiplier=1024ULL*1024*1024;
		else return false;
	}
	if(parsed>UINT64_MAX/multiplier)return false;
	if(out)*out=(uint64_t)parsed*multiplier;
	return true;
}

int ktool_mtd_seek(int fd,uint64_t offset){
	if(offset>INT64_MAX){errno=EOVERFLOW;return -1;}
	return lseek(fd,(off_t)offset,SEEK_SET)<0?-1:0;
}

int ktool_mtd_read_full(int fd,void*buffer,size_t length){
	char*at=buffer;
	while(length){
		ssize_t done=read(fd,at,length);
		if(done<0&&errno==EINTR)continue;
		if(done<=0){if(!done)errno=EIO;return -1;}
		at+=done,length-=(size_t)done;
	}
	return 0;
}

int ktool_mtd_erase(int fd,uint64_t start,uint64_t length){
	struct erase_info_user64 erase={.start=start,.length=length};
	return ioctl(fd,MEMERASE64,&erase);
}

const char*ktool_mtd_type_name(uint8_t type){
	switch(type){
		case MTD_RAM:return "ram";
		case MTD_ROM:return "rom";
		case MTD_NORFLASH:return "nor";
		case MTD_NANDFLASH:return "nand";
		case MTD_DATAFLASH:return "dataflash";
		case MTD_UBIVOLUME:return "ubi";
		case MTD_MLCNANDFLASH:return "mlc-nand";
		default:return "unknown";
	}
}

char*ktool_mtd_format_size(
	char*buffer,size_t size,uint64_t value,bool bytes,bool si
){
	static const char*binary[]={"B","KiB","MiB","GiB","TiB"};
	static const char*decimal[]={"B","kB","MB","GB","TB"};
	const char**units=si?decimal:binary;
	uint64_t scale=si?1000:1024,unit=1;
	unsigned index=0;
	if(bytes||value<scale)snprintf(buffer,size,"%llu",(unsigned long long)value);
	else{
		while(index+1<ARRAY_SIZE(binary)&&value/unit>=scale)
			unit*=scale,index++;
		snprintf(buffer,size,"%llu.%llu%s",(unsigned long long)(value/unit),
			(unsigned long long)((value%unit)*10/unit),units[index]);
	}
	return buffer;
}
