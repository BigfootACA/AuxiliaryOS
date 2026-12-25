/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "zipfs"
#include"zipfs.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<kernel/core/log.h>
#include<kernel/fs/metadata.h>
#include<kernel/mm/page.h>
#include<kernel/task/cgroup.h>
#include"zipfs-adapter.h"
#include"zipfs-check.h"
#include"zipfs-name.h"

typedef struct zipfs_source{
	file*backing;
	zip_uint64_t size;
	zip_uint64_t offset;
	int64_t mtime;
	bool open;
	zip_error_t error;
}zipfs_source;

static int zipfs_backing_read(void*context,uint64_t offset,void*buffer,size_t length){
	file*backing=context;
	if(offset>INT64_MAX||(uint64_t)length>INT64_MAX-offset)RET(EFBIG);
	return file_pread(backing,(off_t)offset,buffer,length);
}

static zip_int64_t zipfs_source_cb(void*data,void*buffer,zip_uint64_t length,zip_source_cmd_t command){
	zipfs_source*ctx=data;
	zip_source_args_seek_t*seek;
	zip_int64_t offset;
	int r;
	switch(command){
		case ZIP_SOURCE_OPEN:
			ctx->offset=0,ctx->open=true;
			return 0;
		case ZIP_SOURCE_READ:
			if(!ctx->open)return 0;
			if(ctx->offset>=ctx->size)return 0;
			if(length>ctx->size-ctx->offset)length=ctx->size-ctx->offset;
			if(length>ZIP_INT64_MAX)length=ZIP_INT64_MAX;
			if(length&&(r=zipfs_backing_read(ctx->backing,ctx->offset,buffer,(size_t)length))){
				zip_error_set(&ctx->error,ZIP_ER_READ,r);
				return -1;
			}
			ctx->offset+=length;
			return (zip_int64_t)length;
		case ZIP_SOURCE_CLOSE:
			ctx->open=false;
			return 0;
		case ZIP_SOURCE_STAT:{
			zip_stat_t*stat=buffer;
			if(length<sizeof(*stat)){
				zip_error_set(&ctx->error,ZIP_ER_INVAL,0);
				return -1;
			}
			zip_stat_init(stat);
			stat->size=ctx->size;
			stat->mtime=ctx->mtime;
			stat->valid=ZIP_STAT_SIZE|ZIP_STAT_MTIME;
			return sizeof(*stat);
		}
		case ZIP_SOURCE_ERROR:
			return zip_error_to_data(&ctx->error,buffer,length);
		case ZIP_SOURCE_FREE:
			zip_error_fini(&ctx->error);
			free(ctx);
			return 0;
		case ZIP_SOURCE_SEEK:
			seek=ZIP_SOURCE_GET_ARGS(zip_source_args_seek_t,buffer,length,&ctx->error);
			if(!seek)return -1;
			if((offset=zip_source_seek_compute_offset(ctx->offset,ctx->size,buffer,length,&ctx->error))<0)return -1;
			ctx->offset=(zip_uint64_t)offset;
			return 0;
		case ZIP_SOURCE_TELL:
			return (zip_int64_t)ctx->offset;
		case ZIP_SOURCE_SUPPORTS:
			return ZIP_SOURCE_SUPPORTS_SEEKABLE;
		default:
			zip_error_set(&ctx->error,ZIP_ER_OPNOTSUPP,0);
			return -1;
	}
}

int zipfs_error(zip_file_t*file,int zip_error,int system_error){
	(void)file;
	switch(zip_error){
		case ZIP_ER_NOENT:return ENOENT;
		case ZIP_ER_EXISTS:return EEXIST;
		case ZIP_ER_INVAL:
		case ZIP_ER_INCONS:return EINVAL;
		case ZIP_ER_MEMORY:return ENOMEM;
		case ZIP_ER_NOZIP:return EINVAL;
		case ZIP_ER_READ:return EIO;
		case ZIP_ER_SEEK:return EIO;
		case ZIP_ER_CRC:return EIO;
		case ZIP_ER_OPNOTSUPP:return ENOTSUP;
		case ZIP_ER_ENCRNOTSUPP:return ENOKEY;
		default:return system_error>0?system_error:EIO;
	}
}

