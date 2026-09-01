/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"posix-tree.h"
#include<gui/file-manager.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/stat.h>

#define FILE_MANAGER_TREE_INITIAL_CAPACITY 16U
#define FILE_MANAGER_COPY_BUFFER 65536U

typedef struct file_manager_tree_frame file_manager_tree_frame;

struct file_manager_tree_frame{
	void*directory;
	char*source;
	char*destination;
};

static int file_manager_tree_reserve(
	file_manager_tree_frame**frames,size_t*capacity,size_t required
){
	file_manager_tree_frame*next;
	size_t available=*capacity?:FILE_MANAGER_TREE_INITIAL_CAPACITY;
	if(required<=*capacity)return 0;
	while(available<required){
		if(available>SIZE_MAX/2U){available=required;break;}
		available*=2U;
	}
	if(available>SIZE_MAX/sizeof(*next)){errno=EOVERFLOW;return -1;}
	if(!(next=realloc(*frames,available*sizeof(*next))))return -1;
	*frames=next,*capacity=available;
	return 0;
}

static int file_manager_tree_frame_close(file_manager_tree_frame*frame){
	const gui_file_manager_backend_ops*backend=gui_file_manager_posix_backend();
	int result;
	if(!frame->directory)return 0;
	result=backend->directory_close(NULL,frame->directory);
	frame->directory=NULL;
	return result;
}

static void file_manager_tree_frame_release(file_manager_tree_frame*frame){
	if(frame->directory)
		(void)gui_file_manager_posix_backend()->directory_close(NULL,frame->directory);
	free(frame->source),free(frame->destination);
	*frame=(file_manager_tree_frame){0};
}

static void file_manager_tree_stack_release(file_manager_tree_frame*frames,size_t count){
	while(count)file_manager_tree_frame_release(&frames[--count]);
	free(frames);
}

static int file_manager_write_all(int fd,const uint8_t*buffer,size_t length){
	size_t offset=0;
	while(offset<length){
		ssize_t written=write(fd,buffer+offset,length-offset);
		if(written<0){if(errno==EINTR)continue;return -1;}
		if(!written){errno=EIO;return -1;}
		offset+=(size_t)written;
	}
	return 0;
}

static int file_manager_copy_regular(
	const char*source,const char*destination,uint32_t mode
){
	uint8_t*buffer=NULL;
	int input=-1,output=-1,result=-1,saved=0;
	if((input=open(source,O_RDONLY|O_CLOEXEC))<0)goto out;
	if((output=open(
		destination,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,mode&0777
	))<0)goto out;
	if(!(buffer=malloc(FILE_MANAGER_COPY_BUFFER)))goto out;
	for(;;){
		ssize_t length=read(input,buffer,FILE_MANAGER_COPY_BUFFER);
		if(length<0){if(errno==EINTR)continue;goto out;}
		if(!length)break;
		if(file_manager_write_all(output,buffer,(size_t)length)<0)goto out;
	}
	if(fsync(output)<0)goto out;
	result=0;
out:
	saved=errno;
	free(buffer);
	if(output>=0&&close(output)<0&&result==0)result=-1,saved=errno;
	if(input>=0&&close(input)<0&&result==0)result=-1,saved=errno;
	if(result<0&&output>=0)(void)unlink(destination);
	errno=saved;
	return result;
}

static int file_manager_copy_symlink(const char*source,const char*destination){
	char*target;
	ssize_t length;
	int result;
	if(!(target=malloc(GUI_FILE_MANAGER_PATH_MAX)))return -1;
	length=readlink(source,target,GUI_FILE_MANAGER_PATH_MAX-1U);
	if(length<0){free(target);return -1;}
	target[length]='\0';
	result=symlink(target,destination);
	free(target);
	return result;
}

static int file_manager_copy_push(
	file_manager_tree_frame**frames,size_t*count,size_t*capacity,
	const char*source,const char*destination,uint32_t mode
){
	const gui_file_manager_backend_ops*backend=gui_file_manager_posix_backend();
	file_manager_tree_frame frame={0};
	int saved;
	if(file_manager_tree_reserve(frames,capacity,*count+1U)<0)return -1;
	if(!(frame.source=strdup(source))||!(frame.destination=strdup(destination)))goto fail;
	if(mkdir(destination,mode&0777)<0)goto fail;
	if(backend->directory_open(NULL,source,&frame.directory)<0){
		saved=errno;
		(void)rmdir(destination);
		errno=saved;
		goto fail;
	}
	(*frames)[(*count)++]=frame;
	return 0;
fail:
	saved=errno;
	file_manager_tree_frame_release(&frame);
	errno=saved;
	return -1;
}

