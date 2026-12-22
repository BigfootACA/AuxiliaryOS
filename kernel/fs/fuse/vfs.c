/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Shared client for the device and virtqueue transports. */
#define TAG "fuse"
#include"cache-private.h"
#include<fcntl.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<kernel/core/initdata.h>
#include<kernel/fs/metadata.h>
#include<kernel/fs/perm.h>
#include<kernel/task/perm.h>
#include<kernel/time/timer.h>
#include<kernel/task/task-api.h>
#include<kernel/ns/capable.h>

static int fuse_read_folio(struct address_space*m,folio*f){
	fuse_inode*node=m?m->private:NULL;
	if(!node||!f)return EINVAL;
	return fuse_inode_mapping_read(node,f->index<<PAGE_SIZE_BITS,
		page_to_virt(f),PAGE_SIZE);
}

const struct address_space_operations fuse_filemap_aops={
	.read_folio=fuse_read_folio,
};
static uint32_t fuse_flags(file_flag flags){
	uint32_t value=has_bit(flags,FILE_WRITE)?(has_bit(flags,FILE_READ)?O_RDWR:O_WRONLY):O_RDONLY;
	if(has_bit(flags,FILE_APPEND))value|=O_APPEND;
	if(has_bit(flags,FILE_NONBLOCK))value|=O_NONBLOCK;
	if(has_bit(flags,FILE_DSYNC))value|=O_DSYNC;
	if(has_bit(flags,FILE_SYNC))value|=O_SYNC;
	if(has_bit(flags,FILE_NOATIME))value|=O_NOATIME;
	return value;
}

static file_type fuse_type(uint32_t mode){
	switch(mode&S_IFMT){
		case S_IFDIR:return FILE_FOLDER;
		case S_IFLNK:return FILE_SYMLINK;
		case S_IFCHR:return FILE_CHAR;
		case S_IFBLK:return FILE_BLOCK;
		case S_IFSOCK:return FILE_SOCKET;
		default:return FILE_NORMAL;
	}
}

static void fuse_set_file_attrs(file*fo,const fuse_attr*attr){
	fuse_file*state=fo->userdata;
	fo->type=fuse_type(attr->mode);
	fo->mode=attr->mode&07777;
	fo->ino=attr->ino?:state->nodeid;
	fo->rdev=attr->rdev;
}

static void fuse_snapshot(file*fo,fuse_attr*attr){
	fuse_file*state=fo->userdata;
	fuse_inode_read(state->node,attr,NULL,NULL);
	fuse_set_file_attrs(fo,attr);
}

static int fuse_apply(file*fo,const fuse_attr*attr,uint64_t seconds,uint32_t nsec,uint64_t version,bool force,bool mapping_locked){
	fuse_file*state=fo->userdata;
	bool applied=false;
	int r=fuse_inode_apply(state->node,attr,seconds,nsec,version,force,&applied);
	fuse_attr snapshot;
	if(!r&&!applied){
		fuse_inode_invalidate(state->node);
		r=filemap_invalidate(&state->node->mapping);
		return r?:ESTALE;
	}
	if(!r)fuse_inode_sync_mapping(state->node,mapping_locked);
	if(!r)fuse_snapshot(fo,&snapshot);
	return r;
}

int fuse_refresh(file*fo,fuse_attr*attr){
	fuse_file*state=fo->userdata;
	struct{fuse_out_header header;fuse_attr_out body;}out;
	fuse_getattr_in in={0};
	fuse_attr snapshot;
	size_t used;
	int r;
	uint64_t until;
	bool busy,applied;
	if(state->opened)in.getattr_flags=FUSE_GETATTR_FH,in.fh=state->fh;
	for(unsigned attempt=0;attempt<4;){
		uint64_t version=fuse_attr_version(state->super);
		fuse_inode_read(state->node,&snapshot,&until,&busy);
		if(busy){
			if((r=mutex_lock(&state->node->busy_lock)))return r;
			mutex_unlock(&state->node->busy_lock);
			continue;
		}
		if(timer_read_milliseconds()<until){
			fuse_set_file_attrs(fo,&snapshot);
			if(attr)*attr=snapshot;
			return 0;
		}
		attempt++;
		r=fuse_call(state->super,FUSE_GETATTR,state->nodeid,&in,sizeof(in),NULL,0,&out,sizeof(out),&used);
		if(r)return r;
		if(used!=sizeof(out))return EPROTO;
		r=fuse_inode_apply(state->node,&out.body.attr,out.body.attr_valid,out.body.attr_valid_nsec,version,false,&applied);
		if(r)return r;
		if(applied)fuse_inode_sync_mapping(state->node,false);
		fuse_inode_read(state->node,&snapshot,&until,&busy);
		if(!busy&&(applied||until)){
			fuse_snapshot(fo,&snapshot);
			if(attr)*attr=snapshot;
			return 0;
		}
	}
	return ESTALE;
}

static int fuse_forget(fuse_super*super,uint64_t nodeid){
	fuse_forget_in in={.nlookup=1};
	return fuse_no_reply(super,FUSE_FORGET,nodeid,&in,sizeof(in));
}

static int fuse_bad_reply(fuse_super*super){
	__atomic_store_n(&super->init_error,EPROTO,__ATOMIC_RELEASE);
	if(super->local&&super->transport->disconnect)super->transport->disconnect(super->transport);
	return EPROTO;
}

