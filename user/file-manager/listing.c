/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"listing.h"
#include"surface.h"
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>

#define LISTING_BATCH 64U

void file_manager_listing_init(file_manager_listing*listing){
	*listing=(file_manager_listing){.anchor=SIZE_MAX,.cursor=SIZE_MAX};
}

void file_manager_listing_release(file_manager_listing*listing){
	if(!listing)return;
	for(size_t index=0;index<listing->directory_count;index++)free(listing->directories[index]);
	free(listing->directories);
	free(listing->items);
	file_manager_listing_init(listing);
}

static int listing_grow(void**array,size_t*capacity,size_t count,size_t size){
	size_t next;
	void*grown;
	if(count<*capacity)return 0;
	next=*capacity?*capacity*2U:LISTING_BATCH;
	if(next<*capacity||next>SIZE_MAX/size){errno=EOVERFLOW;return -1;}
	if(!(grown=realloc(*array,next*size)))return -1;
	*array=grown,*capacity=next;
	return 0;
}

static int listing_add_directory(file_manager_listing*listing,const char*path){
	char*copy;
	if(listing_grow(
		(void**)&listing->directories,&listing->directory_capacity,
		listing->directory_count,sizeof(*listing->directories)
	)<0)return -1;
	if(!(copy=strdup(path)))return -1;
	listing->directories[listing->directory_count++]=copy;
	return 0;
}

static unsigned char listing_fold(unsigned char value){
	return value>='A'&&value<='Z'?(unsigned char)(value-'A'+'a'):value;
}

static bool listing_matches(const char*name,const char*query){
	if(!query||!query[0])return true;
	for(;*name;name++){
		size_t at=0;
		while(query[at]&&listing_fold((unsigned char)name[at])==listing_fold((unsigned char)query[at]))at++;
		if(!query[at])return true;
	}
	return false;
}

/* One directory of the listing; with a query its subdirectories are queued. */
static int listing_read(
	file_manager_listing*listing,const gui_file_manager_backend_ops*backend,
	size_t directory,const char*query,bool hidden,size_t limit,
	file_manager_listing_cancel_fn cancelled,void*opaque
){
	const char*path=listing->directories[directory];
	char*child=NULL;
	void*handle=NULL;
	bool done=false;
	int error=0;
	if(query&&!(child=malloc(GUI_FILE_MANAGER_PATH_MAX)))return -1;
	if(backend->directory_open(NULL,path,&handle)<0){
		int saved=errno;
		free(child);
		errno=saved;
		return -1;
	}
	while(!error&&!done&&!listing->truncated){
		gui_file_manager_entry entries[LISTING_BATCH];
		size_t count=0;
		if(cancelled&&cancelled(opaque)){error=ECANCELED;break;}
		if(backend->directory_read(NULL,handle,entries,LISTING_BATCH,&count,&done)<0){error=errno;break;}
		if(count>LISTING_BATCH||(!count&&!done)){error=EPROTO;break;}
		for(size_t index=0;index<count;index++){
			const gui_file_manager_entry*entry=&entries[index];
			file_manager_item*item;
			if(!strcmp(entry->name,".")||!strcmp(entry->name,"..")||
			   (!hidden&&entry->name[0]=='.'))continue;
			/* A path that does not fit cannot be listed below. */
			if(query&&entry->type==GUI_FILE_MANAGER_ENTRY_DIRECTORY&&
			   !gui_file_manager_path_join(path,entry->name,child,GUI_FILE_MANAGER_PATH_MAX)&&
			   listing_add_directory(listing,child)<0){error=errno;break;}
			if(!listing_matches(entry->name,query))continue;
			if(listing->count>=limit){listing->truncated=true;break;}
			if(listing_grow(
				(void**)&listing->items,&listing->capacity,listing->count,sizeof(*listing->items)
			)<0){error=errno;break;}
			item=&listing->items[listing->count];
			item->entry=*entry;
			item->entry.selected=false;
			item->entry.order=listing->count;
			item->directory=path;
			listing->count++;
		}
	}
	if(backend->directory_close(NULL,handle)<0&&!error)error=errno;
	free(child);
	if(error){errno=error;return -1;}
	return 0;
}

int file_manager_listing_load(
	file_manager_listing*listing,const gui_file_manager_backend_ops*backend,
	const char*path,bool hidden,size_t limit
){
	if(!listing||!backend||!path){errno=EINVAL;return -1;}
	file_manager_listing_release(listing);
	if(listing_add_directory(listing,path)<0||
	   listing_read(listing,backend,0,NULL,hidden,limit,NULL,NULL)<0){
		int saved=errno;
		file_manager_listing_release(listing);
		errno=saved;
		return -1;
	}
	return 0;
}

int file_manager_listing_search(
	file_manager_listing*listing,const gui_file_manager_backend_ops*backend,
	const char*root,const char*query,bool hidden,size_t limit,
	file_manager_listing_cancel_fn cancelled,void*opaque
){
	int error=0;
	if(!listing||!backend||!root||!query){errno=EINVAL;return -1;}
	file_manager_listing_release(listing);
	if(listing_add_directory(listing,root)<0)error=errno;
	/* The directories are the queue: no recursion, whatever the depth. */
	for(size_t index=0;!error&&index<listing->directory_count&&!listing->truncated;index++){
		if(!listing_read(listing,backend,index,query,hidden,limit,cancelled,opaque))continue;
		if(!index||errno==ECANCELED||errno==ENOMEM||errno==EOVERFLOW)error=errno;
		else listing->unreadable++;
	}
	if(error){
		file_manager_listing_release(listing);
		errno=error;
		return -1;
	}
	return 0;
}

