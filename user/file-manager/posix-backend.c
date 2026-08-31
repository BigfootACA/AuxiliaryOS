/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"file-manager-private.h"
#include<errno.h>
#include<fcntl.h>
#include<stddef.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/stat.h>
#include<sys/wait.h>

#define FILE_MANAGER_DIRECTORY_BUFFER 4096U
#define FILE_MANAGER_COPY_BUFFER      65536U
#define FILE_MANAGER_RECURSION_MAX    64U

typedef struct file_manager_dirent64 file_manager_dirent64;
typedef struct file_manager_posix_directory file_manager_posix_directory;

struct file_manager_dirent64{
	uint64_t inode;
	int64_t offset;
	uint16_t record_length;
	uint8_t type;
	char name[];
};

struct file_manager_posix_directory{
	int fd;
	size_t buffer_offset;
	size_t buffer_length;
	bool eof;
	char path[GUI_FILE_MANAGER_PATH_MAX];
	char full_path[GUI_FILE_MANAGER_PATH_MAX];
	uint8_t buffer[FILE_MANAGER_DIRECTORY_BUFFER];
};

static gui_file_manager_entry_type file_manager_mode_type(uint32_t mode){
	if(S_ISREG(mode))return GUI_FILE_MANAGER_ENTRY_FILE;
	if(S_ISDIR(mode))return GUI_FILE_MANAGER_ENTRY_DIRECTORY;
	if(S_ISLNK(mode))return GUI_FILE_MANAGER_ENTRY_SYMLINK;
	if(S_ISCHR(mode)||S_ISBLK(mode))return GUI_FILE_MANAGER_ENTRY_DEVICE;
	if(S_ISFIFO(mode))return GUI_FILE_MANAGER_ENTRY_FIFO;
	if(S_ISSOCK(mode))return GUI_FILE_MANAGER_ENTRY_SOCKET;
	return GUI_FILE_MANAGER_ENTRY_UNKNOWN;
}

