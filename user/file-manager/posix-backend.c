/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"file-manager-private.h"
#include"posix-tree.h"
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
	if(fstatat(directory->fd,name,&status,AT_SYMLINK_NOFOLLOW)<0)return -1;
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
		const char*name=NULL;
		uint64_t inode=0;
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

static int file_manager_posix_rename_new(const char*source,const char*destination){
	return renameat2(AT_FDCWD,source,AT_FDCWD,destination,RENAME_NOREPLACE);
}

static const char*file_manager_posix_leaf(const char*path){
	const char*slash=strrchr(path,'/');
	return slash?slash+1:path;
}

/* Writes the directory of path, ending in a slash if it has one, then name. */
static int file_manager_posix_sibling(const char*path,const char*name,char*output,size_t size){
	size_t length=(size_t)(file_manager_posix_leaf(path)-path),name_length=strlen(name);
	if(length>=size||name_length>=size-length){errno=ENAMETOOLONG;return -1;}
	memcpy(output,path,length);
	memcpy(output+length,name,name_length+1U);
	return 0;
}

/* Whether both names lead to one inode in one directory: 1, 0, or -1 and errno. */
static int file_manager_posix_same_entry(
	const char*source,const char*destination,char*buffer,size_t size
){
	struct stat from,to;
	if(lstat(source,&from)<0||lstat(destination,&to)<0)return -1;
	if(from.st_dev!=to.st_dev||from.st_ino!=to.st_ino)return 0;
	if(file_manager_posix_sibling(source,".",buffer,size)<0||stat(buffer,&from)<0||
		file_manager_posix_sibling(destination,".",buffer,size)<0||stat(buffer,&to)<0)return -1;
	return from.st_dev==to.st_dev&&from.st_ino==to.st_ino;
}

/*
 * A directory that ignores case finds the source itself under a name that only
 * changes case, so the source steps aside first. Neither step replaces a file.
 * If it can neither go on nor back, left keeps the name it stepped aside to.
 */
int file_manager_posix_rename_aside(
	const char*source,const char*destination,char*left,size_t size,
	file_manager_posix_rename_fn*rename_new
){
	char name[64];
	int result=-1,saved;
	for(unsigned attempt=0;attempt<16U;attempt++){
		snprintf(name,sizeof(name),".file-manager-rename-%ld-%u",(long)getpid(),attempt);
		if((result=file_manager_posix_sibling(source,name,left,size))<0)break;
		if((result=rename_new(source,left))==0||errno!=EEXIST)break;
	}
	saved=errno;
	if(result==0){
		if(rename_new(left,destination)==0)return 0;
		saved=errno;
		if(rename_new(left,source)<0){
			errno=saved;
			return -1;
		}
	}
	left[0]=0;
	errno=saved;
	return -1;
}

/*
 * Never replaces another entry: EEXIST when the name is taken. A filesystem
 * without RENAME_NOREPLACE reports its error rather than a plain rename().
 */
static int file_manager_posix_rename(
	void*opaque,const char*source,const char*destination,char*left
){
	int result;
	(void)opaque;
	if(file_manager_posix_rename_new(source,destination)==0)return 0;
	if(errno!=EEXIST)return -1;
	result=file_manager_posix_same_entry(source,destination,left,GUI_FILE_MANAGER_PATH_MAX);
	left[0]=0;
	if(result<0)return -1;
	if(!result){errno=EEXIST;return -1;}
	if(!strcmp(file_manager_posix_leaf(source),file_manager_posix_leaf(destination)))return 0;
	return file_manager_posix_rename_aside(
		source,destination,left,GUI_FILE_MANAGER_PATH_MAX,file_manager_posix_rename_new
	);
}

static int file_manager_posix_copy(
	void*opaque,const char*source,const char*destination,
	gui_file_manager_entry_type type
){
	(void)opaque,(void)type;
	return file_manager_posix_tree_copy(source,destination);
}

static int file_manager_posix_move(
	void*opaque,const char*source,const char*destination,
	gui_file_manager_entry_type type
){
	(void)opaque,(void)type;
	return file_manager_posix_tree_move(source,destination);
}

static int file_manager_posix_remove(
	void*opaque,const char*path,gui_file_manager_entry_type type
){
	(void)opaque,(void)type;
	return file_manager_posix_tree_remove(path);
}

static int file_manager_posix_open_path(
	void*opaque,const char*path,gui_file_manager_entry_type type
){
	const file_manager_posix_context*context=opaque;
	(void)type;
	return file_manager_posix_launch_open(context,path,false);
}

static int file_manager_posix_run_action(
	void*opaque,const char*path,gui_file_manager_backend_action action
){
	const file_manager_posix_context*context=opaque;
	char display[16];
	char*arguments[9];
	size_t count=0;
	int length;
	pid_t child;
	if(action!=GUI_FILE_MANAGER_BACKEND_MOUNT&&
	   action!=GUI_FILE_MANAGER_BACKEND_RAMDISK){errno=EINVAL;return -1;}
	arguments[count++]="/kifs/bin/mount-manager";
	if(context&&context->launcher.pass_display){
		length=snprintf(display,sizeof(display),"%u",context->launcher.display);
		if(length<0||(size_t)length>=sizeof(display)){errno=EOVERFLOW;return -1;}
		arguments[count++]="-d",arguments[count++]=display;
	}
	if(action==GUI_FILE_MANAGER_BACKEND_RAMDISK)
		arguments[count++]="--ramdisk";
	else{
		if(!path||!path[0]){errno=EINVAL;return -1;}
		arguments[count++]="--mount",arguments[count++]=(char*)path;
	}
	arguments[count]=NULL;
	child=fork();
	if(child<0)return -1;
	if(!child){execv(arguments[0],arguments);_exit(127);}
	return 0;
}

int file_manager_posix_launch_open(
	const file_manager_posix_context*context,const char*path,bool choose
){
	char display[16];
	char*arguments[8];
	size_t count=0;
	int length;
	pid_t child;
	if(!path||!path[0]){errno=EINVAL;return -1;}
	arguments[count++]="/bin/desktopd";
	arguments[count++]="open";
	if(context&&context->launcher.pass_display){
		length=snprintf(display,sizeof(display),"%u",context->launcher.display);
		if(length<0||(size_t)length>=sizeof(display)){errno=EOVERFLOW;return -1;}
		arguments[count++]="--display",arguments[count++]=display;
	}
	if(choose)arguments[count++]="--choose";
	arguments[count++]="--";
	arguments[count++]=(char*)path;
	arguments[count]=NULL;
	child=fork();
	if(child<0)return -1;
	if(!child){execv(arguments[0],arguments);_exit(127);}
	return 0;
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
		.move_path=file_manager_posix_move,
		.remove_path=file_manager_posix_remove,
		.open_path=file_manager_posix_open_path,
		.run_action=file_manager_posix_run_action,
	};
	return &operations;
}