zipfs_state*zipfs_state_of(file*fo){
	if(unlikely(!fo||!fo->fs||!fo->fs->userdata))return NULL;
	return fo->fs->userdata;
}

page*zipfs_page_new(void){
	page*p=alloc_pages_flags(0,0);
	if(p&&cgroup_memory_charge_page(p,CGROUP_MEMORY_FILE)){
		free_page(p);
		return NULL;
	}
	return p;
}

struct zipfs_chunk{
	zipfs_chunk*next;
	page*page;
	size_t used;
};

/* Zeroed index memory, at most a page at once; all of it goes with the state. */
static void*index_alloc(zipfs_state*state,size_t size){
	zipfs_chunk*chunk=state->chunks;
	size=(size+sizeof(uint64_t)-1U)&~(sizeof(uint64_t)-1U);
	if(!chunk||size>PAGE_SIZE-chunk->used){
		page*p;
		if(size>PAGE_SIZE-sizeof(*chunk)||!(p=zipfs_page_new()))return NULL;
		chunk=page_to_virt(p);
		chunk->next=state->chunks,chunk->page=p;
		chunk->used=(sizeof(*chunk)+sizeof(uint64_t)-1U)&~(sizeof(uint64_t)-1U);
		state->chunks=chunk;
		state->chunk_bytes+=PAGE_SIZE;
	}
	void*at=(uint8_t*)chunk+chunk->used;
	chunk->used+=size;
	memzero(at,size);
	return at;
}

static zipfs_node*node_new(zipfs_state*state,zipfs_node*parent,const char*path,file_type type){
	zipfs_node*node;
	size_t size=strlen(path)+1U,cost=sizeof(*node)+size;
	if(unlikely(state->index_bytes+cost<state->index_bytes||state->index_bytes+cost>ZIPFS_MAX_INDEX_SIZE))return NULL;
	if(unlikely(!(node=index_alloc(state,sizeof(*node)))))return NULL;
	if(unlikely(!(node->path=index_alloc(state,size))))return NULL;
	memcpy(node->path,path,size);
	node->name=node->path;
	if(path[0]&&(node->name=strrchr(node->path,'/'))==NULL)node->name=node->path;
	if(path[0]&&node->name[0]=='/')node->name++;
	node->parent=parent;
	node->type=type;
	node->ino=state->next_ino++;
	node->index=UINT64_MAX;
	state->index_bytes+=cost;
	node->all_next=state->all,state->all=node;
	return node;
}

zipfs_node*zipfs_child(zipfs_node*parent,const char*name){
	zipfs_node*child;
	if(unlikely(!parent||!name))return NULL;
	for(child=parent->children;child;child=child->next){
		int order=strcmp(child->name,name);
		if(order==0)return child;
		if(order>0)break;
	}
	return NULL;
}

static unsigned char name_fold(unsigned char value){
	return value>='A'&&value<='Z'?(unsigned char)(value-'A'+'a'):value;
}

static zipfs_node*child_case(zipfs_node*parent,const char*name){
	for(zipfs_node*child=parent->children;child;child=child->next){
		const char*left=child->name,*right=name;
		while(*left&&*right&&name_fold((unsigned char)*left)==name_fold((unsigned char)*right))left++,right++;
		if(!*left&&!*right)return child;
	}
	return NULL;
}

static bool path_depth_ok(const char*path){
	unsigned depth=1;
	if(!path[0])return false;
	for(const char*p=path;*p;p++)if(*p=='/'&&++depth>ZIPFS_MAX_DEPTH)return false;
	return true;
}

typedef struct zipfs_parent_result{
	zipfs_node*node;
	int error;
}zipfs_parent_result;

static int child_insert(zipfs_node*parent,zipfs_node*child){
	zipfs_node**slot=&parent->children;
	for(;*slot;slot=&(*slot)->next){
		int order=strcmp((*slot)->name,child->name);
		if(order==0)return EINVAL;
		if(order>0)break;
	}
	child->next=*slot;
	*slot=child;
	return 0;
}

