/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"listing.h"
#include"surface.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define LISTING_READ        64U
#define LISTING_BATCH_FIRST 512U
#define LISTING_BATCH_MOST  65536U

#define KEPT_SELECTED (1U << 0)
#define KEPT_CURSOR   (1U << 1)
#define KEPT_ANCHOR   (1U << 2)

struct file_manager_kept{
	char*path;
	unsigned flags;
};

void file_manager_listing_init(file_manager_listing*listing){
	*listing=(file_manager_listing){
		.anchor=FILE_MANAGER_LISTING_NONE,.cursor=FILE_MANAGER_LISTING_NONE,
		.found_anchor=FILE_MANAGER_LISTING_NONE,.found_cursor=FILE_MANAGER_LISTING_NONE,
	};
}

static void listing_close(file_manager_listing*listing){
	if(!listing->handle)return;
	(void)listing->backend->directory_close(NULL,listing->handle);
	listing->handle=NULL;
}

void file_manager_listing_release(file_manager_listing*listing){
	if(!listing)return;
	listing_close(listing);
	for(size_t index=0;index<FILE_MANAGER_LISTING_BLOCKS;index++)free(listing->blocks[index]);
	for(size_t index=0;index<listing->directory_count;index++)free(listing->directories[index]);
	for(size_t index=0;index<listing->kept_count;index++)free(listing->kept[index].path);
	free(listing->directories);
	free(listing->kept);
	free(listing->order);
	free(listing->next);
	free(listing->query);
	file_manager_listing_init(listing);
}

static file_manager_item*listing_item(const file_manager_listing*listing,uint32_t id){
	return &listing->blocks[id/FILE_MANAGER_LISTING_BLOCK][id%FILE_MANAGER_LISTING_BLOCK];
}