static int fuse_open_node(file*fo,file_flag flags){
	fuse_file*state=fo->userdata;
	struct{fuse_out_header header;fuse_open_out body;}out;
	fuse_open_in in={.flags=fuse_flags(flags)};
	size_t used;
	int r;
	if(fo->type!=FILE_NORMAL&&fo->type!=FILE_FOLDER)return 0;
	if(has_bit(flags,FILE_PATH))return 0;
	r=fuse_call(state->super,fo->type==FILE_FOLDER?FUSE_OPENDIR:FUSE_OPEN,
		state->nodeid,&in,sizeof(in),NULL,0,&out,sizeof(out),&used);
	if(r==EPROTO)return fuse_bad_reply(state->super);
	if(r)return r;
	if(used!=sizeof(out))return fuse_bad_reply(state->super);
	state->fh=out.body.fh;
	state->flags=in.flags;
	state->opened=true;
	return 0;
}

static int fuse_open_file(file*path,file**out,file_flag flags){
	fuse_file*source=path->userdata,*state;
	file*fo;
	int r;
	if(source->created||(path->type!=FILE_FOLDER&&path->type!=FILE_NORMAL)){
		*out=file_ref(path);
		return 0;
	}
	if(!(fo=file_new()))return ENOMEM;
	if(!(state=zalloc(sizeof(*state)))){file_unref(fo);return ENOMEM;}
	state->super=source->super;state->nodeid=source->nodeid;
	state->node=fuse_inode_ref(source->node);
	/* The path retains the LOOKUP reference; this description owns only its fh. */
	state->path=file_ref(source->path?:path);state->root=true;
	fo->userdata=state;fo->fs=filesystem_ref(path->fs);fo->parent=file_ref(path->parent);
	strlcpy(fo->name,path->name,sizeof(fo->name));
	fo->type=path->type;fo->mode=path->mode;fo->ino=path->ino;fo->rdev=path->rdev;
	if((r=fuse_open_node(fo,flags))){file_unref(fo);return r;}
	fo->f_mapping=&state->node->mapping;
	*out=fo;
	return 0;
}

static int fuse_empty(fuse_file*state,uint32_t opcode,const void*in,size_t size){
	fuse_out_header out;
	size_t used;
	int r=fuse_call(state->super,opcode,state->nodeid,in,size,NULL,0,&out,sizeof(out),&used);
	return r?r:(used==sizeof(out)?0:EPROTO);
}

static int fuse_release(fuse_file*state,uint32_t opcode,const void*in,size_t size){
	if(state->super->local)return fuse_background(state->super,opcode,state->nodeid,in,size);
	return fuse_empty(state,opcode,in,size);
}

static int fuse_mapping_release(fuse_inode*node,const fuse_mapping_file*mapping){
	fuse_release_in in={.fh=mapping->fh,.flags=mapping->flags};
	fuse_file state={.super=node->super,.nodeid=node->nodeid};
	if(node->super->local)
		return fuse_background(node->super,FUSE_RELEASE,node->nodeid,
			&in,sizeof(in));
	return fuse_empty(&state,FUSE_RELEASE,&in,sizeof(in));
}

static int fuse_mapping_open(fuse_inode*node){
	struct{fuse_out_header header;fuse_open_out body;}out;
	fuse_open_in in={.flags=O_RDONLY};
	fuse_mapping_file*mapping;
	size_t used;
	int r;
	if(!node)return EINVAL;
	mutex_lock_uninterruptible(&node->mapping_lock);
	if(node->mapping_file){
		mutex_unlock(&node->mapping_lock);
		return 0;
	}
	r=fuse_call(node->super,FUSE_OPEN,node->nodeid,&in,sizeof(in),NULL,0,
		&out,sizeof(out),&used);
	if(r){
		mutex_unlock(&node->mapping_lock);
		return r;
	}
	if(used!=sizeof(out)){
		fuse_mapping_file release={.fh=out.body.fh,.flags=in.flags};
		(void)fuse_mapping_release(node,&release);
		mutex_unlock(&node->mapping_lock);
		return EPROTO;
	}
	if(!(mapping=zalloc(sizeof(*mapping)))){
		fuse_mapping_file release={.fh=out.body.fh,.flags=in.flags};
		(void)fuse_mapping_release(node,&release);
		mutex_unlock(&node->mapping_lock);
		return ENOMEM;
	}
	mapping->fh=out.body.fh;
	mapping->flags=in.flags;
	node->mapping_file=mapping;
	mutex_unlock(&node->mapping_lock);
	return 0;
}

int fuse_inode_mapping_read(fuse_inode*node,uint64_t offset,void*buffer,
	size_t length){
	fuse_mapping_file snapshot;
	fuse_read_in in;
	uint8_t*out;
	size_t used,bytes;
	int r;
	if(!node||!buffer||!length||length>node->super->max_read)return EINVAL;
	if((r=fuse_mapping_open(node)))return r;
	mutex_lock_uninterruptible(&node->mapping_lock);
	if(!node->mapping_file){
		mutex_unlock(&node->mapping_lock);
		return EIO;
	}
	snapshot=*node->mapping_file;
	mutex_unlock(&node->mapping_lock);
	if(!(out=malloc(sizeof(fuse_out_header)+length)))return ENOMEM;
	in=(fuse_read_in){.fh=snapshot.fh,.offset=offset,.size=length,
		.flags=snapshot.flags};
	r=fuse_call(node->super,FUSE_READ,node->nodeid,&in,sizeof(in),NULL,0,
		out,sizeof(fuse_out_header)+length,&used);
	if(!r){
		if(used<sizeof(fuse_out_header)||used>sizeof(fuse_out_header)+length)
			r=EPROTO;
		else{
			bytes=used-sizeof(fuse_out_header);
			memcpy(buffer,out+sizeof(fuse_out_header),bytes);
			if(bytes<length)memzero((uint8_t*)buffer+bytes,length-bytes);
		}
	}
	free(out);
	return r;
}

