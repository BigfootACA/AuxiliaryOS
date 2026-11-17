/* SPDX-License-Identifier: GPL-2.0-or-later */
#include"cache-private.h"
#include<kernel/fs/dcache.h>
#include<kernel/time/timer.h>
#include<sys/stat.h>
#include<stdlib.h>

typedef struct fuse_cached_inode{
	fuse_super*super;
	fuse_inode*node;
	fuse_lookup_ref*lookup;
	uint64_t nodeid;
}fuse_cached_inode;

fuse_lookup_ref*fuse_lookup_new(fuse_super*super,uint64_t nodeid){
	fuse_lookup_ref*ref=zalloc(sizeof(*ref));
	if(ref){ref->super=super;ref->nodeid=nodeid;ref->refs=1;}
	return ref;
}

static fuse_lookup_ref*fuse_lookup_get(fuse_lookup_ref*ref){
	if(ref)__atomic_add_fetch(&ref->refs,1,__ATOMIC_RELAXED);
	return ref;
}

void fuse_lookup_put(fuse_lookup_ref*ref){
	if(!ref||__atomic_sub_fetch(&ref->refs,1,__ATOMIC_ACQ_REL))return;
	fuse_forget_in in={.nlookup=1};
	(void)fuse_no_reply(ref->super,FUSE_FORGET,ref->nodeid,&in,sizeof(in));
	free(ref);
}

uint64_t fuse_inode_number(file*fo){
	fuse_file*state=fo->userdata;
	return state->nodeid;
}

void*fuse_cache_get(file*fo){
	fuse_file*state=fo->userdata;
	if(state->path)state=state->path->userdata;
	fuse_cached_inode*cached=zalloc(sizeof(*cached));
	if(!cached)return NULL;
	cached->super=state->super;cached->nodeid=state->nodeid;
	cached->node=fuse_inode_ref(state->node);
	cached->lookup=fuse_lookup_get(state->lookup);
	return cached;
}

void fuse_cache_put(void*data){
	fuse_cached_inode*cached=data;
	fuse_lookup_put(cached->lookup);
	fuse_inode_put(cached->node);
	free(cached);
}

bool fuse_d_revalidate(file*parent,struct inode*node,uint64_t time){
	(void)node;
	fuse_file*state=parent->userdata;
	return !fuse_accessible(state->super)&&time&&timer_read_milliseconds()<time;
}

int fuse_open_inode(file*parent,file**out,const char*name,struct inode*node,file_flag flags){
	(void)flags;
	fuse_cached_inode*cached=node->i_private;
	fuse_attr attr;
	file*fo=file_new_child(parent,name,FILE_NORMAL);
	if(!fo)return ENOMEM;
	fuse_file*state=zalloc(sizeof(*state));
	if(!state){file_unref(fo);return ENOMEM;}
	state->super=cached->super;state->nodeid=cached->nodeid;
	state->node=fuse_inode_ref(cached->node);
	state->lookup=fuse_lookup_get(cached->lookup);
	state->root=!state->lookup;
	fo->userdata=state;
	int r=fuse_refresh(fo,&attr);
	if(r){file_unref(fo);return r;}
	if(S_ISREG(attr.mode))fo->f_mapping=&cached->node->mapping;
	*out=fo;
	return 0;
}

void fuse_cache_invalidate(fuse_super*super){
	uintn_t flags=spinlock_lock_irqsave(&super->attr_lock);
	uint64_t version=super->invalidate_version=++super->attr_version;
	for(size_t i=0;i<super->nodes.table.nbuckets;i++)
		for(list*l=super->nodes.table.buckets[i];l;l=list_next(l)){
			container_val(entry,l,fs_node_entry,hash);
			fuse_inode*node=entry->value;
			node->until=0;node->version=version;
		}
	/* Mark old names unusable before new attribute queries can start. */
	size_t count=dcache_invalidate_begin(super->fs);
	spinlock_unlock_irqrestore(&super->attr_lock,flags);
	shrink_dcache_sb(super->fs,count);
}

void fuse_cache_invalidate_inode(fuse_super*super,uint64_t nodeid,
	int64_t offset,int64_t length
){
	uintn_t flags=spinlock_lock_irqsave(&super->attr_lock);
	fuse_inode*node=fs_node_find(&super->nodes,nodeid);
	if(node)node->refs++;
	spinlock_unlock_irqrestore(&super->attr_lock,flags);
	fuse_cache_invalidate(super);
	if(!node)return;
	if(offset>=0){
		uint64_t start=(uint64_t)offset,end;
		if(length<=0||(uint64_t)length>UINT64_MAX-start)end=UINT64_MAX;
		else end=start+(uint64_t)length;
		(void)filemap_invalidate_range(&node->mapping,start,end);
	}
	fuse_inode_put(node);
}
