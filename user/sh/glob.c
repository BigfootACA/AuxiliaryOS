/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

/* Pathname expansion of fnmatch patterns. */
#include"sh.h"
#include<fnmatch.h>

struct glob_dirent{
	uint64_t ino;
	int64_t off;
	uint16_t reclen;
	uint8_t type;
	char name[];
};

typedef struct path_list{
	char**items;
	size_t count;
	size_t capacity;
}path_list;

static void list_free(path_list*list){
	while(list->count)free(list->items[--list->count]);
	free(list->items);
	list->items=NULL;
	list->capacity=0;
}

static int list_add(path_list*list,char*path){
	char**items=sh_grow_array(
		list->items,&list->capacity,list->count+2,sizeof(*items)
	);
	if(!items)return -1;
	list->items=items;
	items[list->count++]=path;
	items[list->count]=NULL;
	return 0;
}

static char*join_path(const char*base,const char*name,size_t length){
	size_t base_length=strlen(base);
	bool slash=base_length&&base[base_length-1]!='/';
	char*path=malloc(base_length+slash+length+1);
	if(!path)return NULL;
	memcpy(path,base,base_length);
	if(slash)path[base_length]='/';
	memcpy(path+base_length+slash,name,length);
	path[base_length+slash+length]=0;
	return path;
}

// the name of the directory record at data+*offset; false if malformed
bool sh_dirent_name(const char*data,ssize_t got,ssize_t*offset,
	const char**name,size_t*length){
	const struct glob_dirent*entry=(const void*)(data+*offset);
	size_t record,limit;
	if(got-*offset<(ssize_t)offsetof(struct glob_dirent,name)+1)return false;
	record=entry->reclen;
	if(record<offsetof(struct glob_dirent,name)+1||record>(size_t)(got-*offset))
		return false;
	limit=record-offsetof(struct glob_dirent,name);
	*name=entry->name;
	*length=strnlen(entry->name,limit);
	*offset+=(ssize_t)record;
	return *length<limit;
}

static bool has_magic(const char*component,size_t length){
	size_t i;
	for(i=0;i<length;i++){
		if(component[i]=='\\'){
			i++;
			continue;
		}
		if(strchr("*?[",component[i]))return true;
	}
	return false;
}

// the literal text of a component without magic characters
static char*unescape(const char*component,size_t length){
	char*text=malloc(length+1);
	size_t i,at=0;
	if(!text)return NULL;
	for(i=0;i<length;i++){
		if(component[i]=='\\'&&i+1<length)i++;
		text[at++]=component[i];
	}
	text[at]=0;
	return text;
}

static bool is_directory(const char*path){
	struct stat st;
	return stat(path,&st)==0&&S_ISDIR(st.st_mode);
}

static int match_directory(
	const char*base,const char*pattern,size_t length,bool last,
	bool want_directory,path_list*out
){
	char data[2048],*component=strndup(pattern,length);
	const char*directory=base[0]?base:".";
	int fd,status=0;
	ssize_t got;
	if(!component)return -1;
	if((fd=open(directory,O_RDONLY|O_DIRECTORY))<0){
		free(component);
		return 0;
	}
	// a leading dot must be matched explicitly
	bool seen_dot=false,seen_dotdot=false;
	int flags=component[0]=='\\'&&component[1]=='.'?0:FNM_PERIOD;
	while(status==0&&(got=getdents64(fd,data,sizeof(data)))>0){
		ssize_t offset;
		for(offset=0;offset<got;){
			const char*name;
			size_t name_length;
			char*path;
			if(offset>=got)break;
			{
				ssize_t before=offset;
				bool valid=sh_dirent_name(data,got,&offset,&name,&name_length);
				if(offset==before)break;
				if(!valid)continue;
			}
			if(!strcmp(name,"."))seen_dot=true;
			if(!strcmp(name,".."))seen_dotdot=true;
			if(fnmatch(component,name,flags))continue;
			if(!(path=join_path(base,name,name_length))){
				status=-1;
				break;
			}
			if((!last||want_directory)&&!is_directory(path)){
				free(path);
				continue;
			}
			if(list_add(out,path)<0){
				free(path);
				status=-1;
				break;
			}
		}
	}
	close(fd);
	// not every filesystem lists the dot entries; an explicit dot matches them
	for(int dots=0;status==0&&dots<2;dots++){
		const char*name=dots?"..":".";
		char*path;
		if(dots?seen_dotdot:seen_dot)continue;
		if(fnmatch(component,name,flags))continue;
		if(!(path=join_path(base,name,strlen(name)))){
			status=-1;
		}else if(list_add(out,path)<0){
			free(path);
			status=-1;
		}
	}
	free(component);
	return status;
}

static int path_compare(const void*a,const void*b){
	return strcmp(*(char*const*)a,*(char*const*)b);
}

int sh_glob(const char*pattern,char***matches,size_t*count){
	path_list current={0},next={0};
	const char*cursor=pattern;
	bool want_directory;
	size_t length=strlen(pattern),i;
	char*root;
	*matches=NULL;
	*count=0;
	want_directory=length&&pattern[length-1]=='/';
	if(!(root=strdup("")))return -1;
	if(*cursor=='/'){
		free(root);
		if(!(root=strdup("/")))return -1;
		while(*cursor=='/')cursor++;
	}
	if(list_add(&current,root)<0){
		free(root);
		return -1;
	}
	while(*cursor){
		const char*end=strchr(cursor,'/');
		size_t part=end?(size_t)(end-cursor):strlen(cursor);
		const char*after=cursor+part;
		bool last;
		while(*after=='/')after++;
		last=!*after;
		for(i=0;i<current.count;i++){
			if(has_magic(cursor,part)){
				if(match_directory(
					current.items[i],cursor,part,last,want_directory,&next
				)<0)goto fail;
				continue;
			}else{
				char*name=unescape(cursor,part);
				char*path;
				struct stat st;
				if(!name)goto fail;
				path=join_path(current.items[i],name,strlen(name));
				free(name);
				if(!path)goto fail;
				if(lstat(path,&st)<0||
				   ((!last||want_directory)&&!is_directory(path))){
					free(path);
					continue;
				}
				if(list_add(&next,path)<0){
					free(path);
					goto fail;
				}
			}
		}
		list_free(&current);
		current=next;
		next=(path_list){0};
		cursor=after;
		if(!current.count)break;
	}
	if(want_directory)for(i=0;i<current.count;i++){
		char*path=join_path(current.items[i],"",0);
		size_t at=strlen(current.items[i]);
		if(at&&current.items[i][at-1]=='/')continue;
		if(!path)goto fail;
		path[at]='/';
		path[at+1]=0;
		free(current.items[i]);
		current.items[i]=path;
	}
	if(current.count>1)
		qsort(current.items,current.count,sizeof(char*),path_compare);
	*matches=current.items;
	*count=current.count;
	return 0;
	fail:
	list_free(&current);
	list_free(&next);
	return -1;
}