void fuse_inode_mapping_close(fuse_inode*node){
	fuse_mapping_file*mapping;
	if(!node)return;
	mutex_lock_uninterruptible(&node->mapping_lock);
	mapping=node->mapping_file;
	node->mapping_file=NULL;
	mutex_unlock(&node->mapping_lock);
	if(!mapping)return;
	(void)fuse_mapping_release(node,mapping);
	free(mapping);
}

static int fuse_close(file*fo){
	fuse_file*state=fo->userdata;
	int r=0;
	if(!state)return 0;
	if(state->opened){
		fuse_release_in in={.fh=state->fh,.flags=state->flags};
		r=fuse_release(state,fo->type==FILE_FOLDER?FUSE_RELEASEDIR:FUSE_RELEASE,&in,sizeof(in));
	}
	if(state->lookup)fuse_lookup_put(state->lookup);
	else if(!state->root)(void)fuse_forget(state->super,state->nodeid);
	file_unref(state->path);
	fuse_inode_put(state->node);
	free(state->dir_buffer);
	free(state);
	fo->userdata=NULL;
	return r;
}

static int fuse_init_connection(fuse_super*super){
	struct{fuse_out_header header;fuse_init_out body;}out={0};
	struct{uint32_t major,minor,readahead,flags;}in={
		FUSE_KERNEL_VERSION,FUSE_KERNEL_MINOR_VERSION,FUSE_MAX_READ,
		FUSE_ASYNC_READ|FUSE_BIG_WRITES|FUSE_MAX_PAGES|FUSE_DO_READDIRPLUS};
	size_t used;
	int r;
	for(unsigned attempt=0;attempt<2;attempt++){
		r=fuse_call(super,FUSE_INIT,0,&in,sizeof(in),NULL,0,&out,sizeof(out),&used);
		if(r)return r;
		if(used<sizeof(out.header)+8)return EPROTO;
		if(out.body.major==FUSE_KERNEL_VERSION)break;
		if(out.body.major<FUSE_KERNEL_VERSION||attempt)return ENOTSUP;
	}
	if(out.body.minor<9||used<sizeof(out.header)+24)return ENOTSUP;
	super->minor=MIN(out.body.minor,FUSE_KERNEL_MINOR_VERSION);
	uint32_t features=out.body.flags&in.flags;
	if(super->minor<21)features&=~FUSE_DO_READDIRPLUS;
	__atomic_store_n(&super->features,features,__ATOMIC_RELEASE);
	super->max_write=MIN(out.body.max_write?:4096U,
		(uint32_t)(FUSE_MAX_REQUEST-sizeof(fuse_in_header)-sizeof(fuse_write_in)));
	super->max_pages=32;
	if(features&FUSE_MAX_PAGES){
		if(used<sizeof(out.header)+offsetof(fuse_init_out,map_alignment))return EPROTO;
		super->max_pages=MAX(1U,(unsigned)out.body.max_pages);
	}
	super->max_read=MIN(super->max_read,super->max_pages*(uint32_t)PAGE_SIZE);
	super->max_write=MIN(super->max_write,super->max_pages*(uint32_t)PAGE_SIZE);
	super->max_readahead=MIN(out.body.max_readahead,(uint32_t)FUSE_MAX_READ);
	return 0;
}

static int fuse_init_worker(void*data){
	fuse_super*super=data;
	super->init_error=fuse_init_connection(super);
	__atomic_store_n(&super->initialized,true,__ATOMIC_RELEASE);
	complete_all(&super->init_done);
	return 0;
}

int fuse_start_init(fuse_super*super){
	completion_init(&super->init_done,"fuse-init");
	if(!super->local)return fuse_init_worker(super);
	super->init_task=task_create_kernel_ex("fuse-init",fuse_init_worker,super,TASK_PRIORITY_DEFAULT,false);
	if(!super->init_task)return ENOMEM;
	int r=task_start(super->init_task);
	if(r){task_free(super->init_task);super->init_task=NULL;}
	return r;
}

int fuse_ensure_init(fuse_super*super){
	if(!__atomic_load_n(&super->initialized,__ATOMIC_ACQUIRE)){
		int r=wait_for_completion(&super->init_done);
		if(r)return r;
	}
	return __atomic_load_n(&super->init_error,__ATOMIC_ACQUIRE);
}

static void fuse_join_init(fuse_super*super){
	if(super->init_task){
		int code;
		(void)task_join(super->init_task,&code);
		super->init_task=NULL;
	}
}

