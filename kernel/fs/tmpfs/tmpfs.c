/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * In memory filesystem
 *
 * The tree lives entirely in tmpfs_node objects; file contents are whole
 * pages from the buddy allocator held in a per node array indexed by page
 * number, so a file is never copied when it grows and a page can be handed
 * straight to fs_map without an intermediate buffer.
 *
 * Nodes are reference counted because the core has no dentry cache: several
 * open handles for one path each hold their own file object, and all of them
 * point at the same node.
 *
 */

#define TAG "tmpfs"
#include<assert.h>
#include<errno.h>
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<list.h>
#include<hashmap.h>
#include<kernel/log.h>
#include<kernel/kernel.h>
#include<kernel/memory.h>
#include<kernel/spinlock.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/page.h>
#include<kernel/filesystem.h>

typedef struct tmpfs_node tmpfs_node;
struct tmpfs_node{
	// linkage in the parent's children list, which fixes readdir order
	list node;
	// linkage in the parent's name hash, when it has one
	list hnode;
	tmpfs_node*parent;
	char name[FILE_NAME_MAX];
	file_type type;
	mode_t mode;
	dev_t rdev;
	uint64_t ino;
	// how many file handles and children point at this node
	int refcnt;
	// FILE_NORMAL: length in bytes, and the pages holding it
	size_t size;
	page**pages;
	// FILE_SYMLINK: zero terminated target, size excludes the terminator
	char*target;
	// how many slots the pages array has, not how many are populated
	size_t page_slots;
	/*
	 * FILE_FOLDER: children, in creation order for readdir, plus a hash on
	 * the name for lookup. The hash is only built once a directory is big
	 * enough for a linear scan to be worth avoiding, so the common small
	 * directory costs nothing at all.
	 */
	list*children;
	size_t child_count;
	hashmap by_name;
	/*
	 * Where the last readdir stopped. fs_readdir is indexed rather than
	 * given a cursor, so every call would otherwise walk from the head and
	 * enumerating a directory would be quadratic. Callers go through the
	 * indices in order, so remembering the last one makes it linear.
	 */
	size_t iter_index;
	list*iter_at;
};

/*
 * Below this a linear scan over the children list beats hashing the name,
 * and the bucket array would be most of the memory the directory uses.
 */
#define TMPFS_HASH_MIN 8

typedef struct tmpfs_super{
	tmpfs_node*root;
	spinlock lock;
	uint64_t next_ino;
	size_t nodes;
	size_t bytes;
}tmpfs_super;

static tmpfs_node*node_ref(tmpfs_node*n){
	if(likely(n))n->refcnt++;
	return n;
}

static void node_unref(tmpfs_node*n);
static void dir_del(tmpfs_node*dir,tmpfs_node*n);

static void node_free(tmpfs_node*n){
	size_t i;
	list*l,*x;
	if(unlikely(!n))return;
	/*
	 * A directory owns a reference on each child, so releasing it has to
	 * release them too. Without this, unmounting a filesystem freed only
	 * its root and leaked the entire tree below, leaving every child with
	 * a dangling parent pointer.
	 */
	if((l=list_first(n->children)))do{
		x=list_next(l);
		container_val(c,l,tmpfs_node,node);
		dir_del(n,c);
		c->parent=NULL;
		node_unref(c);
	}while((l=x));
	hashmap_free(&n->by_name);
	if(n->pages){
		for(i=0;i<n->page_slots;i++)
			if(n->pages[i])free_page(n->pages[i]);
		free(n->pages);
	}
	if(n->target)free(n->target);
	free(n);
}

static void node_unref(tmpfs_node*n){
	if(unlikely(!n))return;
	if(--n->refcnt>0)return;
	node_free(n);
}

static tmpfs_node*node_new(
	const char*name,file_type type,mode_t mode,uint64_t ino
){
	tmpfs_node*n;
	if(unlikely(!(n=zalloc(sizeof(tmpfs_node)))))EPRET(ENOMEM);
	strlcpy(n->name,name?:"",sizeof(n->name));
	n->type=type;
	n->mode=mode;
	n->ino=ino;
	n->refcnt=1;
	return n;
}

