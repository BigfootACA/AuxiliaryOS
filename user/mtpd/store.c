// SPDX-License-Identifier: LGPL-3.0-or-later
#include<errno.h>
#include<fcntl.h>
#include<string.h>
#include<strings.h>
#include<sys/stat.h>
#include<unistd.h>
#include"mtp.h"

#define MTP_SCAN_LIMIT 4096U

struct linux_dirent64{
	uint64_t inode;
	int64_t offset;
	uint16_t length;
	uint8_t type;
	char name[];
};

_Static_assert(offsetof(struct linux_dirent64,name)==19,"Linux getdents64 name offset mismatch");

static uint16_t file_format(const char*name){
	const char*ext=strrchr(name,'.');
	if(!ext)return PTP_UNDEFINED;
	if(!strcasecmp(ext,".jpg")||!strcasecmp(ext,".jpeg"))return PTP_JPEG;
	if(!strcasecmp(ext,".png"))return PTP_PNG;
	return PTP_UNDEFINED;
}

static bool export_name(const char*name){
	size_t n=strlen(name);
	if(!n||n>=sizeof(((mtp_object*)0)->name)||name[0]=='.')return false;
	for(size_t i=0;i<n;i++)
		if((unsigned char)name[i]<32U||(unsigned char)name[i]>126U||
		   strchr("\\/:*?\"<>|",name[i]))return false;
	return true;
}

void mtp_close(mtp_session*s){
	for(unsigned i=0;i<s->count;i++)close(s->objects[i].fd);
	s->count=0;
	s->capacity=0;
	s->session=0;
	s->transaction=0;
	s->storage=false;
}

static void add_object(mtp_session*s,int dir,const char*name){
	struct stat st,opened;
	uint16_t format;
	int file;
	if(!export_name(name))return;
	format=file_format(name);
	if(!s->mtp&&format==PTP_UNDEFINED)return;
	if(fstatat(dir,name,&st,AT_SYMLINK_NOFOLLOW)<0||!S_ISREG(st.st_mode))return;
	file=openat(dir,name,O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
	if(file<0)return;
	if(fstat(file,&opened)<0||!S_ISREG(opened.st_mode)||st.st_dev!=opened.st_dev||
	   st.st_ino!=opened.st_ino||opened.st_size<0||opened.st_size>UINT32_MAX-MTP_HEADER){
		close(file);
		return;
	}
	mtp_object*object=&s->objects[s->count++];
	*object=(mtp_object){
		.fd=file,.format=format,.size=opened.st_size,.device=opened.st_dev,.inode=opened.st_ino,
	};
	memcpy(object->name,name,strlen(name)+1);
	s->capacity+=object->size;
}

int mtp_open(mtp_session*s){
	_Alignas(uint64_t) uint8_t records[1024];
	const size_t name_offset=offsetof(struct linux_dirent64,name);
	struct stat st;
	unsigned scanned=0;
	int fd,r=0;
	if(!s->directory)return 0;
	fd=open(s->directory,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	if(fd<0)return errno==ENOENT?0:errno;
	if(fstat(fd,&st)<0){r=errno;goto out;}
	if(st.st_uid||st.st_mode&0022){r=EACCES;goto out;}
	s->storage=true;
	while(scanned<MTP_SCAN_LIMIT&&s->count<MTP_MAX_OBJECTS){
		ssize_t n=getdents64(fd,records,sizeof(records));
		if(n<0&&errno==EINTR)continue;
		if(n<=0){r=n<0?errno:0;break;}
		for(size_t at=0;at<(size_t)n&&scanned<MTP_SCAN_LIMIT&&s->count<MTP_MAX_OBJECTS;scanned++){
			const struct linux_dirent64*entry=(const void*)(records+at);
			size_t remaining=n-at;
			if(remaining<=name_offset||entry->length<=name_offset||entry->length>remaining||
			   entry->length%8||!memchr(entry->name,0,entry->length-name_offset)){
				r=EIO;
				goto out;
			}
			add_object(s,fd,entry->name);
			at+=entry->length;
		}
	}
out:
	close(fd);
	if(r)mtp_close(s);
	return r;
}