static zipfs_parent_result index_parents(zipfs_state*state,const char*path){
	zipfs_node*parent=state->root;
	const char*start=path,*slash;
	char name[FILE_NAME_MAX];
	while((slash=strchr(start,'/'))){
		size_t length=(size_t)(slash-start);
		zipfs_node*child;
		int r;
		if(unlikely(!length||length>=sizeof(name)))
			return (zipfs_parent_result){.error=SETERR(EINVAL)};
		memcpy(name,start,length),name[length]=0;
		if(!(child=zipfs_child(parent,name))){
			char component[FILE_PATH_MAX];
			size_t prefix=(size_t)(slash-path);
			if(unlikely(prefix>=sizeof(component)))
				return (zipfs_parent_result){.error=SETERR(ENAMETOOLONG)};
			if(state->strict&&child_case(parent,name))
				return (zipfs_parent_result){.error=SETERR(EINVAL)};
			memcpy(component,path,prefix),component[prefix]=0;
			if(unlikely(!(child=node_new(state,parent,component,FILE_FOLDER))))
				return (zipfs_parent_result){.error=SETERR(ENOMEM)};
			child->mode=0555,child->mtime=0;
			if(unlikely((r=child_insert(parent,child))!=0))
				return (zipfs_parent_result){.error=SETERR(r)};
		}else if(child->type!=FILE_FOLDER)
			return (zipfs_parent_result){.error=SETERR(EINVAL)};
		parent=child;
		start=slash+1;
	}
	return (zipfs_parent_result){.node=parent};
}

static int index_entry(
	zipfs_state*state,zip_uint64_t entry,const char*name,size_t length,zip_stat_t*stat
){
	zipfs_node*parent,*node;
	zipfs_node**slot;
	zipfs_parent_result parent_result;
	zip_uint8_t opsys=0;
	zip_uint32_t attributes=0;
	zip_uint32_t unix_mode=0;
	file_type type=FILE_NORMAL;
	mode_t mode;
	char path[FILE_PATH_MAX];
	const char*base;
	bool directory;
	int r;
	int name_result=zipfs_name_normalize(name,length,path,sizeof(path),&directory);
	if(name_result!=0)return state->strict?EINVAL:ZIPFS_SKIP;
	if(state->strict&&!path_depth_ok(path))return ENAMETOOLONG;
	if(!(stat->valid&ZIP_STAT_SIZE))return EINVAL;
	if(stat->size>(state->strict?ZIPFS_PACKAGE_ENTRY_SIZE:ZIPFS_MAX_ENTRY_SIZE))return EFBIG;
	int attributes_result=zip_file_get_external_attributes(
		state->archive,entry,ZIP_FL_UNCHANGED,&opsys,&attributes
	);
	if(attributes_result==0&&opsys==ZIP_OPSYS_UNIX)unix_mode=attributes>>16;
	if(state->strict){
		zip_uint16_t extra_length=0;
		const zip_uint8_t*extra=zip_file_extra_field_get_by_id(
			state->archive,entry,0x000d,0,&extra_length,ZIP_FL_CENTRAL|ZIP_FL_UNCHANGED
		);
		if(extra&&extra_length>12)return EINVAL;
	}
	if(state->strict&&(attributes_result!=0||opsys!=ZIP_OPSYS_UNIX))return EINVAL;
	if(state->strict&&!S_ISREG(unix_mode)&&!S_ISDIR(unix_mode))return EINVAL;
	if(state->strict&&S_ISDIR(unix_mode)!=directory)return EINVAL;
	if(S_ISLNK(unix_mode))type=FILE_SYMLINK;
	else if(S_ISDIR(unix_mode)||directory)type=FILE_FOLDER;
	else if(S_ISREG(unix_mode)||!unix_mode)type=FILE_NORMAL;
	else return ZIPFS_SKIP;
	if(state->strict){
		if(type!=FILE_NORMAL&&type!=FILE_FOLDER)return EINVAL;
		mode=type==FILE_FOLDER?0555:0444;
	}else if(type==FILE_FOLDER){
		mode=unix_mode?unix_mode&0777:0555;
		mode&=~(mode_t)0222;
	}else if(type==FILE_SYMLINK){
		mode=0777;
	}else{
		mode=unix_mode?unix_mode&0777:0444;
		mode&=~(mode_t)0222;
	}
	parent_result=index_parents(state,path);
	if(unlikely(parent_result.error))return parent_result.error;
	parent=parent_result.node;
	base=strrchr(path,'/');
	base=base?base+1:path;
	slot=&parent->children;
	if(state->strict&&(node=child_case(parent,base))&&strcmp(node->name,base))return EINVAL;
	while(*slot&&strcmp((*slot)->name,base))slot=&(*slot)->next;
	node=*slot;
	if(node){
		if(node->explicit_entry||type!=FILE_FOLDER||node->type!=FILE_FOLDER)return EINVAL;
	}else{
		if(unlikely(!(node=node_new(state,parent,path,type))))return ENOMEM;
		if(unlikely((r=child_insert(parent,node))!=0))return r;
	}
	node->type=type,node->mode=mode,node->explicit_entry=true;
	node->index=entry,node->size=stat->size;
	node->mtime=(stat->valid&ZIP_STAT_MTIME)?stat->mtime:0;
	node->method=(stat->valid&ZIP_STAT_COMP_METHOD)?stat->comp_method:ZIP_CM_STORE;
	node->encryption=(stat->valid&ZIP_STAT_ENCRYPTION_METHOD)?stat->encryption_method:ZIP_EM_NONE;
	return 0;
}