/*
 * Every directory mutation invalidates the readdir cursor: the position of
 * an index in the list is only stable while the list is.
 */
static void dir_iter_reset(tmpfs_node*dir){
	dir->iter_index=0;
	dir->iter_at=NULL;
}

// build the name hash and fill it, or leave the directory on linear scan
static void dir_hash_build(tmpfs_node*dir){
	list*l;
	if(dir->by_name.buckets)return;
	if(hashmap_init(&dir->by_name,dir->child_count*2)!=0)return;
	if((l=list_first(dir->children)))do{
		container_val(c,l,tmpfs_node,node);
		hashmap_add(&dir->by_name,&c->hnode,hash_string(c->name));
	}while((l=list_next(l)));
}

// re-hash into a bigger bucket array, dropping back to linear scan on failure
static void dir_hash_grow(tmpfs_node*dir){
	list**old=NULL,*l,*n;
	size_t nold=0,b;
	if(hashmap_grow(&dir->by_name,&old,&nold)!=0)return;
	for(b=0;b<nold;b++){
		l=old[b];
		while(l){
			n=list_next(l);
			container_val(c,l,tmpfs_node,hnode);
			l->prev=l->next=NULL;
			hashmap_add(&dir->by_name,&c->hnode,hash_string(c->name));
			l=n;
		}
	}
	free(old);
}

static void dir_add(tmpfs_node*dir,tmpfs_node*n){
	list_obj_add(&dir->children,&n->node);
	dir->child_count++;
	dir_iter_reset(dir);
	if(dir->by_name.buckets){
		hashmap_add(&dir->by_name,&n->hnode,hash_string(n->name));
		if(hashmap_should_grow(&dir->by_name))dir_hash_grow(dir);
	}else if(dir->child_count>=TMPFS_HASH_MIN)dir_hash_build(dir);
}

static void dir_del(tmpfs_node*dir,tmpfs_node*n){
	list_obj_strip(&dir->children,&n->node);
	if(dir->child_count>0)dir->child_count--;
	dir_iter_reset(dir);
	if(dir->by_name.buckets)
		hashmap_del(&dir->by_name,&n->hnode,hash_string(n->name));
}

static tmpfs_node*node_lookup(tmpfs_node*dir,const char*name){
	list*l;
	if(unlikely(!dir||dir->type!=FILE_FOLDER))return NULL;
	// a directory big enough to have a hash is looked up through it
	if(dir->by_name.buckets){
		for(
			l=hashmap_bucket(&dir->by_name,hash_string(name));
			l;l=list_next(l)
		){
			container_val(c,l,tmpfs_node,hnode);
			if(strncmp(c->name,name,sizeof(c->name))!=0)continue;
			return c;
		}
		return NULL;
	}
	if((l=list_first(dir->children)))do{
		container_val(c,l,tmpfs_node,node);
		if(strncmp(c->name,name,sizeof(c->name))!=0)continue;
		return c;
	}while((l=list_next(l)));
	return NULL;
}

// grow the page array so that index is addressable, super lock must be held
static int ensure_slots(tmpfs_node*n,size_t index){
	size_t want,i;
	page**np;
	if(index<n->page_slots)return 0;
	// grow generously, a file that grows once usually grows again
	want=n->page_slots?n->page_slots*2:8;
	while(want<=index)want*=2;
	if(unlikely(!(np=zalloc(want*sizeof(page*)))))RET(ENOMEM);
	for(i=0;i<n->page_slots;i++)np[i]=n->pages[i];
	if(n->pages)free(n->pages);
	n->pages=np;
	n->page_slots=want;
	return 0;
}

// the page holding byte offset off, allocating it when asked
static page*node_page(tmpfs_node*n,size_t off,bool create){
	size_t index=off/PAGE_SIZE;
	page*p;
	if(index<n->page_slots&&n->pages[index])return n->pages[index];
	if(!create)return NULL;
	if(unlikely(ensure_slots(n,index)!=0))return NULL;
	if(unlikely(!(p=alloc_page())))return NULL;
	// a fresh page must read as zeroes, it is a hole being filled in
	memzero(page_to_virt(p),PAGE_SIZE);
	n->pages[index]=p;
	return p;
}

