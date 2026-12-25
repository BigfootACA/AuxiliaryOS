/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"file-tree.h"
#include<errno.h>
#include<fcntl.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/statfs.h>

typedef struct tree_dirent{
	uint64_t ino;
	int64_t off;
	uint16_t reclen;
	uint8_t type;
	char name[];
}tree_dirent;

/*
 * Open the directory name in parent. seen is what the caller took it for: when something
 * else has its name by now, that is not entered. A link is followed only when asked to.
 */
int tree_enter(int parent,const char*name,int flags,bool follow,const struct stat*seen,tree_dir*dir){
	struct stat st;
	flags|=O_DIRECTORY|O_CLOEXEC;
	*dir=(tree_dir){.fd=openat(parent,name,flags|(follow?0:O_NOFOLLOW)),.flags=flags};
	if(dir->fd<0)return -1;
	if(fstat(dir->fd,&st)==0){
		dir->dev=st.st_dev;dir->ino=st.st_ino;
		if(!seen||tree_is(dir,seen))return 0;
		errno=ESTALE;
	}
	tree_leave(dir);
	return -1;
}

/*
 * Whether a new directory belongs to who made it, not to who the mount or a server names.
 * No other filesystem here that takes new directories keeps their owners.
 */
static bool tree_keeps_owner(int fd){
	struct statfs fs;
	if(fstatfs(fd,&fs)<0)return false;
	switch((uint32_t)fs.f_type){
		case 0x01021994U:case 0xef53U:case 0xf2f52010U:return true;	/* tmpfs and devtmpfs, ext2 to ext4, f2fs */
		default:return false;
	}
}

/*
 * Open the directory name right after making it in parent. There is no telling whether it
 * is the same one, but what is not empty or not the caller's own is another.
 */
int tree_enter_made(int parent,const char*name,tree_dir*dir){
	tree_names names={0};
	struct stat st;
	int result;
	if(tree_enter(parent,name,O_RDONLY,false,NULL,dir)<0)return -1;
	result=fstat(dir->fd,&st)<0?-1:tree_read(dir->fd,&names);
	if(result==0&&(names.size||(st.st_uid!=geteuid()&&tree_keeps_owner(dir->fd)))){errno=ESTALE;result=-1;}
	{
		int saved=errno;
		tree_names_free(&names);
		errno=saved;
	}
	if(result<0)tree_leave(dir);
	return result;
}

bool tree_is(const tree_dir*dir,const struct stat*st){
	return dir->dev==st->st_dev&&dir->ino==st->st_ino;
}

void tree_leave(tree_dir*dir){
	int saved=errno;
	if(dir->fd>=0)close(dir->fd);
	dir->fd=-1;
	errno=saved;
}

/* Give up the descriptor of a directory far above, which tree_return() gets back. */
void tree_spare(tree_dir*dir){
	if(!dir->pinned)tree_leave(dir);
}

/* The descriptor of parent again, by way of child, unless child was moved away. */
int tree_return(tree_dir*parent,const tree_dir*child){
	tree_dir found;
	const struct stat was={.st_dev=parent->dev,.st_ino=parent->ino};
	if(parent->fd>=0)return 0;
	if(child->fd<0){errno=ESTALE;return -1;}
	if(tree_enter(child->fd,"..",parent->flags,false,&was,&found)<0)return -1;
	parent->fd=found.fd;
	return 0;
}

static int tree_names_add(tree_names*names,const char*name){
	size_t size=strlen(name)+1U;
	if(size>names->capacity-names->size){
		size_t capacity=names->capacity?:1024U;
		char*data;
		/* An operand is recorded with its trailing slashes, however many. */
		if(size>SIZE_MAX/2U-names->size){errno=EOVERFLOW;return -1;}
		while(capacity<names->size+size)capacity*=2U;
		if(!(data=realloc(names->data,capacity)))return -1;
		names->data=data;names->capacity=capacity;
	}
	memcpy(names->data+names->size,name,size);
	names->size+=size;
	return 0;
}

