/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"posix-tree.h"
#include"../file-tree.h"
#include<gui/file-manager.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/stat.h>
#include<sys/syscall.h>

#define FILE_MANAGER_TREE_INITIAL_CAPACITY 16U
#define FILE_MANAGER_COPY_BUFFER 65536U

typedef struct file_manager_tree_frame file_manager_tree_frame;
typedef struct file_manager_tree_walk file_manager_tree_walk;

/* A directory being copied or, without a destination, removed. */
struct file_manager_tree_frame{
	tree_dir source;
	tree_dir destination;
	tree_names names;
	const char*name;
};

struct file_manager_tree_walk{
	file_manager_tree_frame*frames;
	size_t count;
	size_t capacity;
	/* What was copied, for a move. */
	tree_record*record;
	/* What was made at the destination, to be removed again if the copy fails. */
	tree_record undo;
	/* The directory made for the copy, once there is one. */
	struct stat made;
	bool created;
	file_manager_posix_copy_cancel_fn cancelled;
	void*opaque;
};

static int file_manager_copy_continues(const file_manager_tree_walk*walk){
	if(!walk->cancelled||!walk->cancelled(walk->opaque))return 0;
	errno=ECANCELED;
	return -1;
}

static int file_manager_tree_push(
	file_manager_tree_walk*walk,const file_manager_tree_frame*frame
){
	if(walk->count==walk->capacity){
		size_t capacity=walk->capacity?walk->capacity*2U:FILE_MANAGER_TREE_INITIAL_CAPACITY;
		file_manager_tree_frame*frames=realloc(walk->frames,capacity*sizeof(*frames));
		if(!frames)return -1;
		walk->frames=frames,walk->capacity=capacity;
	}
	walk->frames[walk->count++]=*frame;
	if(walk->count>TREE_OPEN_LEVELS){
		file_manager_tree_frame*far=&walk->frames[walk->count-1U-TREE_OPEN_LEVELS];
		tree_spare(&far->source);
		tree_spare(&far->destination);
	}
	return 0;
}

static void file_manager_tree_frame_release(file_manager_tree_frame*frame){
	int saved=errno;
	tree_leave(&frame->source);
	tree_leave(&frame->destination);
	tree_names_free(&frame->names);
	errno=saved;
}