static void node_truncate(tmpfs_super*sb,tmpfs_node*n,size_t size){
	size_t i,first;
	// drop every page that is now entirely past the end
	first=round_up(size,PAGE_SIZE)/PAGE_SIZE;
	for(i=first;i<n->page_slots;i++){
		if(!n->pages[i])continue;
		free_page(n->pages[i]);
		n->pages[i]=NULL;
	}
	// zero the tail of the last surviving page so a regrow reads as zeroes
	if(size%PAGE_SIZE&&size/PAGE_SIZE<n->page_slots){
		page*p=n->pages[size/PAGE_SIZE];
		if(p)memzero(page_to_virt(p)+(size%PAGE_SIZE),PAGE_SIZE-(size%PAGE_SIZE));
	}
	if(sb){
		if(sb->bytes>=n->size)sb->bytes-=n->size;
		sb->bytes+=size;
	}
	n->size=size;
}

static tmpfs_super*file_super(file*fo){
	if(unlikely(!fo||!fo->fs))return NULL;
	return fo->fs->userdata;
}

static tmpfs_node*file_node(file*fo){
	if(unlikely(!fo))return NULL;
	return fo->userdata;
}

// attach a node to a file handle, taking a reference for it
static void attach(file*fo,tmpfs_node*n){
	// the caller holds sb->lock, or a reference of its own
	fo->userdata=node_ref(n);
	fo->type=n->type;
	fo->mode=n->mode;
	fo->rdev=n->rdev;
	fo->ino=n->ino;
}

static int tmpfs_mount(filesystem*fs,file*root){
	tmpfs_super*sb;
	if(unlikely(!fs||!root))RET(EINVAL);
	if(!(sb=fs->userdata)){
		// first mount of this filesystem, build its root directory
		if(unlikely(!(sb=zalloc(sizeof(tmpfs_super)))))RET(ENOMEM);
		sb->lock=(spinlock)spinlock_initiator;
		if(unlikely(!(sb->root=node_new("",FILE_FOLDER,
			S_IRWXU|S_IRGRP|S_IXGRP|S_IROTH|S_IXOTH,1
		)))){
			free(sb);
			RET(ENOMEM);
		}
		sb->next_ino=2;
		sb->nodes=1;
		fs->userdata=sb;
	}
	attach(root,sb->root);
	return 0;
}

static int tmpfs_umount(filesystem*fs){
	tmpfs_super*sb;
	if(unlikely(!fs||!(sb=fs->userdata)))RET(EINVAL);
	fs->userdata=NULL;
	// the tree itself is released as the last handles drop their nodes
	node_unref(sb->root);
	free(sb);
	return 0;
}

static int tmpfs_open(file*parent,file**out,const char*name,file_flag flag){
	file*fo;
	tmpfs_node*dir,*n;
	tmpfs_super*sb=file_super(parent);
	(void)flag;
	if(unlikely(!parent||!out||!name))RET(EINVAL);
	if(unlikely(!sb||!(dir=file_node(parent))))RET(EBADF);
	spinlock_lock(&sb->lock);
	/*
	 * Reference it before dropping the lock. A concurrent remove in that
	 * window would otherwise drop the last reference and free the node
	 * before attach() got to increment it.
	 */
	if((n=node_lookup(dir,name)))node_ref(n);
	spinlock_unlock(&sb->lock);
	if(unlikely(!n))RET(ENOENT);
	if(unlikely(!(fo=file_new_child(parent,name,n->type)))){
		node_unref(n);
		RET(ENOMEM);
	}
	attach(fo,n);
	// attach took its own reference, release the lookup's
	node_unref(n);
	*out=fo;
	return 0;
}