static int verify_extents(zipfs_state*state){
	zipfs_node*node;
	zipfs_extent*extents;
	size_t count=0,at=0;
	for(node=state->all;node;node=node->all_next)if(node->index!=UINT64_MAX)count++;
	if(!count)return 0;
	if(count>SIZE_MAX/sizeof(*extents))return ENOMEM;
	if(!(extents=malloc(count*sizeof(*extents))))return ENOMEM;
	for(node=state->all;node;node=node->all_next){
		zip_uint64_t start,end;
		if(node->index==UINT64_MAX)continue;
		if(zipfs_entry_extent(state->archive,node->index,&start,&end)!=0){
			free(extents);
			return EINVAL;
		}
		extents[at++]=(zipfs_extent){.start=start,.end=end};
	}
	int r=zipfs_extents_check(extents,count,state->central_offset);
	free(extents);
	return r;
}

static int build_index(zipfs_state*state,zip_uint64_t total_entries,zip_uint64_t central_offset){
	zip_uint64_t total=0,entry;
	size_t ignored=0;
	int r;
	if(state->strict&&total_entries>ZIPFS_PACKAGE_ENTRIES)return EFBIG;
	state->root=node_new(state,NULL,"",FILE_FOLDER);
	if(!state->root)return ENOMEM;
	state->root->mode=0555;
	for(entry=0;entry<total_entries;entry++){
		const char*name=zip_get_name(state->archive,entry,ZIP_FL_ENC_GUESS);
		zip_stat_t stat;
		zip_error_t*error;
		if(!name){
			error=zip_get_error(state->archive);
			return zipfs_error(NULL,zip_error_code_zip(error),zip_error_code_system(error));
		}
		if(zip_stat_index(state->archive,entry,0,&stat)!=0){
			error=zip_get_error(state->archive);
			return zipfs_error(NULL,zip_error_code_zip(error),zip_error_code_system(error));
		}
		if(!(stat.valid&ZIP_STAT_NAME))return EINVAL;
		if((r=index_entry(state,entry,name,strlen(name),&stat))!=0){
			if(r==ZIPFS_SKIP){ignored++;continue;}
			return r;
		}
		uint64_t max_total=state->strict?ZIPFS_PACKAGE_TOTAL_SIZE:ZIPFS_MAX_TOTAL_SIZE;
		if(stat.size>max_total-total)return EFBIG;
		total+=stat.size;
	}
	state->central_offset=central_offset;
	if((r=verify_extents(state))!=0)return r;
	if(ignored)log_warn("%s: ignored %zu invalid entries",state->fs->source_name,ignored);
	return 0;
}

static int backing_metadata(zipfs_state*state){
	file_times times;
	if(!file_get_path(state->backing,state->canonical,sizeof(state->canonical)))RET(ENAMETOOLONG);
	if(file_get_times(state->backing,&times)!=0)return 0;
	state->modify=times.modify,state->modify_nsec=times.modify_nsec;
	state->change=times.change,state->change_nsec=times.change_nsec;
	state->has_modify=true,state->has_change=true;
	return 0;
}