static int file_manager_posix_directory_open(
	void*opaque,const char*path,void**handle
){
	file_manager_posix_directory*directory;
	int fd;
	(void)opaque;
	if(!path||!handle){errno=EINVAL;return -1;}
	if(strnlen(path,GUI_FILE_MANAGER_PATH_MAX)>=GUI_FILE_MANAGER_PATH_MAX){
		errno=ENAMETOOLONG;
		return -1;
	}
	if((fd=open(path,O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)return -1;
	if(!(directory=calloc(1,sizeof(*directory)))){
		int saved=errno;
		close(fd),errno=saved;
		return -1;
	}
	directory->fd=fd;
	strcpy(directory->path,path);
	*handle=directory;
	return 0;
}

static int file_manager_posix_directory_close(void*opaque,void*handle){
	file_manager_posix_directory*directory=handle;
	int result,saved;
	(void)opaque;
	if(!directory){errno=EINVAL;return -1;}
	result=close(directory->fd),saved=errno;
	free(directory);
	if(result<0)errno=saved;
	return result;
}

static int file_manager_posix_refill(file_manager_posix_directory*directory){
	ssize_t length;
	if(directory->eof)return 0;
	do length=getdents64(
		directory->fd,directory->buffer,sizeof(directory->buffer)
	);while(length<0&&errno==EINTR);
	if(length<0)return -1;
	directory->buffer_offset=0;
	directory->buffer_length=(size_t)length;
	if(!length)directory->eof=true;
	return length?1:0;
}

static int file_manager_posix_next_name(
	file_manager_posix_directory*directory,const char**name,uint64_t*inode
){
	const size_t minimum=offsetof(file_manager_dirent64,name)+1;
	for(;;){
		file_manager_dirent64*entry;
		size_t remaining,name_space,name_length;
		char*terminator;
		if(directory->buffer_offset>=directory->buffer_length){
			int result=file_manager_posix_refill(directory);
			if(result<=0)return result;
		}
		remaining=directory->buffer_length-directory->buffer_offset;
		if(remaining<minimum){errno=EIO;return -1;}
		entry=(void*)(directory->buffer+directory->buffer_offset);
		if(entry->record_length<minimum||entry->record_length>remaining){
			errno=EIO;
			return -1;
		}
		directory->buffer_offset+=entry->record_length;
		name_space=entry->record_length-offsetof(file_manager_dirent64,name);
		if(!(terminator=memchr(entry->name,'\0',name_space))){errno=EIO;return -1;}
		name_length=(size_t)(terminator-entry->name);
		if(!name_length||name_length>=GUI_FILE_MANAGER_NAME_MAX){
			if(!name_length){errno=EIO;return -1;}
			errno=ENAMETOOLONG;
			return -1;
		}
		if(!strcmp(entry->name,".")||!strcmp(entry->name,".."))continue;
		*name=entry->name,*inode=entry->inode;
		return 1;
	}
}

static int file_manager_posix_fill_entry(
	file_manager_posix_directory*directory,const char*name,uint64_t inode,
	gui_file_manager_entry*entry
){
	struct stat status;
	if(gui_file_manager_path_join(
		directory->path,name,directory->full_path,sizeof(directory->full_path)
	)<0)return -1;
	if(lstat(directory->full_path,&status)<0)return -1;
	*entry=(gui_file_manager_entry){
		.type=file_manager_mode_type(status.st_mode),
		.mode=status.st_mode,
		.inode=status.st_ino?:inode,
		.size=status.st_size>0?(uint64_t)status.st_size:0,
		.modified=status.st_mtime,
	};
	strcpy(entry->name,name);
	return 0;
}

static int file_manager_posix_directory_read(
	void*opaque,void*handle,gui_file_manager_entry*entries,
	size_t capacity,size_t*count,bool*done
){
	file_manager_posix_directory*directory=handle;
	size_t produced=0;
	(void)opaque;
	if(!directory||(!entries&&capacity)||!capacity||!count||!done){
		errno=EINVAL;
		return -1;
	}
	while(produced<capacity){
		const char*name;
		uint64_t inode;
		int result=file_manager_posix_next_name(directory,&name,&inode);
		if(result<0)return -1;
		if(!result)break;
		if(file_manager_posix_fill_entry(
			directory,name,inode,&entries[produced]
		)<0){
			if(errno==ENOENT)continue;
			return -1;
		}
		produced++;
	}
	if(produced==capacity&&!directory->eof&&
		directory->buffer_offset>=directory->buffer_length){
		int result=file_manager_posix_refill(directory);
		if(result<0)return -1;
	}
	*count=produced;
	*done=directory->eof;
	return 0;
}

static int file_manager_posix_make_directory(void*opaque,const char*path){
	(void)opaque;
	return mkdir(path,0777);
}

static int file_manager_posix_rename(
	void*opaque,const char*source,const char*destination
){
	(void)opaque;
	return rename(source,destination);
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

static int file_manager_copy_symlink(
	const char*source,const char*destination
){
	char*target;
	ssize_t length;
	int result;
	if(!(target=malloc(GUI_FILE_MANAGER_PATH_MAX)))return -1;
	length=readlink(source,target,GUI_FILE_MANAGER_PATH_MAX-1);
	if(length<0){free(target);return -1;}
	target[length]='\0';
	result=symlink(target,destination);
	free(target);
	return result;
}

static int file_manager_remove_tree(const char*path,unsigned depth);

static int file_manager_copy_tree(
	const char*source,const char*destination,unsigned depth
){
	const gui_file_manager_backend_ops*backend=gui_file_manager_posix_backend();
	gui_file_manager_entry entry;
	struct stat status;
	void*directory=NULL;
	char*child_source=NULL,*child_destination=NULL;
	bool done=false;
	bool destination_created=false;
	size_t count;
	int result=-1,saved;
	if(depth>FILE_MANAGER_RECURSION_MAX){errno=ELOOP;return -1;}
	if(lstat(source,&status)<0)return -1;
	if(S_ISREG(status.st_mode))return file_manager_copy_regular(
		source,destination,status.st_mode
	);
	if(S_ISLNK(status.st_mode))return file_manager_copy_symlink(source,destination);
	if(!S_ISDIR(status.st_mode)){errno=EOPNOTSUPP;return -1;}
	if(mkdir(destination,status.st_mode&0777)<0)return -1;
	destination_created=true;
	if(!(child_source=malloc(GUI_FILE_MANAGER_PATH_MAX))||
		!(child_destination=malloc(GUI_FILE_MANAGER_PATH_MAX)))goto out;
	if(backend->directory_open(NULL,source,&directory)<0)goto out;
	while(!done){
		count=0;
		if(backend->directory_read(
			NULL,directory,&entry,1,&count,&done
		)<0)goto out;
		if(!count)continue;
		if(gui_file_manager_path_join(
			source,entry.name,child_source,GUI_FILE_MANAGER_PATH_MAX
		)<0||gui_file_manager_path_join(
			destination,entry.name,child_destination,GUI_FILE_MANAGER_PATH_MAX
		)<0||file_manager_copy_tree(
			child_source,child_destination,depth+1
		)<0)goto out;
	}
	result=0;
out:
	saved=errno;
	if(directory&&backend->directory_close(NULL,directory)<0&&result==0)
		result=-1,saved=errno;
	free(child_source),free(child_destination);
	if(result<0&&destination_created){
		(void)file_manager_remove_tree(destination,0);
	}
	errno=saved;
	return result;
}

static int file_manager_posix_copy(
	void*opaque,const char*source,const char*destination,
	gui_file_manager_entry_type type
){
	(void)opaque,(void)type;
	return file_manager_copy_tree(source,destination,0);
}

static int file_manager_remove_tree(const char*path,unsigned depth){
	const gui_file_manager_backend_ops*backend=gui_file_manager_posix_backend();
	gui_file_manager_entry entry;
	struct stat status;
	void*directory=NULL;
	char*child=NULL;
	bool done=false;
	size_t count;
	int result=-1,saved;
	if(depth>FILE_MANAGER_RECURSION_MAX){errno=ELOOP;return -1;}
	if(lstat(path,&status)<0)return -1;
	if(!S_ISDIR(status.st_mode)||S_ISLNK(status.st_mode))return unlink(path);
	if(!(child=malloc(GUI_FILE_MANAGER_PATH_MAX)))return -1;
	if(backend->directory_open(NULL,path,&directory)<0)goto out;
	while(!done){
		count=0;
		if(backend->directory_read(
			NULL,directory,&entry,1,&count,&done
		)<0)goto out;
		if(!count)continue;
		if(gui_file_manager_path_join(
			path,entry.name,child,GUI_FILE_MANAGER_PATH_MAX
		)<0||file_manager_remove_tree(child,depth+1)<0)goto out;
	}
	if(backend->directory_close(NULL,directory)<0){directory=NULL;goto out;}
	directory=NULL;
	result=rmdir(path);
out:
	saved=errno;
	if(directory)(void)backend->directory_close(NULL,directory);
	free(child);
	errno=saved;
	return result;
}

static int file_manager_posix_remove(
	void*opaque,const char*path,gui_file_manager_entry_type type
){
	(void)opaque,(void)type;
	return file_manager_remove_tree(path,0);
}

static int file_manager_posix_open_path(
	void*opaque,const char*path,gui_file_manager_entry_type type
){
	const file_manager_posix_context*context=opaque;
	gui_app_launcher_options defaults={0};
	int report[2],child_error=0,saved;
	ssize_t length;
	pid_t child;
	(void)type;
	if(pipe2(report,O_CLOEXEC)<0)return -1;
	child=fork();
	if(child<0){saved=errno;close(report[0]),close(report[1]);errno=saved;return -1;}
	if(!child){
		const gui_app_launcher_options*options=context?&context->launcher:&defaults;
		close(report[0]);
		if(gui_app_launcher_open(path,options)<0){
			child_error=errno?:EIO;
			do length=write(report[1],&child_error,sizeof(child_error));
			while(length<0&&errno==EINTR);
		}
		_exit(127);
	}
	close(report[1]);
	do length=read(report[0],&child_error,sizeof(child_error));while(length<0&&errno==EINTR);
	saved=errno;
	(void)close(report[0]);
	if(!length)return 0;
	do child=waitpid(child,NULL,0);while(child<0&&errno==EINTR);
	if(length==(ssize_t)sizeof(child_error)){errno=child_error?:EIO;return -1;}
	errno=length<0?saved:EIO;
	return -1;
}

void file_manager_posix_context_init(
	file_manager_posix_context*context,unsigned output
){
	if(!context)return;
	*context=(file_manager_posix_context){
		.launcher={
			.display=output,
			.pass_display=true,
		},
	};
}

const gui_file_manager_backend_ops*gui_file_manager_posix_backend(void){
	static const gui_file_manager_backend_ops operations={
		.directory_open=file_manager_posix_directory_open,
		.directory_read=file_manager_posix_directory_read,
		.directory_close=file_manager_posix_directory_close,
		.make_directory=file_manager_posix_make_directory,
		.rename_path=file_manager_posix_rename,
		.copy_path=file_manager_posix_copy,
		.remove_path=file_manager_posix_remove,
		.open_path=file_manager_posix_open_path,
	};
	return &operations;
}
