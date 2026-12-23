/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"block-common.h"
#include<install-partition.h>
#include<install/protected-partition.h>

typedef struct linux_dirent64{
	uint64_t ino;
	int64_t off;
	uint16_t reclen;
	uint8_t type;
	char name[];
}linux_dirent64;

static_assert(offsetof(linux_dirent64,name)==19,
	"Linux getdents64 name offset mismatch");

static bool all_lower(const char*value,const char**end){
	const char*at=value;
	while(*at>='a'&&*at<='z')at++;
	if(end)*end=at;
	return at!=value;
}

static bool all_digits(const char*value){
	if(!*value)return false;
	for(;*value;value++)if(!isdigit((unsigned char)*value))return false;
	return true;
}

static void conventional_parent(ktool_block_device*device){
	const char*at;
	size_t length;
	if(!strncmp(device->name,"sd",2)&&all_lower(device->name+2,&at)){
		device->scsi=major(device->stat.st_rdev)==8;
		if(all_digits(at))length=(size_t)(at-device->name);
		else return;
	}else if(!strncmp(device->name,"vd",2)&&all_lower(device->name+2,&at)){
		device->virtio=major(device->stat.st_rdev)==254;
		if(all_digits(at))length=(size_t)(at-device->name);
		else return;
	}else if(!strncmp(device->name,"xvd",3)&&all_lower(device->name+3,&at)){
		device->virtio=true;
		if(all_digits(at))length=(size_t)(at-device->name);
		else return;
	}else if(!strncmp(device->name,"nvme",4)){
		const char*n=strchr(device->name+4,'n');
		const char*p=n?strchr(n+1,'p'):NULL;
		if(!n||n==device->name+4||!p||p==n+1||!all_digits(p+1)){
			device->nvme=n&&n!=device->name+4&&all_digits(n+1);
			return;
		}
		for(at=device->name+4;at<n;at++)if(!isdigit((unsigned char)*at))return;
		for(at=n+1;at<p;at++)if(!isdigit((unsigned char)*at))return;
		device->nvme=true,length=(size_t)(p-device->name);
	}else if(!strncmp(device->name,"mmcblk",6)){
		const char*p=strchr(device->name+6,'p');
		if(!p||p==device->name+6||!all_digits(p+1))return;
		for(at=device->name+6;at<p;at++)if(!isdigit((unsigned char)*at))return;
		length=(size_t)(p-device->name);
	}else return;
	if(length>=sizeof(device->parent))return;
	memcpy(device->parent,device->name,length);
	device->parent[length]=0,device->partition=true;
}

static int make_path(char*out,size_t size,const char*root,const char*spec){
	int used;
	if(!root||!*root)root="/";
	if(!spec||!*spec){errno=EINVAL;return -1;}
	if(spec[0]=='/'){
		if(!strcmp(root,"/"))used=snprintf(out,size,"%s",spec);
		else used=snprintf(out,size,"%s%s",root,spec);
	}else{
		if(!strcmp(root,"/"))used=snprintf(out,size,"/dev/%s",spec);
		else used=snprintf(out,size,"%s/dev/%s",root,spec);
	}
	if(used<0||(size_t)used>=size){errno=ENAMETOOLONG;return -1;}
	return 0;
}

int ktool_block_load(const char*root,const char*spec,ktool_block_device*device){
	const char*base;
	int fd,setting;
	if(!device){errno=EINVAL;return -1;}
	memset(device,0,sizeof(*device));
	if(make_path(device->path,sizeof(device->path),root,spec)<0)return -1;
	if(stat(device->path,&device->stat)<0)return -1;
	if(!S_ISBLK(device->stat.st_mode)){errno=ENOTBLK;return -1;}
	base=ktool_basename(device->path);
	if(!*base||strlen(base)>=sizeof(device->name)){errno=ENAMETOOLONG;return -1;}
	strlcpy(device->name,base,sizeof(device->name));
	conventional_parent(device);
	if((fd=open(device->path,O_RDONLY))<0)return 0;
	if(ioctl(fd,KTOOL_BLKGETSIZE64,&device->size)==0)device->have_size=true;
	if(ioctl(fd,KTOOL_BLKSSZGET,&setting)==0&&setting>0)
		device->logical_sector=(unsigned)setting,device->have_logical_sector=true;
	if(ioctl(fd,KTOOL_BLKROGET,&setting)==0)
		device->read_only=setting!=0,device->have_read_only=true;
	close(fd);
	return 0;
}