static int fuse_mount(filesystem*fs,file*root){
	fuse_super*super=fs->userdata;
	fuse_file*state;
	bool created=!super;
	int r;
	if(created){
		if(!(super=zalloc(sizeof(*super))))return ENOMEM;
		super->fs=fs;
		super->next_unique=1;
		super->max_read=FUSE_MAX_READ;
		super->rootmode=S_IFDIR|0755;
		mutex_init(&super->lock,"fuse-super");
		if(!strcmp(fs->drv->name,"fuse"))r=fuse_dev_mount(fs,super);
		else r=(super->transport=virtio_fs_connect(fs->source_name))?0:ENODEV;
		if(r){free(super);return r;}
		if((r=fuse_start_init(super)))goto fail;
		fs->userdata=super;
	}
	super->fs=fs;
	if(super->local){
		char path[FILE_PATH_MAX];
		if(file_get_path(root,path,sizeof(path)))
			fuse_dev_set_mountpoint(super->transport,path);
	}
	if(!(state=zalloc(sizeof(*state)))){r=ENOMEM;goto fail;}
	state->super=super;
	state->nodeid=FUSE_ROOT_ID;
	state->root=true;
	if(!(state->node=fuse_inode_get(super,FUSE_ROOT_ID))){free(state);r=ENOMEM;goto fail;}
	root->userdata=state;
	root->type=FILE_FOLDER;
	root->mode=super->rootmode&07777;
	if(super->local){
		fuse_attr attr;
		if(created){
			attr=(fuse_attr){.ino=FUSE_ROOT_ID,.mode=super->rootmode,.uid=super->uid,.gid=super->gid,.nlink=2};
			r=fuse_apply(root,&attr,0,0,fuse_attr_version(super),false,false);
		}else{
			/* Crossing a mount reuses the root inode without issuing INIT RPCs. */
			fuse_inode_read(state->node,&attr,NULL,NULL);
			fuse_set_file_attrs(root,&attr);
			r=0;
		}
	}else r=fuse_refresh(root,NULL);
	if(!r&&root->type!=FILE_FOLDER)r=ENOTDIR;
	/* Mounting must not leave a daemon handle pinned to the mount table. */
	if(!r)return 0;
	fuse_inode_put(state->node);free(state);
	root->userdata=NULL;
fail:
	if(created){
		fs->userdata=NULL;
		if(super->transport->disconnect)super->transport->disconnect(super->transport);
		fuse_join_init(super);
		super->transport->put(super->transport);
		fs_node_index_destroy(&super->nodes);free(super);
	}
	return r;
}

static int fuse_umount(filesystem*fs){
	fuse_super*super=fs->userdata;
	fuse_out_header out;
	if(!super)return 0;
	if(!super->local&&__atomic_load_n(&super->initialized,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&super->init_error,__ATOMIC_ACQUIRE))
		(void)fuse_call(super,FUSE_DESTROY,0,NULL,0,NULL,0,&out,sizeof(out),NULL);
	if(super->transport->disconnect)super->transport->disconnect(super->transport);
	fuse_join_init(super);
	super->transport->put(super->transport);
	fs_node_index_destroy(&super->nodes);free(super);
	fs->userdata=NULL;
	return 0;
}

static void fuse_abort_fs(filesystem*fs){
	fuse_super*super=fs?fs->userdata:NULL;
	if(super&&super->transport->disconnect)
		super->transport->disconnect(super->transport);
}

static int fuse_child(file*parent,file**result,const char*name,file_flag flags,
	const fuse_entry_out*entry,const fuse_open_out*opened,uint64_t version
){
	fuse_file*source=parent->userdata,*state;
	file*child;
	int r;
	if(entry->entry_valid_nsec>=1000000000)return EPROTO;
	if(!entry->nodeid)return ENOENT;
	if(entry->nodeid==FUSE_ROOT_ID){r=EPROTO;goto fail;}
	if(!(child=file_new_child(parent,name,fuse_type(entry->attr.mode)))){
		r=ENOMEM;goto fail;
	}
	if(!(state=zalloc(sizeof(*state)))){
		file_unref(child);
		r=ENOMEM;goto fail;
	}
	state->super=source->super;
	state->nodeid=entry->nodeid;
	child->userdata=state;
	if(opened){
		state->fh=opened->fh;state->opened=true;state->created=true;
		state->flags=fuse_flags(flags);
	}
	if(!(state->node=fuse_inode_get(source->super,entry->nodeid))){file_unref(child);return ENOMEM;}
	if(!(state->lookup=fuse_lookup_new(source->super,entry->nodeid))){file_unref(child);return ENOMEM;}
	r=fuse_apply(child,&entry->attr,entry->attr_valid,entry->attr_valid_nsec,version,false,false);
	if(r){file_unref(child);return r;}
	if(entry->attr.mode&S_IFREG){
		child->f_mapping=&state->node->mapping;
	}
	uint64_t now=timer_read_milliseconds();
	child->cache_time=entry->entry_valid>(UINT64_MAX-now-1000)/1000?UINT64_MAX:
		now+entry->entry_valid*1000+entry->entry_valid_nsec/1000000;
	*result=child;
	return 0;
fail:
	if(opened){
		fuse_file state={.super=source->super,.nodeid=entry->nodeid};
		fuse_release_in in={.fh=opened->fh,.flags=fuse_flags(flags)};
		(void)fuse_empty(&state,FUSE_RELEASE,&in,sizeof(in));
	}
	if(entry->nodeid!=FUSE_ROOT_ID)(void)fuse_forget(source->super,entry->nodeid);
	return r;
}

static uint64_t fuse_entry_expiry(uint64_t seconds,uint32_t nsec){
	uint64_t now=timer_read_milliseconds();
	return seconds>(UINT64_MAX-now-1000)/1000?UINT64_MAX:
		now+seconds*1000+nsec/1000000;
}

static int fuse_open_cached(file*parent,file**out,const char*name,
	file_flag flags,uint64_t*negative_until){
	fuse_file*state=parent->userdata;
	struct{fuse_out_header header;fuse_entry_out body;}reply;
	size_t used;
	uint64_t version=fuse_attr_version(state->super);
	int r=fuse_call(state->super,FUSE_LOOKUP,state->nodeid,NULL,0,name,strlen(name)+1,
		&reply,sizeof(reply),&used);
	if(r==EPROTO)return fuse_bad_reply(state->super);
	if(r)return r;
	if(used!=sizeof(reply)){
		if(used>=sizeof(reply.header)+sizeof(reply.body.nodeid)&&reply.body.nodeid!=FUSE_ROOT_ID)
			(void)fuse_forget(state->super,reply.body.nodeid);
		return fuse_bad_reply(state->super);
	}
	if(!reply.body.nodeid){
		if(reply.body.entry_valid_nsec>=1000000000)
			return fuse_bad_reply(state->super);
		if(negative_until&&(reply.body.entry_valid||reply.body.entry_valid_nsec))
			*negative_until=fuse_entry_expiry(reply.body.entry_valid,
				reply.body.entry_valid_nsec);
		return ENOENT;
	}
	return fuse_child(parent,out,name,flags,&reply.body,NULL,version);
}