static int tmpfs_create_typed(
	file*parent,file**out,const char*name,
	file_type type,mode_t mode,dev_t rdev,const char*target
){
	file*fo;
	tmpfs_node*dir,*n;
	tmpfs_super*sb=file_super(parent);
	if(unlikely(!parent||!out||!name||!name[0]))RET(EINVAL);
	if(unlikely(!sb||!(dir=file_node(parent))))RET(EBADF);
	if(unlikely(dir->type!=FILE_FOLDER))RET(ENOTDIR);
	spinlock_lock(&sb->lock);
	if(unlikely(node_lookup(dir,name))){
		spinlock_unlock(&sb->lock);
		RET(EEXIST);
	}
	if(unlikely(!(n=node_new(name,type,mode,sb->next_ino++)))){
		spinlock_unlock(&sb->lock);
		RET(ENOMEM);
	}
	if(unlikely(sb->next_ino==0))sb->next_ino=2;
	n->rdev=rdev;
	if(target){
		if(unlikely(!(n->target=strdup(target)))){
			node_unref(n);
			spinlock_unlock(&sb->lock);
			RET(ENOMEM);
		}
		n->size=strlen(target);
		sb->bytes+=n->size;
	}
	// the parent's children list owns the reference node_new created
	n->parent=dir;
	dir_add(dir,n);
	sb->nodes++;
	// hold it across the unlock, same race as in tmpfs_open
	node_ref(n);
	spinlock_unlock(&sb->lock);
	if(unlikely(!(fo=file_new_child(parent,name,type)))){
		spinlock_lock(&sb->lock);
		if(n->parent==dir){
			dir_del(dir,n);
			n->parent=NULL;
			if(sb->nodes>0)sb->nodes--;
			if(sb->bytes>=n->size)sb->bytes-=n->size;
			node_unref(n);
		}
		spinlock_unlock(&sb->lock);
		node_unref(n);
		RET(ENOMEM);
	}
	attach(fo,n);
	node_unref(n);
	*out=fo;
	return 0;
}

static int tmpfs_create(file*parent,file**out,const char*name,file_flag flag,mode_t mode){
	file_type type=has_bit(flag,FILE_DIR)?FILE_FOLDER:FILE_NORMAL;
	return tmpfs_create_typed(parent,out,name,type,mode,0,NULL);
}

static int tmpfs_mknod(
	file*parent,file**out,const char*name,
	file_type type,mode_t mode,dev_t rdev
){
	if(unlikely(type!=FILE_CHAR&&type!=FILE_BLOCK&&type!=FILE_SOCKET))RET(EINVAL);
	return tmpfs_create_typed(parent,out,name,type,mode,rdev,NULL);
}

static int tmpfs_symlink(
	file*parent,file**out,const char*name,const char*target
){
	if(unlikely(!target||!target[0]))RET(EINVAL);
	return tmpfs_create_typed(
		parent,out,name,FILE_SYMLINK,
		S_IRWXU|S_IRWXG|S_IRWXO,0,target
	);
}

static int tmpfs_readlink(file*fo,char*target,size_t len,size_t*used){
	size_t copy;
	tmpfs_node*n;
	tmpfs_super*sb=file_super(fo);
	if(unlikely(!fo||!target||len==0))RET(EINVAL);
	if(unlikely(!sb||!(n=file_node(fo))))RET(EBADF);
	if(unlikely(n->type!=FILE_SYMLINK||!n->target))RET(EINVAL);
	spinlock_lock(&sb->lock);
	copy=MIN(len,n->size);
	memcpy(target,n->target,copy);
	spinlock_unlock(&sb->lock);
	if(used)*used=copy;
	return 0;
}

static int tmpfs_close(file*fo){
	tmpfs_node*n;
	tmpfs_super*sb=file_super(fo);
	if(unlikely(!fo))RET(EINVAL);
	n=file_node(fo);
	fo->userdata=NULL;
	if(!n)return 0;
	// the count is shared with every other handle and with the tree
	if(sb)spinlock_lock(&sb->lock);
	node_unref(n);
	if(sb)spinlock_unlock(&sb->lock);
	return 0;
}