/* qsort carries no argument; only the UI thread sorts. */
static gui_file_manager_sort_field listing_field;
static gui_file_manager_sort_direction listing_direction;

static int listing_compare(const void*left,const void*right){
	return gui_file_manager_entry_compare(
		&((const file_manager_item*)left)->entry,&((const file_manager_item*)right)->entry,
		listing_field,listing_direction
	);
}

int file_manager_listing_sort(
	file_manager_listing*listing,gui_file_manager_sort_field field,
	gui_file_manager_sort_direction direction
){
	uint64_t anchor=UINT64_MAX,cursor=UINT64_MAX;
	if(!listing||field>GUI_FILE_MANAGER_SORT_MODIFIED||
	   direction>GUI_FILE_MANAGER_SORT_DESCENDING){errno=EINVAL;return -1;}
	if(listing->anchor<listing->count)anchor=listing->items[listing->anchor].entry.order;
	if(listing->cursor<listing->count)cursor=listing->items[listing->cursor].entry.order;
	listing_field=field,listing_direction=direction;
	if(listing->count)qsort(listing->items,listing->count,sizeof(*listing->items),listing_compare);
	listing->anchor=listing->cursor=SIZE_MAX;
	for(size_t index=0;index<listing->count;index++){
		if(listing->items[index].entry.order==anchor)listing->anchor=index;
		if(listing->items[index].entry.order==cursor)listing->cursor=index;
	}
	return 0;
}

int file_manager_listing_path(
	const file_manager_listing*listing,size_t index,char*path,size_t size
){
	if(!listing||index>=listing->count){errno=ERANGE;return -1;}
	return gui_file_manager_path_join(
		listing->items[index].directory,listing->items[index].entry.name,path,size
	);
}

ssize_t file_manager_listing_find(const file_manager_listing*listing,const char*path){
	const char*slash=path?strrchr(path,'/'):NULL;
	size_t length;
	if(!listing||!slash)return -1;
	/* The root keeps its slash. */
	length=slash==path?1U:(size_t)(slash-path);
	for(size_t index=0;index<listing->count;index++){
		const file_manager_item*item=&listing->items[index];
		if(!strcmp(item->entry.name,slash+1)&&strlen(item->directory)==length&&
		   !memcmp(item->directory,path,length))return (ssize_t)index;
	}
	return -1;
}

static int listing_name_compare(const void*left,const void*right){
	const file_manager_item*first=*(const file_manager_item*const*)left;
	const file_manager_item*second=*(const file_manager_item*const*)right;
	int result=strcmp(first->entry.name,second->entry.name);
	return result?result:strcmp(first->directory,second->directory);
}

int file_manager_listing_carry(file_manager_listing*listing,const file_manager_listing*old){
	const file_manager_item**names;
	if(!listing||!old){errno=EINVAL;return -1;}
	if(!old->selected_count&&old->cursor>=old->count)return 0;
	if(!listing->count)return 0;
	if(!(names=malloc(listing->count*sizeof(*names))))return -1;
	for(size_t index=0;index<listing->count;index++)names[index]=&listing->items[index];
	qsort(names,listing->count,sizeof(*names),listing_name_compare);
	for(size_t index=0;index<old->count;index++){
		const file_manager_item*key=&old->items[index];
		size_t low=0,high=listing->count,at=SIZE_MAX;
		if(!key->entry.selected&&index!=old->cursor&&index!=old->anchor)continue;
		while(low<high){
			size_t middle=low+(high-low)/2U;
			int order=listing_name_compare(&names[middle],&key);
			if(!order){at=(size_t)(names[middle]-listing->items);break;}
			if(order<0)low=middle+1U;
			else high=middle;
		}
		if(at==SIZE_MAX)continue;
		if(key->entry.selected&&!listing->items[at].entry.selected){
			listing->items[at].entry.selected=true;
			listing->selected_count++;
		}
		if(index==old->cursor)listing->cursor=at;
		if(index==old->anchor)listing->anchor=at;
	}
	free(names);
	return 0;
}

/* The shared selection rules work on a plain array. */
static bool*listing_flags(const file_manager_listing*listing){
	bool*flags=malloc(listing->count?listing->count*sizeof(*flags):1U);
	if(!flags)return NULL;
	for(size_t index=0;index<listing->count;index++)flags[index]=listing->items[index].entry.selected;
	return flags;
}

static void listing_take_flags(file_manager_listing*listing,bool*flags){
	for(size_t index=0;index<listing->count;index++)listing->items[index].entry.selected=flags[index];
	free(flags);
}

int file_manager_listing_select(
	file_manager_listing*listing,size_t index,gui_file_manager_selection_mode mode
){
	bool*flags;
	int result;
	if(!listing){errno=EINVAL;return -1;}
	if(!(flags=listing_flags(listing)))return -1;
	result=gui_file_manager_surface_select(
		flags,listing->count,&listing->selected_count,
		&listing->anchor,&listing->cursor,index,mode
	);
	listing_take_flags(listing,flags);
	return result<0?-1:0;
}

int file_manager_listing_select_all(file_manager_listing*listing){
	bool*flags;
	int result;
	if(!listing){errno=EINVAL;return -1;}
	if(!(flags=listing_flags(listing)))return -1;
	result=gui_file_manager_surface_select_all(
		flags,listing->count,&listing->selected_count,&listing->anchor,&listing->cursor
	);
	listing_take_flags(listing,flags);
	return result<0?-1:0;
}

void file_manager_listing_select_none(file_manager_listing*listing){
	if(!listing)return;
	for(size_t index=0;index<listing->count;index++)listing->items[index].entry.selected=false;
	listing->selected_count=0;
	listing->anchor=listing->cursor=SIZE_MAX;
}