static int fuse_open(file*parent,file**out,const char*name,file_flag flags){
	return fuse_open_cached(parent,out,name,flags,NULL);
}

static int fuse_create(file*parent,file**out,const char*name,file_flag flags,mode_t mode){
	fuse_file*state=parent->userdata;
	struct{fuse_out_header header;fuse_entry_out entry;fuse_open_out open;}reply;
	fuse_create_in in={.flags=fuse_flags(flags)|O_CREAT|O_EXCL,.mode=S_IFREG|mode};
	fuse_mkdir_in dir={.mode=S_IFDIR|mode};
	bool directory=has_bit(flags,FILE_DIR);
	size_t used,expected=sizeof(reply)-(directory?sizeof(reply.open):0);
	int r=fuse_ensure_init(state->super);
	if(r)return r;
	uint64_t version=fuse_attr_version(state->super);
	size_t size=directory?(state->super->minor<12?4:sizeof(dir)):
		(state->super->minor<12?8:sizeof(in));
	r=fuse_call(state->super,directory?FUSE_MKDIR:FUSE_CREATE,state->nodeid,
		directory?(void*)&dir:(void*)&in,size,
		name,strlen(name)+1,&reply,sizeof(reply),&used);
	if(r==EPROTO)return fuse_bad_reply(state->super);
	if(r)return r;
	fuse_inode_invalidate(state->node);
	if(used!=expected){
		if(used>=sizeof(reply.header)+sizeof(reply.entry.nodeid)&&reply.entry.nodeid&&
			reply.entry.nodeid!=FUSE_ROOT_ID){
			if(!directory&&used>=sizeof(reply.header)+sizeof(reply.entry)+sizeof(reply.open.fh)){
				fuse_file release_state={.super=state->super,.nodeid=reply.entry.nodeid};
				fuse_release_in release={.fh=reply.open.fh,.flags=fuse_flags(flags)};
				(void)fuse_empty(&release_state,FUSE_RELEASE,&release,sizeof(release));
			}
			(void)fuse_forget(state->super,reply.entry.nodeid);
		}
		return fuse_bad_reply(state->super);
	}
	if(!reply.entry.nodeid||reply.entry.nodeid==FUSE_ROOT_ID||
		(directory?!S_ISDIR(reply.entry.attr.mode):!S_ISREG(reply.entry.attr.mode))){
		if(reply.entry.nodeid&&reply.entry.nodeid!=FUSE_ROOT_ID){
			if(!directory){
				fuse_file release_state={.super=state->super,.nodeid=reply.entry.nodeid};
				fuse_release_in release={.fh=reply.open.fh,.flags=fuse_flags(flags)};
				(void)fuse_empty(&release_state,FUSE_RELEASE,&release,sizeof(release));
			}
			(void)fuse_forget(state->super,reply.entry.nodeid);
		}
		return fuse_bad_reply(state->super);
	}
	return fuse_child(parent,out,name,flags,&reply.entry,directory?NULL:&reply.open,version);
}

static int fuse_remove(file*fo){
	fuse_file*state=fo->userdata,*parent=fo->parent?fo->parent->userdata:NULL;
	int r;
	if(!parent)return EBUSY;
	r=fuse_empty(parent,fo->type==FILE_FOLDER?FUSE_RMDIR:FUSE_UNLINK,fo->name,strlen(fo->name)+1);
	fuse_inode_invalidate(state->node);fuse_inode_invalidate(parent->node);
	return r;
}

static int fuse_rename(file*fo,file*folder,const char*name,file*other,unsigned flags){
	fuse_file*parent=fo->parent?fo->parent->userdata:NULL,*target=folder->userdata;
	fuse_rename2_in in={.newdir=target->nodeid,.flags=flags};
	fuse_out_header out;
	char names[FILE_NAME_MAX*2];
	size_t a=strlen(fo->name)+1,b=strlen(name)+1;
	int r;
	if(!parent)return EBUSY;
	if(a+b>sizeof(names))return ENAMETOOLONG;
	memcpy(names,fo->name,a);
	memcpy(names+a,name,b);
	r=fuse_call(parent->super,flags?FUSE_RENAME2:FUSE_RENAME,parent->nodeid,&in,
		flags?sizeof(in):sizeof(fuse_rename_in),names,a+b,&out,sizeof(out),NULL);
	fuse_inode_invalidate(parent->node);fuse_inode_invalidate(target->node);
	(void)other;
	if(flags&&r==ENOSYS)r=EINVAL;
	return r;
}

static int fuse_move(file*fo,file*folder){return fuse_rename(fo,folder,fo->name,NULL,0);}

static int fuse_read_chunk(
	file*fo,void*buffer,size_t count,size_t*done,off_t*pos
){
	fuse_file*state=fo->userdata;
	size_t amount=MIN(count,(size_t)state->super->max_read),used;
	fuse_read_in in={
		.fh=state->fh,.offset=file_io_offset(fo,pos),
		.size=amount,.flags=fuse_flags(fo->flags)
	};
	uint8_t*out;
	int r;
	*done=0;
	if(!(out=malloc(sizeof(fuse_out_header)+amount)))return ENOMEM;
	r=fuse_call(state->super,FUSE_READ,state->nodeid,&in,sizeof(in),NULL,0,
		out,sizeof(fuse_out_header)+amount,&used);
	if(!r){
		*done=used-sizeof(fuse_out_header);
		memcpy(buffer,out+sizeof(fuse_out_header),*done);
		file_io_advance(fo,pos,*done);
	}
	free(out);
	return r;
}