int ktool_block_open(const char*spec,int flags,ktool_block_device*device){
	int fd;
	if(!device||!spec||!*spec){errno=EINVAL;return -1;}
	if(ktool_block_load("/",spec,device)<0)return -1;
	if((fd=open(device->path,flags|O_CLOEXEC))<0)return -1;
	if(!device->have_size){
		if(ioctl(fd,KTOOL_BLKGETSIZE64,&device->size)<0){
			int saved=errno;
			close(fd),errno=saved;
			return -1;
		}
		device->have_size=true;
	}
	if(!device->have_logical_sector){
		int sector;
		if(ioctl(fd,KTOOL_BLKSSZGET,&sector)==0&&sector>0)
			device->logical_sector=(unsigned)sector,
			device->have_logical_sector=true;
	}
	if(!device->have_read_only){
		int readonly;
		if(ioctl(fd,KTOOL_BLKROGET,&readonly)==0)
			device->read_only=readonly!=0,device->have_read_only=true;
	}
	return fd;
}

int ktool_block_validate_range(const ktool_block_device*device,uint64_t offset,
	uint64_t length,bool aligned){
	uint64_t end;
	unsigned sector;
	if(!device||!device->have_size){errno=ENOSYS;return -1;}
	if(offset>device->size||length>device->size-offset){errno=EFBIG;return -1;}
	sector=device->have_logical_sector?device->logical_sector:512U;
	if(aligned&&((offset%sector)||(length%sector))){errno=EINVAL;return -1;}
	if(__builtin_add_overflow(offset,length,&end)){errno=EOVERFLOW;return -1;}
	(void)end;
	return 0;
}

int ktool_block_query_fd(int fd,install_block_target_info*info){
	if(!info)return errno=EINVAL,-1;
	memzero(info,sizeof(*info));
	if(ioctl(fd,INSTALL_BLOCK_QUERY,info)<0)return -1;
	if(info->version!=INSTALL_BLOCK_QUERY_VERSION)return errno=EPROTO,-1;
	return 0;
}

int ktool_block_policy_check_fd(int fd){
	install_block_target_info info;
	install_partition_identity identity={0};
	size_t label_length;
	if(fd<0)return errno=EBADF,-1;
	if(ktool_block_query_fd(fd,&info)<0)return errno=EPERM,-1;
	label_length=strnlen(info.label,sizeof(info.label));
	if(!(info.flags&INSTALL_BLOCK_TARGET_HAS_PARENT)||!info.scheme||
	   !label_length||!info.parent[0]||
	   install_protected_partition_guid_is_zero(info.type_guid)){
		errno=EPERM;
		return -1;
	}
	identity.label=info.label;
	identity.label_length=label_length;
	identity.has_parent=true;
	identity.type_guid=info.type_guid;
	identity.unique_guid=info.unique_guid;
	return install_partition_check(&identity,NULL);
}

int ktool_block_policy_check(const char*spec){
	int fd,r;
	if(!spec||!*spec)return errno=EINVAL,-1;
	if((fd=open(spec,O_RDONLY|O_CLOEXEC))<0)return -1;
	r=ktool_block_policy_check_fd(fd);
	close(fd);
	return r;
}

static int append_device(ktool_block_device**devices,size_t*count,
	const char*root,const char*name){
	ktool_block_device item,*next;
	struct stat st;
	char path[256];
	if(make_path(path,sizeof(path),root,name)<0)return -1;
	if(lstat(path,&st)<0||!S_ISBLK(st.st_mode))return 0;
	if(ktool_block_load(root,name,&item)<0){
		if(errno==ENOTBLK||errno==ENOENT)return 0;
		return 0;
	}
	if(*count==(size_t)-1/sizeof(**devices)){errno=ENOMEM;return -1;}
	if(!(next=realloc(*devices,(*count+1)*sizeof(**devices))))return -1;
	*devices=next,next[(*count)++]=item;
	return 0;
}