/* All the names in a directory, read before any of them is acted on. */
int tree_read(int fd,tree_names*names){
	char buffer[2048];
	ssize_t length;
	names->size=names->at=0;
	if(lseek(fd,0,SEEK_SET)<0)return -1;
	while((length=getdents64(fd,buffer,sizeof(buffer)))>0)for(ssize_t offset=0;offset<length;){
		tree_dirent*entry=(void*)(buffer+offset);
		offset+=entry->reclen;
		if(!strcmp(entry->name,".")||!strcmp(entry->name,".."))continue;
		if(tree_names_add(names,entry->name)<0)return -1;
	}
	return length<0?-1:0;
}

const char*tree_next(tree_names*names){
	const char*name=names->data+names->at;
	if(names->at>=names->size)return NULL;
	names->at+=strlen(name)+1U;
	return name;
}

void tree_names_free(tree_names*names){
	free(names->data);
	*names=(tree_names){0};
}

/* Append name to a path kept for messages, or start one. */
int tree_path_add(tree_path*path,const char*name){
	size_t length=strlen(name);
	bool slash=path->length&&strcmp(path->text,"/");
	if(path->length+length+2U>path->capacity){
		size_t capacity=(path->length+length+2U)*2U;
		char*text=realloc(path->text,capacity);
		if(!text)return -1;
		path->text=text;path->capacity=capacity;
	}
	if(slash)path->text[path->length++]='/';
	memcpy(path->text+path->length,name,length+1U);
	path->length+=length;
	return 0;
}

void tree_path_cut(tree_path*path,size_t length){
	path->length=length;
	path->text[length]=0;
}

/*
 * The directory an operand is in, held for as long as the operand is worked on, and its
 * name there. Trailing slashes stay with the name, which then has to be a directory.
 */
int tree_place_open(const char*path,tree_place*place){
	const char*end=path+strlen(path),*name;
	char*parent;
	while(end>path&&end[-1]=='/')end--;
	name=end;
	while(name>path&&name[-1]!='/')name--;
	*place=(tree_place){.dir=AT_FDCWD,.name=path,.path=path};
	if(name==path||name==end)return 0;
	if(!(parent=strndup(path,(size_t)(name-path))))return -1;
	place->dir=open(parent,O_PATH|O_DIRECTORY|O_CLOEXEC);
	place->name=name;
	{
		int saved=errno;
		free(parent);
		errno=saved;
	}
	return place->dir<0?-1:0;
}

void tree_place_close(tree_place*place){
	int saved=errno;
	if(place->dir>=0)close(place->dir);
	place->dir=-1;
	errno=saved;
}

static int tree_record_push(tree_record*record,const tree_item*item){
	if(record->count==record->capacity){
		size_t capacity=record->capacity?record->capacity*2U:64U;
		tree_item*items=realloc(record->items,capacity*sizeof(*items));
		if(!items)return -1;
		record->items=items;record->capacity=capacity;
	}
	record->items[record->count++]=*item;
	return 0;
}

/*
 * name was copied as st, which was read before its data. What follows a directory is in
 * it, up to tree_record_end().
 */
int tree_record_add(tree_record*record,const char*name,const struct stat*st){
	tree_item item={
		.name=record->names.size,.mode=st->st_mode,.dev=st->st_dev,.ino=st->st_ino,
		.size=st->st_size,.modified=st->st_mtim,
	};
	return tree_names_add(&record->names,name)<0?-1:tree_record_push(record,&item);
}

int tree_record_end(tree_record*record){
	return tree_record_push(record,&(tree_item){0});
}

void tree_record_free(tree_record*record){
	free(record->items);
	tree_names_free(&record->names);
	*record=(tree_record){0};
}

/* A directory of a record whose entries are being removed. */
typedef struct tree_level{
	tree_dir dir;
	const tree_item*item;
	const char*name;
	size_t length;	/* of its path */
	bool kept;	/* something in it was */
}tree_level;

typedef struct tree_removal{
	const tree_record*record;
	tree_place top;
	tree_path path;
	tree_level*levels;
	size_t count,capacity;
}tree_removal;