static void file_manager_tree_walk_release(file_manager_tree_walk*walk){
	int saved=errno;
	while(walk->count)file_manager_tree_frame_release(&walk->frames[--walk->count]);
	free(walk->frames);
	errno=saved;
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

/* Removes the new entry unless something else has its name by now. */
static void file_manager_copy_discard(const tree_place*place,const struct stat*made){
	struct stat found;
	if(fstatat(place->dir,place->name,&found,AT_SYMLINK_NOFOLLOW)==0&&
		made->st_dev==found.st_dev&&made->st_ino==found.st_ino)
		(void)unlinkat(place->dir,place->name,S_ISDIR(found.st_mode)?AT_REMOVEDIR:0);
}

/* Without a record of it a new entry could not be told from what others put there. */
static int file_manager_copy_made(
	file_manager_tree_walk*walk,const tree_place*place,const struct stat*made
){
	int saved;
	if(tree_record_add(&walk->undo,place->name,made)==0)return 0;
	saved=errno;
	file_manager_copy_discard(place,made);
	errno=saved;
	return -1;
}

/* status is what the source was taken for, and becomes what was read; made is the new file. */
static int file_manager_copy_regular(
	const file_manager_tree_walk*walk,const tree_place*source,const tree_place*destination,
	struct stat*status,struct stat*made
){
	uint8_t*buffer=NULL;
	struct stat opened;
	int input=-1,output=-1,result=-1,saved=0;
	if((input=openat(source->dir,source->name,O_RDONLY|O_NOFOLLOW|O_CLOEXEC))<0)goto out;
	if(fstat(input,&opened)<0)goto out;
	if(!S_ISREG(opened.st_mode)||opened.st_dev!=status->st_dev||opened.st_ino!=status->st_ino){
		errno=ESTALE;
		goto out;
	}
	*status=opened;
	if((output=openat(
		destination->dir,destination->name,
		O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,opened.st_mode&0777
	))<0)goto out;
	if(fstat(output,made)<0||!(buffer=malloc(FILE_MANAGER_COPY_BUFFER)))goto out;
	for(;;){
		if(file_manager_copy_continues(walk)<0)goto out;
		ssize_t length=read(input,buffer,FILE_MANAGER_COPY_BUFFER);
		if(length<0){if(errno==EINTR)continue;goto out;}
		if(!length)break;
		if(file_manager_write_all(output,buffer,(size_t)length)<0)goto out;
	}
	if(fsync(output)<0||fstat(output,made)<0||file_manager_copy_continues(walk)<0)goto out;
	result=0;
out:
	saved=errno;
	free(buffer);
	if(output>=0&&close(output)<0&&result==0)result=-1,saved=errno;
	if(input>=0)(void)close(input);
	if(result<0&&made->st_ino)file_manager_copy_discard(destination,made);
	errno=saved;
	return result;
}

static int file_manager_copy_symlink(
	const tree_place*source,const tree_place*destination,struct stat*made
){
	char*target;
	ssize_t length;
	int result;
	if(!(target=malloc(GUI_FILE_MANAGER_PATH_MAX)))return -1;
	length=readlinkat(source->dir,source->name,target,GUI_FILE_MANAGER_PATH_MAX-1U);
	if(length<0){free(target);return -1;}
	target[length]='\0';
	result=symlinkat(target,destination->dir,destination->name);
	free(target);
	if(result<0||fstatat(destination->dir,destination->name,made,AT_SYMLINK_NOFOLLOW)<0)return -1;
	if(!S_ISLNK(made->st_mode)){errno=ESTALE;return -1;}
	return 0;
}

static int file_manager_copy_enter(
	file_manager_tree_walk*walk,const tree_place*source,const tree_place*destination,
	const struct stat*status
){
	file_manager_tree_frame frame={.source={.fd=-1},.destination={.fd=-1}};
	struct stat made;
	/* A link on the way to the destination can lead back into the source. */
	if(walk->created&&status->st_dev==walk->made.st_dev&&status->st_ino==walk->made.st_ino){
		errno=EINVAL;
		return -1;
	}
	if(tree_enter(source->dir,source->name,O_RDONLY,false,status,&frame.source)<0)return -1;
	if(tree_read(frame.source.fd,&frame.names)<0)goto fail;
	if(mkdirat(destination->dir,destination->name,status->st_mode&0777)<0)goto fail;
	if(tree_enter_made(destination->dir,destination->name,&frame.destination)<0){
		int saved=errno;
		if(saved!=ESTALE)(void)unlinkat(destination->dir,destination->name,AT_REMOVEDIR);
		errno=saved;
		goto fail;
	}
	made=(struct stat){.st_mode=S_IFDIR,.st_dev=frame.destination.dev,.st_ino=frame.destination.ino};
	if(file_manager_copy_made(walk,destination,&made)<0)goto fail;
	if(!walk->created)walk->made=made,walk->created=true;
	if(walk->record&&tree_record_add(walk->record,source->name,status)<0)goto fail;
	if(file_manager_tree_push(walk,&frame)<0)goto fail;
	return 0;
fail:
	file_manager_tree_frame_release(&frame);
	return -1;
}

static int file_manager_copy_entry(
	file_manager_tree_walk*walk,const tree_place*source,const tree_place*destination
){
	struct stat status,made={0};
	int result;
	if(file_manager_copy_continues(walk)<0)return -1;
	/* An entry can go between reading its name and looking at it. */
	if(fstatat(source->dir,source->name,&status,AT_SYMLINK_NOFOLLOW)<0)
		return errno==ENOENT&&walk->count?0:-1;
	if(S_ISDIR(status.st_mode))return file_manager_copy_enter(walk,source,destination,&status);
	if(S_ISREG(status.st_mode))result=file_manager_copy_regular(walk,source,destination,&status,&made);
	else if(S_ISLNK(status.st_mode))result=file_manager_copy_symlink(source,destination,&made);
	else{errno=EOPNOTSUPP;return -1;}
	if(result==0)result=file_manager_copy_made(walk,destination,&made);
	if(result==0&&walk->record)result=tree_record_add(walk->record,source->name,&status);
	return result;
}

static int file_manager_copy_finish(file_manager_tree_walk*walk){
	file_manager_tree_frame*frame=&walk->frames[walk->count-1U];
	if(walk->count>1U&&(tree_return(&frame[-1].source,&frame->source)<0||
		tree_return(&frame[-1].destination,&frame->destination)<0))return -1;
	if(tree_record_end(&walk->undo)<0||(walk->record&&tree_record_end(walk->record)<0))return -1;
	file_manager_tree_frame_release(frame);
	walk->count--;
	return 0;
}

static int file_manager_remove_entry(file_manager_tree_walk*walk,int directory,const char*name){
	file_manager_tree_frame frame={
		.source={.fd=-1},.destination={.fd=-1},.name=name,
	};
	struct stat status;
	if(fstatat(directory,name,&status,AT_SYMLINK_NOFOLLOW)<0)
		return errno==ENOENT&&walk->count?0:-1;
	if(!S_ISDIR(status.st_mode))return unlinkat(directory,name,0);
	if(tree_enter(directory,name,O_RDONLY,false,&status,&frame.source)<0)return -1;
	if(tree_read(frame.source.fd,&frame.names)==0&&file_manager_tree_push(walk,&frame)==0)return 0;
	file_manager_tree_frame_release(&frame);
	return -1;
}

static int file_manager_remove_finish(file_manager_tree_walk*walk,int top){
	file_manager_tree_frame*frame=&walk->frames[walk->count-1U];
	struct stat status;
	int parent=top;
	if(walk->count>1U){
		if(tree_return(&frame[-1].source,&frame->source)<0)return -1;
		parent=frame[-1].source.fd;
	}
	if(fstatat(parent,frame->name,&status,AT_SYMLINK_NOFOLLOW)<0)return -1;
	if(!tree_is(&frame->source,&status)){errno=ESTALE;return -1;}
	if(unlinkat(parent,frame->name,AT_REMOVEDIR)<0)return -1;
	file_manager_tree_frame_release(frame);
	walk->count--;
	return 0;
}

static int file_manager_remove_at(const tree_place*place){
	file_manager_tree_walk walk={0};
	int result=file_manager_remove_entry(&walk,place->dir,place->name);
	while(result==0&&walk.count){
		file_manager_tree_frame*frame=&walk.frames[walk.count-1U];
		const char*name=tree_next(&frame->names);
		result=name?file_manager_remove_entry(&walk,frame->source.fd,name):
			file_manager_remove_finish(&walk,place->dir);
	}
	file_manager_tree_walk_release(&walk);
	return result;
}

/*
 * Copies all of source or, on failure or when cancelled, takes back what it made. Whatever
 * others put there meanwhile stays, with the directories it is in.
 */
static int file_manager_copy_at(
	const tree_place*source,const tree_place*destination,tree_record*record,
	file_manager_posix_copy_cancel_fn cancelled,void*opaque
){
	file_manager_tree_walk walk={.record=record,.cancelled=cancelled,.opaque=opaque};
	int result=file_manager_copy_entry(&walk,source,destination),saved;
	while(result==0&&walk.count){
		file_manager_tree_frame*frame=&walk.frames[walk.count-1U];
		const char*name=tree_next(&frame->names);
		if(name)result=file_manager_copy_entry(
			&walk,&(tree_place){.dir=frame->source.fd,.name=name},
			&(tree_place){.dir=frame->destination.fd,.name=name}
		);
		else result=file_manager_copy_finish(&walk);
	}
	if(result==0&&walk.created)result=file_manager_copy_continues(&walk);
	saved=errno;
	file_manager_tree_walk_release(&walk);
	if(result<0)(void)tree_record_remove(&walk.undo,destination,NULL);
	tree_record_free(&walk.undo);
	errno=saved;
	return result;
}

/* Writes out the filesystem of the directory that holds place. */
static int file_manager_sync_at(const tree_place*place){
	int fd=openat(place->dir,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC),result,saved;
	if(fd<0)return -1;
	result=syscall(SYS_syncfs,fd)<0?-1:0;
	saved=errno;
	(void)close(fd);
	errno=saved;
	return result;
}

static int file_manager_tree_transfer(
	const char*source,const char*destination,bool move,bool sync,
	file_manager_posix_copy_cancel_fn cancelled,void*opaque
){
	tree_place from={.dir=-1},to={.dir=-1};
	tree_record record={0};
	int result=-1,saved;
	if(!source||!destination){errno=EINVAL;return -1;}
	if(tree_place_open(source,&from)==0&&tree_place_open(destination,&to)==0)
		result=file_manager_copy_at(&from,&to,move?&record:NULL,cancelled,opaque);
	/* The copy is whole by now, and stays when the source cannot be removed. */
	if(result==0&&sync)result=file_manager_sync_at(&to);
	if(result==0&&move)result=tree_record_remove(&record,&from,NULL);
	saved=errno;
	tree_place_close(&from);
	tree_place_close(&to);
	tree_record_free(&record);
	errno=saved;
	return result;
}

int file_manager_posix_tree_copy(const char*source,const char*destination){
	return file_manager_tree_transfer(source,destination,false,false,NULL,NULL);
}

int file_manager_posix_tree_copy_cancelable(
	const char*source,const char*destination,
	file_manager_posix_copy_cancel_fn cancelled,void*opaque
){
	return file_manager_tree_transfer(source,destination,false,false,cancelled,opaque);
}

int file_manager_posix_tree_move(const char*source,const char*destination){
	return file_manager_tree_transfer(source,destination,true,false,NULL,NULL);
}

int file_manager_posix_tree_move_cancelable(
	const char*source,const char*destination,
	file_manager_posix_copy_cancel_fn cancelled,void*opaque
){
	return file_manager_tree_transfer(source,destination,true,true,cancelled,opaque);
}

int file_manager_posix_tree_remove(const char*path){
	tree_place place;
	int result;
	if(!path){errno=EINVAL;return -1;}
	if(tree_place_open(path,&place)<0)return -1;
	result=file_manager_remove_at(&place);
	tree_place_close(&place);
	return result;
}