static int tmpfs_read(file*fo,void*buff,size_t to_read,size_t*reads){
	size_t off,left,chunk,done=0;
	page*p;
	tmpfs_node*n;
	tmpfs_super*sb=file_super(fo);
	if(unlikely(!fo||!buff||!reads))RET(EINVAL);
	if(unlikely(!sb||!(n=file_node(fo))))RET(EBADF);
	if(unlikely(n->type!=FILE_NORMAL))RET(EISDIR);
	if(unlikely(fo->pos<0))RET(EINVAL);
	spinlock_lock(&sb->lock);
	off=(size_t)fo->pos;
	// reading at or past the end is an end of file, not an error
	if(off>=n->size){
		spinlock_unlock(&sb->lock);
		*reads=0;
		return 0;
	}
	left=MIN(to_read,n->size-off);
	while(left>0){
		chunk=MIN(left,PAGE_SIZE-(off%PAGE_SIZE));
		// a hole reads as zeroes rather than allocating a page
		if((p=node_page(n,off,false)))
			memcpy(buff+done,page_to_virt(p)+(off%PAGE_SIZE),chunk);
		else memzero(buff+done,chunk);
		off+=chunk,done+=chunk,left-=chunk;
	}
	spinlock_unlock(&sb->lock);
	fo->pos+=done;
	*reads=done;
	return 0;
}

static int tmpfs_write(file*fo,const void*buff,size_t to_write,size_t*writes){
	size_t off,left,chunk,done=0;
	page*p;
	tmpfs_node*n;
	tmpfs_super*sb=file_super(fo);
	if(unlikely(!fo||!buff||!writes))RET(EINVAL);
	if(unlikely(!sb||!(n=file_node(fo))))RET(EBADF);
	if(unlikely(n->type!=FILE_NORMAL))RET(EISDIR);
	if(unlikely(fo->pos<0))RET(EINVAL);
	spinlock_lock(&sb->lock);
	off=(size_t)fo->pos;
	left=to_write;
	while(left>0){
		chunk=MIN(left,PAGE_SIZE-(off%PAGE_SIZE));
		if(unlikely(!(p=node_page(n,off,true)))){
			// out of memory part way through, report the short write
			if(done==0){
				spinlock_unlock(&sb->lock);
				RET(ENOSPC);
			}
			break;
		}
		memcpy(page_to_virt(p)+(off%PAGE_SIZE),buff+done,chunk);
		off+=chunk,done+=chunk,left-=chunk;
	}
	// writing past the end extends the file
	if(off>n->size){
		sb->bytes+=off-n->size;
		n->size=off;
	}
	spinlock_unlock(&sb->lock);
	fo->pos+=done;
	*writes=done;
	return 0;
}

static int tmpfs_truncate(file*fo,size_t size){
	tmpfs_node*n;
	tmpfs_super*sb=file_super(fo);
	if(unlikely(!fo))RET(EINVAL);
	if(unlikely(!sb||!(n=file_node(fo))))RET(EBADF);
	if(unlikely(n->type!=FILE_NORMAL))RET(EISDIR);
	spinlock_lock(&sb->lock);
	node_truncate(sb,n,size);
	spinlock_unlock(&sb->lock);
	return 0;
}

static int tmpfs_get_size(file*fo,size_t*size){
	tmpfs_node*n;
	if(unlikely(!fo||!size))RET(EINVAL);
	if(unlikely(!(n=file_node(fo))))RET(EBADF);
	*size=n->size;
	return 0;
}