static int fuse_write_chunk(
	file*fo,const void*buffer,size_t count,size_t*done,off_t*pos
){
	fuse_file*state=fo->userdata;
	size_t amount=MIN(count,(size_t)state->super->max_write),used;
	fuse_write_in in={
		.fh=state->fh,.offset=file_io_offset(fo,pos),
		.size=amount,.flags=fuse_flags(fo->flags)
	};
	uint64_t end=(uint64_t)in.offset;
	struct{fuse_out_header header;fuse_write_out body;}out;
	int r;
	*done=0;
	fuse_inode_change(state->node,true);
	r=fuse_call(state->super,FUSE_WRITE,state->nodeid,&in,sizeof(in),buffer,amount,&out,sizeof(out),&used);
	if(!r){
		if(used!=sizeof(out)||out.body.size>amount)r=EPROTO;
		else{
			*done=out.body.size;
			end+=(uint64_t)*done;
			file_io_advance(fo,pos,*done);
			fuse_inode_publish_write(state->node,end);
			filemap_write_end_range(fo->f_mapping,(uint64_t)in.offset,end);
		}
	}
	fuse_inode_change(state->node,false);
	return r;
}

static int fuse_read(
	file*fo,void*buffer,size_t count,size_t*done,off_t*pos
){
	fuse_file*state=fo->userdata;
	int r=0;
	*done=0;
	while(*done<count){
		size_t used=0,amount=MIN(count-*done,(size_t)state->super->max_read);
		r=fuse_read_chunk(fo,(char*)buffer+*done,amount,&used,pos);
		*done+=used;
		if(r||used<amount)break;
	}
	return *done?0:r;
}

static int fuse_write(
	file*fo,const void*buffer,size_t count,size_t*done,off_t*pos
){
	fuse_file*state=fo->userdata;
	int r=0;
	*done=0;
	if(!count)return 0;
	while(!r&&*done<count){
		size_t used=0,amount=MIN(count-*done,(size_t)state->super->max_write);
		r=fuse_write_chunk(fo,(const char*)buffer+*done,amount,&used,pos);
		*done+=used;
		if(r||used<amount)break;
	}
	return *done?0:r;
}

static int fuse_fill_dir(file*fo){
	fuse_file*state=fo->userdata;
	fuse_read_in in={.offset=state->dir_offset,.flags=O_RDONLY};
	bool plus;
	size_t used;
	int r;
	if(!state->opened&&(r=fuse_open_node(fo,FILE_READ)))return r;
	plus=__atomic_load_n(&state->super->features,__ATOMIC_ACQUIRE)&FUSE_DO_READDIRPLUS;
	in.fh=state->fh;
	in.size=MIN(8192U,state->super->max_read);
	if(!state->dir_buffer&&!(state->dir_buffer=malloc(8192+sizeof(fuse_out_header))))return ENOMEM;
	r=fuse_call(state->super,plus?FUSE_READDIRPLUS:FUSE_READDIR,state->nodeid,
		&in,sizeof(in),NULL,0,state->dir_buffer,in.size+sizeof(fuse_out_header),&used);
	if(r==EPROTO)return fuse_bad_reply(state->super);
	if(r==ENOSYS&&plus){
		__atomic_fetch_and(&state->super->features,~FUSE_DO_READDIRPLUS,__ATOMIC_ACQ_REL);
		return fuse_fill_dir(fo);
	}
	if(r)return r;
	state->dir_used=used;
	state->dir_plus=plus;
	state->dir_pos=sizeof(fuse_out_header);
	/* Balance every PLUS lookup, including entries the caller never consumes. */
	if(plus){
		for(size_t pos=sizeof(fuse_out_header);pos<used;){
			fuse_direntplus*entry=(void*)(state->dir_buffer+pos);
			if(used-pos<FUSE_NAME_OFFSET_DIRENTPLUS)return fuse_bad_reply(state->super);
			if(!entry->dirent.namelen||entry->dirent.namelen>=FILE_NAME_MAX||
				FUSE_DIRENTPLUS_SIZE(entry)>used-pos){
				if(entry->entry_out.nodeid&&entry->entry_out.nodeid!=FUSE_ROOT_ID)
					(void)fuse_forget(state->super,entry->entry_out.nodeid);
				return fuse_bad_reply(state->super);
			}
			if(entry->entry_out.nodeid&&!(entry->dirent.namelen==1&&entry->dirent.name[0]=='.')&&
				!(entry->dirent.namelen==2&&!memcmp(entry->dirent.name,"..",2)))
				(void)fuse_forget(state->super,entry->entry_out.nodeid);
			pos+=FUSE_DIRENTPLUS_SIZE(entry);
		}
	}
	return used==sizeof(fuse_out_header)?ENOENT:0;
}