int file_manager_posix_tree_copy(const char*source,const char*destination){
	const gui_file_manager_backend_ops*backend=gui_file_manager_posix_backend();
	file_manager_tree_frame*frames=NULL;
	gui_file_manager_entry entry;
	struct stat status;
	char*child_source=NULL,*child_destination=NULL;
	size_t count=0,capacity=0,read_count;
	bool done,destination_created=false;
	int result=-1,saved;
	if(!source||!destination){errno=EINVAL;return -1;}
	if(lstat(source,&status)<0)return -1;
	if(S_ISREG(status.st_mode))return file_manager_copy_regular(source,destination,status.st_mode);
	if(S_ISLNK(status.st_mode))return file_manager_copy_symlink(source,destination);
	if(!S_ISDIR(status.st_mode)){errno=EOPNOTSUPP;return -1;}
	if(!(child_source=malloc(GUI_FILE_MANAGER_PATH_MAX))||
		!(child_destination=malloc(GUI_FILE_MANAGER_PATH_MAX)))goto out;
	if(file_manager_copy_push(
		&frames,&count,&capacity,source,destination,status.st_mode
	)<0)goto out;
	destination_created=true;
	while(count){
		file_manager_tree_frame*frame=&frames[count-1U];
		done=false,read_count=0;
		if(backend->directory_read(
			NULL,frame->directory,&entry,1,&read_count,&done
		)<0)goto out;
		if(!read_count){
			if(!done)continue;
			if(file_manager_tree_frame_close(frame)<0)goto out;
			file_manager_tree_frame_release(frame);
			count--;
			continue;
		}
		if(gui_file_manager_path_join(
			frame->source,entry.name,child_source,GUI_FILE_MANAGER_PATH_MAX
		)<0||gui_file_manager_path_join(
			frame->destination,entry.name,child_destination,GUI_FILE_MANAGER_PATH_MAX
		)<0||lstat(child_source,&status)<0)goto out;
		if(S_ISREG(status.st_mode)){
			if(file_manager_copy_regular(child_source,child_destination,status.st_mode)<0)goto out;
		}else if(S_ISLNK(status.st_mode)){
			if(file_manager_copy_symlink(child_source,child_destination)<0)goto out;
		}else if(S_ISDIR(status.st_mode)){
			if(file_manager_copy_push(
				&frames,&count,&capacity,child_source,child_destination,status.st_mode
			)<0)goto out;
		}else{
			errno=EOPNOTSUPP;
			goto out;
		}
	}
	result=0;
out:
	saved=errno;
	file_manager_tree_stack_release(frames,count);
	free(child_source),free(child_destination);
	if(result<0&&destination_created)(void)file_manager_posix_tree_remove(destination);
	errno=saved;
	return result;
}

static int file_manager_remove_push(
	file_manager_tree_frame**frames,size_t*count,size_t*capacity,const char*path
){
	const gui_file_manager_backend_ops*backend=gui_file_manager_posix_backend();
	file_manager_tree_frame frame={0};
	int saved;
	if(file_manager_tree_reserve(frames,capacity,*count+1U)<0)return -1;
	if(!(frame.source=strdup(path)))return -1;
	if(backend->directory_open(NULL,path,&frame.directory)<0){
		saved=errno;
		file_manager_tree_frame_release(&frame);
		errno=saved;
		return -1;
	}
	(*frames)[(*count)++]=frame;
	return 0;
}

int file_manager_posix_tree_remove(const char*path){
	const gui_file_manager_backend_ops*backend=gui_file_manager_posix_backend();
	file_manager_tree_frame*frames=NULL;
	gui_file_manager_entry entry;
	struct stat status;
	char*child=NULL;
	size_t count=0,capacity=0,read_count;
	bool done;
	int result=-1,saved;
	if(!path){errno=EINVAL;return -1;}
	if(lstat(path,&status)<0)return -1;
	if(!S_ISDIR(status.st_mode)||S_ISLNK(status.st_mode))return unlink(path);
	if(!(child=malloc(GUI_FILE_MANAGER_PATH_MAX)))goto out;
	if(file_manager_remove_push(&frames,&count,&capacity,path)<0)goto out;
	while(count){
		file_manager_tree_frame*frame=&frames[count-1U];
		done=false,read_count=0;
		if(backend->directory_read(
			NULL,frame->directory,&entry,1,&read_count,&done
		)<0)goto out;
		if(!read_count){
			if(!done)continue;
			if(file_manager_tree_frame_close(frame)<0)goto out;
			if(rmdir(frame->source)<0)goto out;
			file_manager_tree_frame_release(frame);
			count--;
			continue;
		}
		if(gui_file_manager_path_join(
			frame->source,entry.name,child,GUI_FILE_MANAGER_PATH_MAX
		)<0||lstat(child,&status)<0)goto out;
		if(S_ISDIR(status.st_mode)&&!S_ISLNK(status.st_mode)){
			if(file_manager_remove_push(&frames,&count,&capacity,child)<0)goto out;
		}else if(unlink(child)<0)goto out;
	}
	result=0;
out:
	saved=errno;
	file_manager_tree_stack_release(frames,count);
	free(child);
	errno=saved;
	return result;
}