static int tmpfs_readdir(file*fo,size_t index,char*name,size_t len){
	list*l;
	size_t i;
	tmpfs_node*n;
	tmpfs_super*sb=file_super(fo);
	if(unlikely(!fo||!name))RET(EINVAL);
	if(unlikely(!sb||!(n=file_node(fo))))RET(EBADF);
	if(unlikely(n->type!=FILE_FOLDER))RET(ENOTDIR);
	spinlock_lock(&sb->lock);
	/*
	 * Resume from where the last call stopped when the caller is walking
	 * the indices in order, which every caller does. Without this each
	 * call restarts at the head and enumerating a directory of N entries
	 * costs N^2 steps.
	 */
	if(n->iter_at&&n->iter_index<=index){
		l=n->iter_at;
		i=n->iter_index;
	}else{
		l=list_first(n->children);
		i=0;
	}
	if(l)do{
		container_val(c,l,tmpfs_node,node);
		if(i!=index){
			i++;
			continue;
		}
		strlcpy(name,c->name,len);
		// remember this position for the next index along
		n->iter_at=l;
		n->iter_index=i;
		spinlock_unlock(&sb->lock);
		return 0;
	}while((l=list_next(l)));
	spinlock_unlock(&sb->lock);
	RET(ENOENT);
}

static int tmpfs_remove(file*fo){
	tmpfs_node*n;
	tmpfs_super*sb=file_super(fo);
	if(unlikely(!fo))RET(EINVAL);
	if(unlikely(!sb||!(n=file_node(fo))))RET(EBADF);
	if(unlikely(!n->parent))RET(EBUSY);
	spinlock_lock(&sb->lock);
	// a folder has to be empty before it can go
	if(n->type==FILE_FOLDER&&n->children){
		spinlock_unlock(&sb->lock);
		RET(ENOTEMPTY);
	}
	dir_del(n->parent,n);
	n->parent=NULL;
	if(sb->nodes>0)sb->nodes--;
	if(sb->bytes>=n->size)sb->bytes-=n->size;
	spinlock_unlock(&sb->lock);
	/*
	 * Drop the reference the parent held. Handles that are still open keep
	 * the node alive until they close, which is what makes unlinking an
	 * open file safe.
	 */
	node_unref(n);
	return 0;
}

static int tmpfs_move(file*fo,file*folder){
	tmpfs_node*n,*dir;
	tmpfs_super*sb=file_super(fo);
	if(unlikely(!fo||!folder))RET(EINVAL);
	if(unlikely(!sb||!(n=file_node(fo))||!(dir=file_node(folder))))RET(EBADF);
	if(unlikely(dir->type!=FILE_FOLDER))RET(ENOTDIR);
	if(unlikely(!n->parent))RET(EBUSY);
	spinlock_lock(&sb->lock);
	if(unlikely(node_lookup(dir,n->name))){
		spinlock_unlock(&sb->lock);
		RET(EEXIST);
	}
	dir_del(n->parent,n);
	n->parent=dir;
	dir_add(dir,n);
	spinlock_unlock(&sb->lock);
	return 0;
}

static int tmpfs_rename(file*fo,file*folder,const char*name){
	tmpfs_node*n,*dir,*old;
	tmpfs_super*sb=file_super(fo);
	if(unlikely(!fo||!folder||!name||!name[0]))RET(EINVAL);
	if(unlikely(!sb||!(n=file_node(fo))||!(dir=file_node(folder))))RET(EBADF);
	if(unlikely(dir->type!=FILE_FOLDER))RET(ENOTDIR);
	if(unlikely(!n->parent))RET(EBUSY);
	spinlock_lock(&sb->lock);
	old=node_lookup(dir,name);
	if(old&&old!=n){
		if(old->type==FILE_FOLDER&&old->children){
			spinlock_unlock(&sb->lock);
			RET(ENOTEMPTY);
		}
		if((old->type==FILE_FOLDER)!=(n->type==FILE_FOLDER)){
			spinlock_unlock(&sb->lock);
			RET(old->type==FILE_FOLDER?EISDIR:ENOTDIR);
		}
		dir_del(dir,old);
		old->parent=NULL;
		if(sb->nodes>0)sb->nodes--;
		if(sb->bytes>=old->size)sb->bytes-=old->size;
		node_unref(old);
	}
	dir_del(n->parent,n);
	strlcpy(n->name,name,sizeof(n->name));
	n->parent=dir;
	dir_add(dir,n);
	strlcpy(fo->name,name,sizeof(fo->name));
	spinlock_unlock(&sb->lock);
	return 0;
}