static int fuse_readdir(file*fo,size_t index,char*name,size_t capacity,file_dirent_info*info){
	fuse_file*state=fo->userdata;
	if(index==0||index<state->dir_index){
		state->dir_index=0;state->dir_offset=0;state->dir_pos=state->dir_used=0;
	}
	while(state->dir_index<=index){
		bool plus=state->dir_plus;
		fuse_dirent*entry;
		size_t size,prefix=plus?sizeof(fuse_entry_out):0;
		int r;
		if(state->dir_pos>=state->dir_used){
			if((r=fuse_fill_dir(fo)))return r;
			plus=state->dir_plus;
			prefix=plus?sizeof(fuse_entry_out):0;
		}
		if(state->dir_used-state->dir_pos<prefix+FUSE_NAME_OFFSET)return EPROTO;
		entry=(void*)(state->dir_buffer+state->dir_pos+prefix);
		if(!entry->namelen||entry->namelen>=capacity||entry->namelen>=FILE_NAME_MAX)return EPROTO;
		size=prefix+FUSE_DIRENT_SIZE(entry);
		if(size>state->dir_used-state->dir_pos||entry->off==state->dir_offset)return EPROTO;
		if(memchr(entry->name,'/',entry->namelen)||memchr(entry->name,0,entry->namelen))return EPROTO;
		memcpy(name,entry->name,entry->namelen);name[entry->namelen]=0;
		info->ino=entry->ino;
		switch(entry->type){
			case FILE_DT_FIFO:case FILE_DT_CHR:case FILE_DT_DIR:case FILE_DT_BLK:
			case FILE_DT_REG:case FILE_DT_LNK:case FILE_DT_SOCK:info->type=entry->type;break;
			default:info->type=FILE_DT_UNKNOWN;break;
		}
		state->dir_offset=entry->off;
		state->dir_pos+=size;
		state->dir_index++;
	}
	return 0;
}

static int fuse_setattr(file*fo,fuse_setattr_in*in,bool mapping_locked){
	fuse_file*state=fo->userdata;
	struct{fuse_out_header header;fuse_attr_out body;}out;
	size_t used;
	int r;
	if(state->opened){in->valid|=FATTR_FH;in->fh=state->fh;}
	fuse_inode_change(state->node,true);
	uint64_t version=fuse_attr_version(state->super);
	r=fuse_call(state->super,FUSE_SETATTR,state->nodeid,in,sizeof(*in),NULL,0,&out,sizeof(out),&used);
	if(!r){
		if(used!=sizeof(out))r=EPROTO;
		else r=fuse_apply(fo,&out.body.attr,out.body.attr_valid,out.body.attr_valid_nsec,version,true,mapping_locked);
	}
	fuse_inode_change(state->node,false);
	return r;
}

static int fuse_truncate(file*fo,uint64_t size){
	fuse_setattr_in in={.valid=FATTR_SIZE,.size=size};
	fuse_file*state=fo->userdata;
	task*t=task_current();
	int r=0;
	if(t&&t->mm&&t->euid)fuse_inode_invalidate(state->node);
	if(!r)r=fuse_setattr(fo,&in,true);
	if(!r)fo->mapping_truncate_done=true;
	return r;
}

static int fuse_get_size(file*fo,size_t*out){
	fuse_attr attr;
	int r=fuse_refresh(fo,&attr);
	if(!r)*out=MIN(attr.size,(uint64_t)SIZE_MAX);
	return r;
}

static int fuse_get_size64(file*fo,uint64_t*out){
	fuse_attr attr;
	int r=fuse_refresh(fo,&attr);
	if(!r)*out=attr.size;
	return r;
}

static int fuse_get_times(file*fo,file_times*out){
	fuse_attr attr;
	int r=fuse_refresh(fo,&attr);
	if(!r)*out=(file_times){.access=attr.atime,.access_nsec=attr.atimensec,
		.modify=attr.mtime,.modify_nsec=attr.mtimensec,
		.change=attr.ctime,.change_nsec=attr.ctimensec};
	return r;
}

static int fuse_get_perm(file*fo,file_perm*out){
	fuse_attr attr;
	int r=fuse_refresh(fo,&attr);
	if(!r)*out=(file_perm){.uid=attr.uid,.gid=attr.gid,.mode=attr.mode&07777,.owned=true};
	return r;
}

static int fuse_permission(file*fo,const perm_cred*cred,uint32_t want){
	fuse_file*state=fo->userdata;
	fuse_super*super=state->super;
	file_perm perm;
	int r;
	if((r=fuse_accessible(super)))return r;
	if(super->local&&!super->allow_other&&(cred->uid!=super->uid||cred->gid!=super->gid))return EACCES;
	if(super->local&&!super->default_permissions){
		if((want&PERM_RUN)&&fo->type==FILE_NORMAL){
			fuse_inode_invalidate(state->node);
			if((r=fuse_get_perm(fo,&perm)))return r;
			if(!(perm.mode&0111))return EACCES;
		}
		if((want&(PERM_ACCESS|PERM_CHDIR))&&!__atomic_load_n(&super->no_access,__ATOMIC_ACQUIRE)){
			fuse_access_in in={.mask=want&(PERM_READ|PERM_WRITE|PERM_EXEC)};
			r=fuse_empty(state,FUSE_ACCESS,&in,sizeof(in));
			if(r!=ENOSYS)return r;
			__atomic_store_n(&super->no_access,true,__ATOMIC_RELEASE);
		}
		return 0;
	}
	if((r=fuse_get_perm(fo,&perm)))return r;
	return perm_check(cred,perm.uid,perm.gid,perm.mode,NULL,want&~(PERM_ACCESS|PERM_CHDIR));
}

static int fuse_set_perm(file*fo,unsigned what,const file_perm*perm){
	fuse_setattr_in in={0};
	if(what&FILE_PERM_ACL)return ENOTSUP;
	if(what&FILE_PERM_MODE)in.valid|=FATTR_MODE,in.mode=perm->mode;
	if(what&FILE_PERM_OWNER)in.valid|=FATTR_UID,in.uid=perm->uid;
	if(what&FILE_PERM_GROUP)in.valid|=FATTR_GID,in.gid=perm->gid;
	return fuse_setattr(fo,&in,false);
}