static int listing_grow(void**array,size_t*capacity,size_t count,size_t size){
	size_t next;
	void*grown;
	if(count<*capacity)return 0;
	next=*capacity?*capacity*2U:LISTING_READ;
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

int file_manager_listing_prepare(
	file_manager_listing*listing,const gui_file_manager_backend_ops*backend,
	const char*root,const char*query,unsigned flags,size_t limit
){
	const size_t most=(size_t)FILE_MANAGER_LISTING_BLOCK*FILE_MANAGER_LISTING_BLOCKS;
	int saved;
	if(!listing||!backend||!root){errno=EINVAL;return -1;}
	file_manager_listing_release(listing);
	listing->backend=backend;
	listing->flags=flags;
	listing->limit=limit<most?limit:most;
	if(query&&!(listing->query=strdup(query)))goto fail;
	if(listing_add_directory(listing,root)<0)goto fail;
	return 0;
fail:
	saved=errno;
	file_manager_listing_release(listing);
	errno=saved;
	return -1;
}

int file_manager_listing_start(file_manager_listing*listing){
	if(!listing||!listing->backend||!listing->directory_count){errno=EINVAL;return -1;}
	return listing->backend->directory_open(NULL,listing->directories[0],&listing->handle);
}

int file_manager_listing_open(
	file_manager_listing*listing,const gui_file_manager_backend_ops*backend,
	const char*root,const char*query,unsigned flags,size_t limit
){
	int saved;
	if(file_manager_listing_prepare(listing,backend,root,query,flags,limit)<0)return -1;
	if(!file_manager_listing_start(listing))return 0;
	saved=errno;
	file_manager_listing_release(listing);
	errno=saved;
	return -1;
}

static int listing_kept_compare(const void*left,const void*right){
	return strcmp(((const file_manager_kept*)left)->path,((const file_manager_kept*)right)->path);
}

static int listing_keep_path(file_manager_listing*listing,const char*path,unsigned flags){
	char*copy;
	if(listing_grow(
		(void**)&listing->kept,&listing->kept_capacity,listing->kept_count,sizeof(*listing->kept)
	)<0)return -1;
	if(!(copy=strdup(path)))return -1;
	listing->kept[listing->kept_count++]=(file_manager_kept){.path=copy,.flags=flags};
	return 0;
}

int file_manager_listing_keep(file_manager_listing*listing,const file_manager_listing*old){
	size_t merged=0;
	char*path;
	if(!listing||!old){errno=EINVAL;return -1;}
	if(!(path=malloc(GUI_FILE_MANAGER_PATH_MAX)))return -1;
	for(size_t position=0;position<old->count;position++){
		uint32_t id=old->order[position];
		const file_manager_item*item=listing_item(old,id);
		unsigned flags=(item->entry.selected?KEPT_SELECTED:0U)|
			(id==old->cursor?KEPT_CURSOR:0U)|(id==old->anchor?KEPT_ANCHOR:0U);
		if(!flags)continue;
		if(gui_file_manager_path_join(item->directory,item->entry.name,path,GUI_FILE_MANAGER_PATH_MAX)<0)continue;
		if(listing_keep_path(listing,path,flags)<0){free(path);errno=ENOMEM;return -1;}
	}
	free(path);
	/* What the old one had not got to yet; its step may still be running. */
	if(!old->touched)
		for(size_t index=0;index<old->kept_count;index++)
			if(listing_keep_path(listing,old->kept[index].path,old->kept[index].flags)<0)return -1;
	if(!listing->kept_count)return 0;
	qsort(listing->kept,listing->kept_count,sizeof(*listing->kept),listing_kept_compare);
	for(size_t index=1;index<listing->kept_count;index++){
		if(!strcmp(listing->kept[merged].path,listing->kept[index].path)){
			listing->kept[merged].flags|=listing->kept[index].flags;
			free(listing->kept[index].path);
		}else listing->kept[++merged]=listing->kept[index];
	}
	listing->kept_count=merged+1U;
	return 0;
}

/* path is room for GUI_FILE_MANAGER_PATH_MAX bytes. */
static void listing_restore(file_manager_listing*listing,uint32_t id,char*path){
	file_manager_item*item=listing_item(listing,id);
	size_t low=0,high=listing->kept_count;
	if(!high||gui_file_manager_path_join(item->directory,item->entry.name,path,GUI_FILE_MANAGER_PATH_MAX)<0)return;
	while(low<high){
		size_t middle=low+(high-low)/2U;
		int order=strcmp(listing->kept[middle].path,path);
		if(!order){
			unsigned flags=listing->kept[middle].flags;
			item->entry.selected=(flags&KEPT_SELECTED)!=0;
			if(flags&KEPT_CURSOR)listing->found_cursor=id;
			if(flags&KEPT_ANCHOR)listing->found_anchor=id;
			return;
		}
		if(order<0)low=middle+1U;
		else high=middle;
	}
}

static int listing_append(
	file_manager_listing*listing,const gui_file_manager_entry*entry,const char*directory,char*path
){
	uint32_t id=(uint32_t)listing->stored;
	file_manager_item**block=&listing->blocks[id/FILE_MANAGER_LISTING_BLOCK];
	file_manager_item*item;
	if(!*block&&!(*block=malloc(FILE_MANAGER_LISTING_BLOCK*sizeof(**block))))return -1;
	item=listing_item(listing,id);
	item->entry=*entry;
	item->entry.selected=false;
	item->entry.order=id;
	item->directory=directory;
	listing->stored++;
	listing_restore(listing,id,path);
	return 0;
}

/* Up to one batch of entries, over as many directories as that takes. */
static int listing_read(
	file_manager_listing*listing,file_manager_listing_cancel_fn cancelled,void*opaque
){
	const gui_file_manager_backend_ops*backend=listing->backend;
	size_t wanted=listing->stored<LISTING_BATCH_FIRST?LISTING_BATCH_FIRST:listing->stored;
	size_t scanned=0;
	gui_file_manager_entry*entries;
	char*child=NULL;
	int error=0;
	if(wanted>LISTING_BATCH_MOST)wanted=LISTING_BATCH_MOST;
	if(!(entries=malloc(LISTING_READ*sizeof(*entries)))||!(child=malloc(GUI_FILE_MANAGER_PATH_MAX))){
		free(entries);
		errno=ENOMEM;
		return -1;
	}
	while(!error&&!listing->finished&&scanned<wanted){
		const char*path;
		size_t count=0;
		bool done=false;
		if(cancelled&&cancelled(opaque)){error=ECANCELED;break;}
		if(listing->directory_next>=listing->directory_count){listing->finished=true;break;}
		path=listing->directories[listing->directory_next];
		/* The directories are the queue: no recursion, whatever the depth. */
		if(!listing->handle&&backend->directory_open(NULL,path,&listing->handle)<0){
			if(errno==ENOMEM){error=ENOMEM;break;}
			listing->handle=NULL;
			listing->unreadable++,listing->directory_next++,scanned++;
			continue;
		}
		if(backend->directory_read(NULL,listing->handle,entries,LISTING_READ,&count,&done)<0)error=errno?:EIO;
		else if(count>LISTING_READ||(!count&&!done))error=EPROTO;
		if(error){
			/* Below the root of a search, one bad directory is skipped. */
			if(!listing->directory_next||error==ENOMEM)break;
			error=0;
			listing_close(listing);
			listing->unreadable++,listing->directory_next++,scanned++;
			continue;
		}
		for(size_t index=0;index<count;index++){
			const gui_file_manager_entry*entry=&entries[index];
			bool directory=entry->type==GUI_FILE_MANAGER_ENTRY_DIRECTORY;
			if(!strcmp(entry->name,".")||!strcmp(entry->name,"..")||
			   (!(listing->flags&FILE_MANAGER_LISTING_HIDDEN)&&entry->name[0]=='.'))continue;
			/* A path that does not fit cannot be listed below. */
			if(listing->query&&directory&&
			   !gui_file_manager_path_join(path,entry->name,child,GUI_FILE_MANAGER_PATH_MAX)&&
			   listing_add_directory(listing,child)<0){error=errno;break;}
			if((listing->flags&FILE_MANAGER_LISTING_DIRECTORIES)&&!directory)continue;
			if(!listing_matches(entry->name,listing->query))continue;
			if(listing->stored>=listing->limit){listing->truncated=listing->finished=true;break;}
			if(listing_append(listing,entry,path,child)<0){error=errno;break;}
		}
		scanned+=count?count:1U;
		if(done&&!error){
			listing_close(listing);
			listing->directory_next++;
		}
	}
	free(child);
	free(entries);
	if(error){errno=error;return -1;}
	return 0;
}

static int listing_compare(const file_manager_listing*listing,uint32_t left,uint32_t right){
	return gui_file_manager_entry_compare(
		&listing_item(listing,left)->entry,&listing_item(listing,right)->entry,
		listing->step_field,listing->step_direction
	);
}

static void listing_merge(
	const file_manager_listing*listing,uint32_t*out,
	const uint32_t*left,size_t left_count,const uint32_t*right,size_t right_count
){
	size_t first=0,second=0;
	while(first<left_count&&second<right_count)
		*out++=listing_compare(listing,left[first],right[second])<=0?left[first++]:right[second++];
	while(first<left_count)*out++=left[first++];
	while(second<right_count)*out++=right[second++];
}

/* A merge sort carries its context, unlike qsort, and can be stopped. */
static int listing_sort(
	const file_manager_listing*listing,uint32_t*ids,uint32_t*spare,size_t count,
	file_manager_listing_cancel_fn cancelled,void*opaque
){
	uint32_t*from=ids,*to=spare;
	for(size_t width=1;width<count;width*=2U){
		uint32_t*swap;
		if(cancelled&&cancelled(opaque)){errno=ECANCELED;return -1;}
		for(size_t at=0;at<count;at+=2U*width){
			size_t left=count-at<width?count-at:width;
			size_t right=count-at-left<width?count-at-left:width;
			listing_merge(listing,to+at,from+at,left,from+at+left,right);
		}
		swap=from,from=to,to=swap;
	}
	if(from!=ids)memcpy(ids,from,count*sizeof(*ids));
	return 0;
}

/* A whole sort when the order changed, else only the new entries are merged in. */
static int listing_arrange(
	file_manager_listing*listing,file_manager_listing_cancel_fn cancelled,void*opaque
){
	size_t total=listing->stored;
	bool whole=listing->step_field!=listing->field||listing->step_direction!=listing->direction;
	size_t shown=whole?0:listing->count,fresh=total-shown;
	uint32_t*next,*ids,*spare;
	int result=-1;
	free(listing->next);
	listing->next=NULL;
	if(!whole&&total==listing->count)return 0;
	next=malloc((total?total:1U)*sizeof(*next));
	ids=malloc((fresh?fresh:1U)*sizeof(*ids));
	spare=malloc((fresh?fresh:1U)*sizeof(*spare));
	if(next&&ids&&spare){
		for(size_t index=0;index<fresh;index++)ids[index]=(uint32_t)(shown+index);
		if(!listing_sort(listing,ids,spare,fresh,cancelled,opaque)){
			listing_merge(listing,next,listing->order,shown,ids,fresh);
			listing->next=next,listing->next_count=total;
			next=NULL,result=0;
		}
	}
	free(next);
	free(ids);
	free(spare);
	return result;
}

void file_manager_listing_order(
	file_manager_listing*listing,gui_file_manager_sort_field field,
	gui_file_manager_sort_direction direction
){
	listing->step_field=field,listing->step_direction=direction;
}

int file_manager_listing_step(
	file_manager_listing*listing,file_manager_listing_cancel_fn cancelled,void*opaque
){
	int error=0;
	if(!listing||!listing->backend){errno=EINVAL;return -1;}
	if(!listing->finished&&listing_read(listing,cancelled,opaque)<0)error=errno;
	if(error!=ECANCELED){
		/* What was read before a failure is still shown. */
		if(error)listing->finished=true;
		if(listing_arrange(listing,cancelled,opaque)<0&&!error)error=errno;
	}
	if(listing->finished)listing_close(listing);
	if(error){errno=error;return -1;}
	return 0;
}

void file_manager_listing_publish(file_manager_listing*listing){
	if(!listing||!listing->next)return;
	for(size_t id=listing->count;id<listing->next_count;id++){
		file_manager_item*item=listing_item(listing,(uint32_t)id);
		if(listing->touched)item->entry.selected=false;
		else if(item->entry.selected)listing->selected_count++;
	}
	if(!listing->touched){
		if(listing->found_cursor<listing->next_count)listing->cursor=listing->found_cursor;
		if(listing->found_anchor<listing->next_count)listing->anchor=listing->found_anchor;
	}
	free(listing->order);
	listing->order=listing->next,listing->count=listing->next_count;
	listing->next=NULL;
	listing->field=listing->step_field,listing->direction=listing->step_direction;
}

bool file_manager_listing_pending(
	const file_manager_listing*listing,gui_file_manager_sort_field field,
	gui_file_manager_sort_direction direction
){
	return !listing->finished||listing->field!=field||listing->direction!=direction;
}

const file_manager_item*file_manager_listing_at(const file_manager_listing*listing,size_t position){
	if(!listing||position>=listing->count)return NULL;
	return listing_item(listing,listing->order[position]);
}

int file_manager_listing_path(
	const file_manager_listing*listing,size_t position,char*path,size_t size
){
	const file_manager_item*item=file_manager_listing_at(listing,position);
	if(!item){errno=ERANGE;return -1;}
	return gui_file_manager_path_join(item->directory,item->entry.name,path,size);
}

ssize_t file_manager_listing_find(const file_manager_listing*listing,const char*path){
	const char*slash=path?strrchr(path,'/'):NULL;
	size_t length;
	if(!listing||!slash)return -1;
	/* The root keeps its slash. */
	length=slash==path?1U:(size_t)(slash-path);
	for(size_t position=0;position<listing->count;position++){
		const file_manager_item*item=file_manager_listing_at(listing,position);
		if(!strcmp(item->entry.name,slash+1)&&strlen(item->directory)==length&&
		   !memcmp(item->directory,path,length))return (ssize_t)position;
	}
	return -1;
}

static size_t listing_position(const file_manager_listing*listing,uint32_t id){
	if(id!=FILE_MANAGER_LISTING_NONE)
		for(size_t position=0;position<listing->count;position++)
			if(listing->order[position]==id)return position;
	return SIZE_MAX;
}

ssize_t file_manager_listing_cursor(const file_manager_listing*listing){
	size_t position=listing?listing_position(listing,listing->cursor):SIZE_MAX;
	return position==SIZE_MAX?-1:(ssize_t)position;
}

/* The shared selection rules work on a plain array of positions. */
static int listing_apply(
	file_manager_listing*listing,bool all,size_t position,gui_file_manager_selection_mode mode
){
	size_t anchor,cursor;
	bool*flags;
	int result;
	if(!listing){errno=EINVAL;return -1;}
	if(!(flags=malloc(listing->count?listing->count*sizeof(*flags):1U)))return -1;
	for(size_t index=0;index<listing->count;index++)
		flags[index]=file_manager_listing_at(listing,index)->entry.selected;
	anchor=listing_position(listing,listing->anchor);
	cursor=listing_position(listing,listing->cursor);
	result=all?gui_file_manager_surface_select_all(
		flags,listing->count,&listing->selected_count,&anchor,&cursor
	):gui_file_manager_surface_select(
		flags,listing->count,&listing->selected_count,&anchor,&cursor,position,mode
	);
	for(size_t index=0;index<listing->count;index++)
		listing_item(listing,listing->order[index])->entry.selected=flags[index];
	listing->anchor=anchor<listing->count?listing->order[anchor]:FILE_MANAGER_LISTING_NONE;
	listing->cursor=cursor<listing->count?listing->order[cursor]:FILE_MANAGER_LISTING_NONE;
	listing->touched=true;
	free(flags);
	return result<0?-1:0;
}

int file_manager_listing_select(
	file_manager_listing*listing,size_t position,gui_file_manager_selection_mode mode
){
	return listing_apply(listing,false,position,mode);
}

int file_manager_listing_select_all(file_manager_listing*listing){
	return listing_apply(listing,true,0,GUI_FILE_MANAGER_SELECT_REPLACE);
}

void file_manager_listing_select_none(file_manager_listing*listing){
	if(!listing)return;
	for(size_t index=0;index<listing->count;index++)
		listing_item(listing,listing->order[index])->entry.selected=false;
	listing->selected_count=0;
	listing->anchor=listing->cursor=FILE_MANAGER_LISTING_NONE;
	listing->touched=true;
}