int ktool_block_scan(const char*root,ktool_block_device**devices,size_t*count){
	union{uint64_t alignment;char bytes[2048];}buffer;
	char directory[256];
	ssize_t length,offset;
	int fd,used;
	if(!devices||!count){errno=EINVAL;return -1;}
	*devices=NULL,*count=0;
	if(!root||!*root)root="/";
	used=!strcmp(root,"/")?snprintf(directory,sizeof(directory),"/dev"):
		snprintf(directory,sizeof(directory),"%s/dev",root);
	if(used<0||(size_t)used>=sizeof(directory)){errno=ENAMETOOLONG;return -1;}
	if((fd=open(directory,O_RDONLY|O_DIRECTORY))<0)return -1;
	while((length=getdents64(fd,buffer.bytes,sizeof(buffer.bytes)))>0)
		for(offset=0;offset<length;){
			linux_dirent64*entry;
			if((size_t)(length-offset)<offsetof(linux_dirent64,name)){
				errno=EIO;goto fail;
			}
			entry=(linux_dirent64*)(buffer.bytes+offset);
			if(entry->reclen<offsetof(linux_dirent64,name)+1||
			   entry->reclen>(size_t)(length-offset)||(entry->reclen&7)||
			   !memchr(entry->name,0,entry->reclen-
			   offsetof(linux_dirent64,name))){errno=EIO;goto fail;}
			offset+=entry->reclen;
			if(!strcmp(entry->name,".")||!strcmp(entry->name,".."))continue;
			if(append_device(devices,count,root,entry->name)<0)goto fail;
		}
	if(length<0)goto fail;
	close(fd),ktool_block_sort(*devices,*count);
	return 0;
	fail:
	close(fd),free(*devices),*devices=NULL,*count=0;
	return -1;
}

void ktool_block_sort(ktool_block_device*devices,size_t count){
	for(size_t i=1;i<count;i++){
		ktool_block_device item=devices[i];
		size_t at=i;
		while(at&&(major(devices[at-1].stat.st_rdev)>major(item.stat.st_rdev)||
		   (major(devices[at-1].stat.st_rdev)==major(item.stat.st_rdev)&&
		   minor(devices[at-1].stat.st_rdev)>minor(item.stat.st_rdev)))){
			devices[at]=devices[at-1],at--;
		}
		devices[at]=item;
	}
}

void ktool_block_free(ktool_block_device*devices){free(devices);}

bool ktool_block_is_empty(const ktool_block_device*device){
	return device&&device->have_size&&!device->size;
}

unsigned ktool_block_rounded_fraction(uint64_t remainder,uint64_t unit,
	unsigned scale){
	uint64_t divisor=(uint64_t)scale*2;
	unsigned result=0;
	if(!unit||!scale)return 0;
	while(result<scale){
		unsigned multiplier=result*2+1;
		uint64_t quotient=unit/divisor,rest=unit%divisor;
		uint64_t threshold=quotient*multiplier+
			(rest*multiplier+divisor-1)/divisor;
		if(remainder<threshold)break;
		result++;
	}
	return result;
}

char*ktool_block_format_size(char*buffer,size_t size,uint64_t value,
	bool bytes,bool decimal){
	static const char*binary[]={"B","K","M","G","T","P","E"};
	static const char*si[]={"B","kB","MB","GB","TB","PB","EB"};
	const char**units=decimal?si:binary;
	uint64_t scale=decimal?1000:1024,unit=1,whole,rem,tenth;
	unsigned index=0;
	if(bytes){snprintf(buffer,size,"%llu",(unsigned long long)value);return buffer;}
	while(index+1<ARRAY_SIZE(binary)&&value/unit>=scale)unit*=scale,index++;
	whole=value/unit,rem=value%unit;
	if(!index||!rem)snprintf(buffer,size,"%llu%s",(unsigned long long)whole,
		units[index]);
	else{
		tenth=ktool_block_rounded_fraction(rem,unit,10);
		if(tenth>=10)whole++,tenth=0;
		if(tenth)snprintf(buffer,size,"%llu.%llu%s",(unsigned long long)whole,
			(unsigned long long)tenth,units[index]);
		else snprintf(buffer,size,"%llu%s",(unsigned long long)whole,units[index]);
	}
	return buffer;
}

char*ktool_block_format_mode(char*buffer,size_t size,uint32_t mode){
	static const uint32_t bits[]={S_IRUSR,S_IWUSR,S_IXUSR,S_IRGRP,S_IWGRP,
		S_IXGRP,S_IROTH,S_IWOTH,S_IXOTH};
	static const char names[]="rwxrwxrwx";
	if(size<11)return NULL;
	buffer[0]=S_ISBLK(mode)?'b':'?';
	for(size_t i=0;i<ARRAY_SIZE(bits);i++)buffer[i+1]=(mode&bits[i])?names[i]:'-';
	buffer[10]=0;
	return buffer;
}