/* Remove an entry that is still what was copied. */
static int tree_item_remove(int parent,const char*name,const tree_item*item){
	struct stat st;
	if(fstatat(parent,name,&st,AT_SYMLINK_NOFOLLOW)<0)return -1;
	if(st.st_dev!=item->dev||st.st_ino!=item->ino||(st.st_mode&S_IFMT)!=(item->mode&S_IFMT)||
	   (S_ISREG(st.st_mode)&&(st.st_size!=item->size||st.st_mtim.tv_sec!=item->modified.tv_sec||
	    st.st_mtim.tv_nsec!=item->modified.tv_nsec))){errno=ESTALE;return -1;}
	return unlinkat(parent,name,S_ISDIR(item->mode)?AT_REMOVEDIR:0);
}

/* Both of these fail with errno 0 when what is kept was reported already. */
static int tree_removal_entry(tree_removal*walk,const tree_item*item){
	const tree_level*level=walk->count?&walk->levels[walk->count-1U]:NULL;
	const struct stat was={.st_dev=item->dev,.st_ino=item->ino};
	tree_level next={.item=item,.name=walk->top.name};
	int parent=walk->top.dir;
	if(level){
		/* The directory below was moved away, and what is left here cannot be reached. */
		if((parent=level->dir.fd)<0){errno=0;return -1;}
		next.name=walk->record->names.data+item->name;
		tree_path_cut(&walk->path,level->length);
		if(tree_path_add(&walk->path,next.name)<0)return -1;
	}
	if(!S_ISDIR(item->mode))return tree_item_remove(parent,next.name,item);
	next.length=walk->path.length;
	if(walk->count==walk->capacity){
		size_t capacity=walk->capacity?walk->capacity*2U:16U;
		tree_level*levels=realloc(walk->levels,capacity*sizeof(*levels));
		if(!levels)return -1;
		walk->levels=levels;walk->capacity=capacity;
	}
	if(tree_enter(parent,next.name,O_RDONLY,false,&was,&next.dir)<0)return -1;
	walk->levels[walk->count++]=next;
	if(walk->count>TREE_OPEN_LEVELS)tree_spare(&walk->levels[walk->count-1U-TREE_OPEN_LEVELS].dir);
	return 0;
}

static int tree_removal_finish(tree_removal*walk){
	tree_level*level=&walk->levels[walk->count-1U],*above=walk->count>1U?level-1:NULL;
	int result=-1;
	tree_path_cut(&walk->path,level->length);
	if(!above||tree_return(&above->dir,&level->dir)==0){
		if(level->kept)errno=0;
		else result=tree_item_remove(above?above->dir.fd:walk->top.dir,level->name,level->item);
	}
	tree_leave(&level->dir);
	walk->count--;
	return result;
}

/*
 * Remove what the record has of the entry top, which it was made from. The rest stays, and
 * so do the directories it is in. Whatever fails goes to report, when given, and the first
 * error is returned.
 */
int tree_record_remove(const tree_record*record,const tree_place*top,void(*report)(const char*path)){
	tree_removal walk={.record=record,.top=*top};
	size_t skip=0;
	int error=0;
	if(tree_path_add(&walk.path,top->path)<0)error=errno;
	else for(size_t i=0;i<record->count||walk.count;i++){
		/* A walk that was given up has not ended the directories it was in. */
		const tree_item*item=i<record->count?&record->items[i]:&(const tree_item){0};
		if(skip){
			if(!item->mode)skip--;
			else if(S_ISDIR(item->mode))skip++;
			continue;
		}
		if((item->mode?tree_removal_entry(&walk,item):tree_removal_finish(&walk))==0)continue;
		if(S_ISDIR(item->mode))skip=1;
		if(walk.count)walk.levels[walk.count-1U].kept=true;
		if(!errno)continue;
		if(!error)error=errno;
		if(report)report(walk.path.text);
	}
	free(walk.path.text);
	free(walk.levels);
	if(error)errno=error;
	return error?-1:0;
}
