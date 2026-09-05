/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"session.h"
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/window.h>

#define DESKTOP_SESSION_DIRECTORY_BUFFER 2048U
#define DESKTOP_SESSION_DISPLAY_INITIAL_CAPACITY 4U

typedef struct desktop_session_dirent64{
	uint64_t inode;
	int64_t offset;
	uint16_t record_length;
	uint8_t type;
	char name[];
}desktop_session_dirent64;

static int session_directory_open(void*opaque,const char*path){
	(void)opaque;
	return open(path,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
}

static ssize_t session_directory_read(
	void*opaque,int fd,void*buffer,size_t length
){
	(void)opaque;
	return getdents64(fd,buffer,length);
}

static int session_directory_close(void*opaque,int fd){
	(void)opaque;
	return close(fd);
}

static const desktop_session_directory_ops session_posix_directory={
	.open=session_directory_open,
	.read=session_directory_read,
	.close=session_directory_close,
};

static bool session_has_display(
	const desktop_session_options*options,unsigned display
){
	for(size_t index=0;index<options->display_count;index++)
		if(options->displays[index].id==display)return true;
	return false;
}

bool desktop_session_display_name_parse(const char*name,unsigned*display){
	char*end;
	const char*digit;
	unsigned long value;
	if(!name||!display||strncmp(name,"window",6)||!name[6])return false;
	for(digit=name+6;*digit;digit++)if(*digit<'0'||*digit>'9')return false;
	errno=0;
	value=strtoul(name+6,&end,10);
	if(errno||end==name+6||*end||value>WINDOW_OUTPUT_INDEX_MAX)return false;
	*display=(unsigned)value;
	return true;
}

int desktop_session_display_add(
	desktop_session_options*options,const char*text,unsigned display
){
	desktop_session_display*displays;
	size_t capacity,length;
	if(!options||!text||!text[0]||display>WINDOW_OUTPUT_INDEX_MAX){errno=EINVAL;return -1;}
	length=strlen(text);
	if(length>=sizeof(options->displays[0].text)){errno=ENAMETOOLONG;return -1;}
	if(session_has_display(options,display)){errno=EEXIST;return -1;}
	if(options->display_count==SIZE_MAX){errno=EOVERFLOW;return -1;}
	if(options->display_count==options->display_capacity){
		capacity=options->display_capacity?:DESKTOP_SESSION_DISPLAY_INITIAL_CAPACITY;
		while(capacity<=options->display_count){
			if(capacity>SIZE_MAX/2U){capacity=options->display_count+1U;break;}
			capacity*=2U;
		}
		if(capacity>SIZE_MAX/sizeof(*displays)){errno=EOVERFLOW;return -1;}
		if(!(displays=realloc(options->displays,capacity*sizeof(*displays))))return -1;
		options->displays=displays,options->display_capacity=capacity;
	}
	options->displays[options->display_count]=(desktop_session_display){.id=display};
	memcpy(options->displays[options->display_count].text,text,length+1U);
	options->display_count++;
	return 0;
}

static void session_sort_displays(desktop_session_options*options){
	for(size_t index=1;index<options->display_count;index++){
		desktop_session_display display=options->displays[index];
		size_t position=index;
		while(position&&display.id<options->displays[position-1U].id){
			options->displays[position]=options->displays[position-1U];
			position--;
		}
		options->displays[position]=display;
	}
}

static int session_validate_input_displays(const desktop_session_options*options){
	for(size_t index=0;index<options->input_count;index++)
		if(options->inputs[index].display_bound&&
			!session_has_display(options,options->inputs[index].display_id)){
			errno=EINVAL;
			return -1;
		}
	return 0;
}

static void session_clear_displays(desktop_session_options*options){
	free(options->displays);
	options->displays=NULL;
	options->display_count=0;
	options->display_capacity=0;
}

int desktop_session_discover_displays(
	desktop_session_options*options,
	const desktop_session_directory_ops*directory,void*opaque
){
	uint8_t buffer[DESKTOP_SESSION_DIRECTORY_BUFFER];
	ssize_t length;
	int fd,saved=0;
	if(!options){errno=EINVAL;return -1;}
	if(options->display_count)return session_validate_input_displays(options);
	if(!directory)directory=&session_posix_directory;
	if(!directory->open||!directory->read||!directory->close){errno=EINVAL;return -1;}
	if((fd=directory->open(opaque,"/dev"))<0)return -1;
	for(;;){
		do length=directory->read(opaque,fd,buffer,sizeof(buffer));while(length<0&&errno==EINTR);
		if(length<=0)break;
		for(size_t offset=0;offset<(size_t)length;){
			desktop_session_dirent64*entry=(void*)(buffer+offset);
			size_t minimum=offsetof(desktop_session_dirent64,name)+1U;
			size_t remaining=(size_t)length-offset,name_space;
			char text[DESKTOP_SESSION_DISPLAY_TEXT_MAX];
			unsigned display;
			int written;
			if(remaining<minimum||entry->record_length<minimum||entry->record_length>remaining){
				saved=EIO;
				goto out;
			}
			name_space=entry->record_length-offsetof(desktop_session_dirent64,name);
			if(!memchr(entry->name,'\0',name_space)){
				saved=EIO;
				goto out;
			}
			offset+=entry->record_length;
			if(!desktop_session_display_name_parse(entry->name,&display))continue;
			written=snprintf(text,sizeof(text),"%u",display);
			if(written<0||(size_t)written>=sizeof(text)){saved=EOVERFLOW;goto out;}
			if(desktop_session_display_add(options,text,display)<0&&errno!=EEXIST){
				saved=errno;
				goto out;
			}
		}
	}
	if(length<0)saved=errno;
out:
	if(directory->close(opaque,fd)<0&&!saved)saved=errno;
	if(!saved&&!options->display_count)saved=ENODEV;
	if(!saved){
		session_sort_displays(options);
		if(session_validate_input_displays(options)<0)saved=errno;
	}
	if(saved){
		session_clear_displays(options);
		errno=saved;
		return -1;
	}
	return 0;
}