static int fuse_get_metadata(file*fo,file_metadata*out){
	fuse_attr attr;
	int r=fuse_refresh(fo,&attr);
	if(r)return r;
	out->fields=FILE_METADATA_MODE|FILE_METADATA_ACCESS|FILE_METADATA_MODIFY|FILE_METADATA_ALLOCATION;
	out->settable=out->fields&~FILE_METADATA_ALLOCATION;
	out->mode=attr.mode&07777;
	out->allocated_size=attr.blocks*512;
	return fuse_get_times(fo,&out->times);
}

static int fuse_set_metadata(file*fo,const file_metadata*metadata){
	fuse_setattr_in in={0};
	file_perm_change*change;
	if(metadata->fields&FILE_METADATA_MODE)in.valid|=FATTR_MODE,in.mode=metadata->mode;
	if(metadata->fields&FILE_METADATA_ACCESS){
		in.valid|=FATTR_ATIME;in.atime=metadata->times.access;in.atimensec=metadata->times.access_nsec;
	}
	if(metadata->fields&FILE_METADATA_MODIFY){
		in.valid|=FATTR_MTIME;in.mtime=metadata->times.modify;in.mtimensec=metadata->times.modify_nsec;
	}
	if(!(change=file_perm_change_begin(fo)))return ENOMEM;
	int r=fuse_setattr(fo,&in,false);
	file_perm_change_end(change);
	return r;
}

static mutex*fuse_perm_mutex(file*fo){
	fuse_file*state=fo->userdata;
	return &state->node->change;
}

static int fuse_flush(file*fo){
	fuse_file*state=fo->userdata;
	fuse_flush_in in={.fh=state->fh};
	int r;
	if(!state->opened||fo->type!=FILE_NORMAL)return 0;
	r=fuse_empty(state,FUSE_FLUSH,&in,sizeof(in));
	return r==ENOSYS?0:r;
}

static int fuse_sync(file*fo,off_t start,off_t end,bool datasync){
	fuse_file*state=fo->userdata;
	fuse_fsync_in in={.fh=state->fh,.fsync_flags=datasync?1U:0U};
	int r;
	(void)start;(void)end;
	if(!state->opened)return 0;
	r=fuse_empty(state,fo->type==FILE_FOLDER?FUSE_FSYNCDIR:FUSE_FSYNC,&in,sizeof(in));
	return r==ENOSYS?0:r;
}

static int fuse_readlink(file*fo,char*target,size_t capacity,size_t*done){
	fuse_file*state=fo->userdata;
	uint8_t*out=malloc(sizeof(fuse_out_header)+PATH_MAX);
	size_t used;
	int r;
	*done=0;
	if(!out)return ENOMEM;
	r=fuse_call(state->super,FUSE_READLINK,state->nodeid,NULL,0,NULL,0,
		out,sizeof(fuse_out_header)+PATH_MAX,&used);
	if(!r){
		*done=used-sizeof(fuse_out_header);
		*done=MIN(*done,capacity);
		memcpy(target,out+sizeof(fuse_out_header),*done);
	}
	free(out);
	return r;
}

static int fuse_statfs(filesystem*fs,struct statfs*st){
	struct{fuse_out_header header;fuse_statfs_out body;}out;
	size_t used;
	int r=fuse_call(fs->userdata,FUSE_STATFS,FUSE_ROOT_ID,NULL,0,NULL,0,&out,sizeof(out),&used);
	if(r)return r;
	if(used!=sizeof(out))return EPROTO;
	*st=(struct statfs){.f_type=FUSE_SUPER_MAGIC,.f_bsize=out.body.st.bsize?:4096,
		.f_frsize=out.body.st.frsize?:4096,.f_blocks=out.body.st.blocks,.f_bfree=out.body.st.bfree,
		.f_bavail=out.body.st.bavail,.f_files=out.body.st.files,.f_ffree=out.body.st.ffree,
		.f_namelen=out.body.st.namelen?:255};
	return 0;
}

#define FUSE_DRIVER_OPS \
	.fs_inode_get=fuse_cache_get,.fs_inode_put=fuse_cache_put,.fs_inode_number=fuse_inode_number,\
	.fs_open_inode=fuse_open_inode,.fs_d_revalidate=fuse_d_revalidate,\
	.sign=FUSE_SUPER_MAGIC,.fs_mount=fuse_mount,.fs_umount=fuse_umount,.fs_abort=fuse_abort_fs,\
	.fs_open=fuse_open,.fs_open_cached=fuse_open_cached,.fs_open_file=fuse_open_file,\
	.fs_close=fuse_close,.fs_create=fuse_create,\
	.fs_remove=fuse_remove,.fs_rename=fuse_rename,.fs_move=fuse_move,\
	.fs_read=fuse_read,.fs_write=fuse_write,.fs_readdir=fuse_readdir,\
	.fs_truncate=fuse_truncate,.fs_get_size=fuse_get_size,.fs_get_size64=fuse_get_size64,.fs_get_times=fuse_get_times,\
	.fs_get_perm=fuse_get_perm,.fs_set_perm=fuse_set_perm,.fs_permission=fuse_permission,.fs_perm_mutex=fuse_perm_mutex,\
	.fs_get_metadata=fuse_get_metadata,.fs_set_metadata=fuse_set_metadata,\
	.fs_readlink=fuse_readlink,.fs_statfs=fuse_statfs,.fs_flush=fuse_flush,.fs_fsync=fuse_sync

static fs_driver fuse_driver={.name="fuse",FUSE_DRIVER_OPS};
static fs_driver virtio_fs_driver={.name="virtio-fs",FUSE_DRIVER_OPS};
REGISTER_FILESYSTEM_DRIVER(fuse_driver);
REGISTER_FILESYSTEM_DRIVER(virtio_fs_driver);