/*
 * A mapping is just the address of the page holding the offset, so it can
 * only cover one page and cannot straddle a boundary. That is enough for the
 * loader, and it means no copy is made.
 */
static int tmpfs_map(file*fo,uintptr_t*addr,off_t off,size_t len,file_flag flag){
	page*p;
	tmpfs_node*n;
	tmpfs_super*sb=file_super(fo);
	if(unlikely(!fo||!addr))RET(EINVAL);
	if(unlikely(!sb||!(n=file_node(fo))))RET(EBADF);
	if(unlikely(n->type!=FILE_NORMAL))RET(EISDIR);
	if(unlikely(off<0||(size_t)off>=n->size))RET(EINVAL);
	if(unlikely(len>n->size-(size_t)off))RET(EINVAL);
	if(unlikely((off%PAGE_SIZE)+len>PAGE_SIZE))RET(ENOTSUP);
	spinlock_lock(&sb->lock);
	p=node_page(n,(size_t)off,has_bit(flag,FILE_WRITE));
	spinlock_unlock(&sb->lock);
	if(unlikely(!p))RET(ENOENT);
	*addr=(uintptr_t)page_to_virt(p)+((size_t)off%PAGE_SIZE);
	return 0;
}

static int tmpfs_statfs(filesystem*fs,struct statfs*st){
	tmpfs_super*sb;
	size_t nodes,total,free;
	if(unlikely(!fs||!st||!(sb=fs->userdata)))RET(EINVAL);
	spinlock_lock(&sb->lock);
	nodes=sb->nodes;
	spinlock_unlock(&sb->lock);
	total=mm_page_total_count();
	free=mm_page_free_count();
	st->f_type=0x01021994;
	st->f_bsize=PAGE_SIZE;
	st->f_frsize=PAGE_SIZE;
	st->f_blocks=total;
	st->f_bfree=free;
	st->f_bavail=free;
	st->f_files=(uint64_t)nodes+free;
	st->f_ffree=free;
	st->f_namelen=FILE_NAME_MAX-1;
	return 0;
}

static fs_driver tmpfs_driver={
	.name="tmpfs",
	.sign=0x01021994,
	.fs_mount=tmpfs_mount,
	.fs_umount=tmpfs_umount,
	.fs_statfs=tmpfs_statfs,
	.fs_open=tmpfs_open,
	.fs_create=tmpfs_create,
	.fs_mknod=tmpfs_mknod,
	.fs_symlink=tmpfs_symlink,
	.fs_readlink=tmpfs_readlink,
	.fs_close=tmpfs_close,
	.fs_read=tmpfs_read,
	.fs_write=tmpfs_write,
	.fs_truncate=tmpfs_truncate,
	.fs_readdir=tmpfs_readdir,
	.fs_remove=tmpfs_remove,
	.fs_move=tmpfs_move,
	.fs_rename=tmpfs_rename,
	.fs_get_size=tmpfs_get_size,
	.fs_map=tmpfs_map,
};

static fs_driver devtmpfs_driver={
	.name="devtmpfs",
	.sign=0x01021994,
	.fs_mount=tmpfs_mount,
	.fs_umount=tmpfs_umount,
	.fs_statfs=tmpfs_statfs,
	.fs_open=tmpfs_open,
	.fs_create=tmpfs_create,
	.fs_mknod=tmpfs_mknod,
	.fs_symlink=tmpfs_symlink,
	.fs_readlink=tmpfs_readlink,
	.fs_close=tmpfs_close,
	.fs_read=tmpfs_read,
	.fs_write=tmpfs_write,
	.fs_truncate=tmpfs_truncate,
	.fs_readdir=tmpfs_readdir,
	.fs_remove=tmpfs_remove,
	.fs_move=tmpfs_move,
	.fs_rename=tmpfs_rename,
	.fs_get_size=tmpfs_get_size,
	.fs_map=tmpfs_map,
};

REGISTER_FILESYSTEM_DRIVER(tmpfs_driver);
REGISTER_FILESYSTEM_DRIVER(devtmpfs_driver);