int zipfs_state_check(zipfs_state*state){
	file_times times;
	char path[FILE_PATH_MAX];
	size_t size;
	int r;
	if(unlikely(!state))RET(EINVAL);
	if(unlikely(state->stale))RET(ESTALE);
	if((r=file_get_size(state->backing,&size))!=0)return r;
	if(size!=state->archive_size){
		state->stale=true;
		RET(ESTALE);
	}
	if(!file_get_path(state->backing,path,sizeof(path)))RET(ENAMETOOLONG);
	if(strcmp(path,state->canonical)){
		state->stale=true;
		RET(ESTALE);
	}
	if(file_get_times(state->backing,&times)!=0)return 0;
	if(state->has_modify&&(times.modify!=state->modify||
		times.modify_nsec!=state->modify_nsec)){
		state->stale=true;
		RET(ESTALE);
	}
	if(state->has_change&&(times.change!=state->change||
		times.change_nsec!=state->change_nsec)){
		state->stale=true;
		RET(ESTALE);
	}
	return 0;
}

static void zipfs_release_backing(void*source){
	file_unref(source);
}

static void zipfs_state_free(zipfs_state*state){
	zipfs_chunk*chunk,*next;
	if(!state)return;
	if(state->archive)zip_discard(state->archive);
	cgroup_memory_unreserve(state->footprint);
	for(chunk=state->chunks;chunk;chunk=next){
		next=chunk->next;
		free_page(chunk->page);
	}
	free(state);
}

static int zipfs_source_name(char*out,size_t capacity,const char*description,size_t length){
	static const char hex[]="0123456789ABCDEF";
	static const char prefix[]="zip://[";
	size_t at=0;
	if(!out||!description)RET(EINVAL);
	if(capacity<sizeof(prefix)+2U)RET(ENAMETOOLONG);
	memcpy(out,prefix,sizeof(prefix)-1U);
	at=sizeof(prefix)-1U;
	for(size_t index=0;index<length;index++){
		uint8_t value=(uint8_t)description[index];
		if(value=='%'||value=='['||value==']'){
			if(capacity-at<5U)return ENAMETOOLONG;
			out[at++]='%',out[at++]=hex[value>>4],out[at++]=hex[value&0xfU];
		}else{
			if(capacity-at<3U)return ENAMETOOLONG;
			out[at++]=(char)value;
		}
	}
	out[at++]=']',out[at]=0;
	return 0;
}

static void zipfs_attach_root(file *root, zipfs_state *state)
{
	root->userdata = state->root;
	root->type = FILE_FOLDER;
	root->mode = state->root->mode;
	root->ino = state->root->ino;
}

static int zipfs_mount_url_mode_impl(filesystem*fs,file*root,file*resolved,const char*description,size_t length,bool strict){
	zipfs_state*state;
	zipfs_source*source_data;
	zip_source_t*source;
	zip_error_t error;
	zipfs_layout layout;
	file*backing;
	size_t size;
	int r;
	if(unlikely(!fs||!root||!description||!length))RET(EINVAL);
	if (fs->userdata && fs->source) {
		/* A later lookup crosses the mount with a fresh directory handle. */
		zipfs_attach_root(root, fs->userdata);
		return 0;
	}
	if(unlikely(length>=FILE_PATH_MAX))RET(ENAMETOOLONG);
	/* Only absolute VFS paths and complete nested URLs name a source. */
	if(unlikely(description[0]!='/'&&!file_path_is_url(description)))RET(EINVAL);
	if(resolved)backing=file_ref(resolved);
	else if((r=file_open_mode(NULL,&backing,description,
		FILE_READ|(file_path_is_url(description)?FILE_URL:0),0))!=0)return r;
	if(backing->type!=FILE_NORMAL){
		r=backing->type==FILE_FOLDER?ENOTDIR:ENXIO;
		file_unref(backing);
		return r;
	}
	if((r=file_get_size(backing,&size))!=0){
		file_unref(backing);
		return r;
	}
	if(size>(strict?ZIPFS_PACKAGE_ARCHIVE_SIZE:ZIPFS_MAX_ARCHIVE_SIZE)){
		file_unref(backing);
		RET(EFBIG);
	}
	if(unlikely(!(state=zalloc(sizeof(*state))))){
		file_unref(backing);
		RET(ENOMEM);
	}
	mutex_init(&state->lock,"zipfs");
	state->fs=fs,state->backing=backing,state->archive_size=size,state->next_ino=1,state->strict=strict;
	if((r=backing_metadata(state))!=0)goto fail;
	if((r=zipfs_preflight(zipfs_backing_read,backing,size,&layout))!=0||
		(r=zipfs_extra_fields(zipfs_backing_read,backing,&layout))!=0){
		log_warn("%s: invalid archive: %s",description,strerror(r));
		goto fail;
	}
	/*
	 * What parsing can take, so that a group without room for it is refused first: the
	 * directory and what names it, and per extra field one object and its data rounded up.
	 */
	uint64_t parsing=2U*layout.central_size+512U*layout.entries+16384U+
		layout.extra_fields*(mm_slab_alloc_size(3U*sizeof(void*))+mm_slab_alloc_size(1))+2U*layout.extra_bytes+
		/* The comment once, the name both as read and as a string. */
		mm_slab_alloc_size(ZIPFS_TAIL_BUFFER)+3U*mm_slab_alloc_size(ZIPFS_MAX_STRING);
	if(parsing>SIZE_MAX-ZIPFS_MAX_INDEX_SIZE){r=ENOMEM;goto fail;}
	if((r=cgroup_memory_reserve((size_t)parsing,&state->footprint))!=0)goto fail;
	if(unlikely(!(source_data=zalloc(sizeof(*source_data))))){r=ENOMEM;goto fail;}
	zip_error_init(&error);
	zip_error_init(&source_data->error);
	source_data->backing=backing,source_data->size=size;
	source_data->mtime=state->has_modify?state->modify:0;
	if(!(source=zip_source_function_create(zipfs_source_cb,source_data,&error))){
		zip_error_fini(&error);
		zip_error_fini(&source_data->error);
		free(source_data);
		r=ENOMEM;
		goto fail;
	}
	if(!(state->archive=zip_open_from_source(source,ZIP_RDONLY|ZIP_CHECKCONS,&error))){
		r=zipfs_error(NULL,zip_error_code_zip(&error),zip_error_code_system(&error));
		log_warn("%s: cannot open archive: %s",description,zip_error_strerror(&error));
		zip_error_fini(&error);
		zip_source_free(source);
		goto fail;
	}
	zip_error_fini(&error);
	zip_int64_t entries=zip_get_num_entries(state->archive,0);
	if(entries<0){r=EINVAL;goto fail;}
	if((r=build_index(state,(zip_uint64_t)entries,layout.central_offset))!=0){
		log_warn("%s: invalid archive index: %s",description,strerror(r));
		goto fail;
	}
	/* The names, extra fields and comments the library keeps can far outgrow the index. */
	uint64_t footprint=zipfs_archive_footprint(state->archive,mm_slab_alloc_size)+mm_slab_alloc_size(sizeof(*source_data));
	if(footprint>SIZE_MAX-ZIPFS_MAX_INDEX_SIZE){r=ENOMEM;goto fail;}
	state->footprint_bytes=(size_t)footprint;
	cgroup_memory_unreserve(state->footprint);
	if((r=cgroup_memory_reserve(state->footprint_bytes,&state->footprint))!=0)goto fail;
	if((r=zipfs_source_name(fs->source_name,sizeof(fs->source_name),description,length))!=0)goto fail;
	zipfs_attach_root(root, state);
	fs->mount_flags=MS_RDONLY|MS_NODEV|MS_NOSUID;
	fs->fixed_flags=MS_RDONLY;
	strlcpy(fs->name,backing->name,sizeof(fs->name));
	fs->source=backing,fs->source_release=zipfs_release_backing,fs->userdata=state;
	fs->idle_bytes=state->chunk_bytes+state->footprint_bytes;
	return 0;
fail:
	zipfs_state_free(state);
	file_unref(backing);
	return r;
}

int zipfs_mount_url_mode(filesystem*fs,file*root,file*backing,const char*description,size_t length,bool strict){
	return zipfs_mount_url_mode_impl(fs,root,backing,description,length,strict);
}

int zipfs_mount_url(filesystem*fs,file*root,file*backing,const char*description,size_t length){
	return zipfs_mount_url_mode(fs,root,backing,description,length,false);
}

int zipfs_umount(filesystem*fs){
	zipfs_state*state=fs?fs->userdata:NULL;
	if(unlikely(!state))RET(EINVAL);
	zipfs_state_free(state);
	fs->userdata=NULL;
	return 0;
}
