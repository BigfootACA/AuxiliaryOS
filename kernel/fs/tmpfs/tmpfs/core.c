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

#include"tmpfs-private.h"
#include<kernel/security/security.h>
#include<kernel/core/cmdline.h>
#include<kernel/task/task-api.h>

extern size_t total_pages_count;

#ifdef CONFIG_SELFTEST
static bool tmpfs_owner_race_pause;
REGISTER_CMDLINE(tmpfs_owner_race_pause){
	.key="tmpfs_owner_race_pause",
	.type=cmd_cb_bool,
	.target.boolean=&tmpfs_owner_race_pause,
	.val_len=sizeof(tmpfs_owner_race_pause),
};
#endif

static int tmpfs_size_limit(const char*options,size_t*out){
	size_t value=total_pages_count>SIZE_MAX/PAGE_SIZE?SIZE_MAX:
		total_pages_count*PAGE_SIZE/2;
	const char*option=options;
	if(!out)return EINVAL;
	while(option&&*option){
		const char*end=strchrnul(option,',');
		if((size_t)(end-option)>=5&&!memcmp(option,"size=",5)){
			const char*at=option+5;
			size_t parsed=0,multiplier=1;
			if(at==end)return EINVAL;
			while(at<end&&*at>='0'&&*at<='9'){
				unsigned digit=(unsigned)(*at++-'0');
				if(parsed>(SIZE_MAX-digit)/10)return EOVERFLOW;
				parsed=parsed*10+digit;
			}
			if(at<end){
				switch(*at++){
					case 'k':case 'K':multiplier=1024;break;
					case 'm':case 'M':multiplier=1024U*1024U;break;
					case 'g':case 'G':multiplier=1024U*1024U*1024U;break;
					default:return EINVAL;
				}
				if(at<end&&(*at=='b'||*at=='B'))at++;
			}
			if(at!=end)return EINVAL;
			if(parsed>SIZE_MAX/multiplier)return EOVERFLOW;
			value=parsed*multiplier;
		}else return EOPNOTSUPP;
		option=*end?end+1:NULL;
	}
	*out=value;
	return 0;
}

tmpfs_node*tmpfs_node_ref(tmpfs_node*n){
	/* Handle attachment also takes references outside the superblock lock. */
	if(likely(n)){
		spinlock_lock(&n->refs_lock);
		n->refcnt++;
		spinlock_unlock(&n->refs_lock);
	}
	return n;
}

static tmpfs_node*node_ref(tmpfs_node*n){
	return tmpfs_node_ref(n);
}

static void tmpfs_node_reclaim_put(void*data){
	tmpfs_node*n=data;
	tmpfs_super*sb=n?n->super:NULL;
	if(n){
		spinlock_lock(&n->refs_lock);
		if(n->charge_refs)n->charge_refs--;
		spinlock_unlock(&n->refs_lock);
	}
	tmpfs_node_unref(n);
	tmpfs_super_unref(sb);
}

static void tmpfs_node_reclaim_get(void*data){
	tmpfs_node*n=data;
	if(!n)return;
	tmpfs_super_ref(n->super);
	spinlock_lock(&n->refs_lock);
	n->refcnt++;
	n->active_refs++;
	spinlock_unlock(&n->refs_lock);
}

static void tmpfs_node_reclaim_active_put(void*data){
	tmpfs_node*n=data;
	tmpfs_super*sb=n?n->super:NULL;
	if(n){
		spinlock_lock(&n->refs_lock);
		if(n->active_refs)n->active_refs--;
		spinlock_unlock(&n->refs_lock);
	}
	tmpfs_node_unref(n);
	tmpfs_super_unref(sb);
}

static void tmpfs_node_release_owned_pages(tmpfs_node*n){
	tmpfs_super*sb;
	if(!n)return;
	sb=n->super;
	tmpfs_super_ref(sb);
	for(size_t i=0;i<n->page_slots;i++){
		page*p;
		if(sb)spinlock_lock(&sb->lock);
		p=n->pages[i];
		n->pages[i]=NULL;
		if(sb)spinlock_unlock(&sb->lock);
		if(p){
			cgroup_memory_clear_file_reclaim(p);
			if(page_ref_dec(p)==0)free_page(p);
		}
	}
	mm_file_cache_discard_owner(n);
	tmpfs_super_unref(sb);
}

void tmpfs_super_ref(tmpfs_super*sb){
	if(sb)__atomic_add_fetch(&sb->refs,1,__ATOMIC_RELAXED);
}

void tmpfs_super_unref(tmpfs_super*sb){
	if(sb&&__atomic_sub_fetch(&sb->refs,1,__ATOMIC_ACQ_REL)==0)free(sb);
}

// a name that went gives its room back, but the last one leaves that to the node
void tmpfs_name_uncharge(tmpfs_super*sb,tmpfs_node*n){
	if(n->names&&sb->nodes>0)sb->nodes--;
}

static void node_free(tmpfs_node*n){
	size_t i;
	list*l;
	tmpfs_super*sb;
	if(unlikely(!n))return;
	filemap_destroy(&n->mapping);
	sb=n->super;
	/*
	 * A directory owns a reference on each child, so releasing it has to
	 * release them too. Without this, unmounting a filesystem freed only
	 * its root and leaked the entire tree below, leaving every child with
	 * a dangling parent pointer.
	 */
	while((l=list_first(n->children))){
		container_val(c,l,tmpfs_dirent,node);
		// a file may have names in other directories as well
		spinlock_lock(&sb->lock);
		tmpfs_dir_del(n,c);
		tmpfs_name_uncharge(sb,c->inode);
		spinlock_unlock(&sb->lock);
		tmpfs_node_unref(c->inode);
		free(c);
	}
	hashmap_free(&n->by_name);
	if(n->pages){
		for(i=0;i<n->page_slots;i++)
			if(n->pages[i]&&page_ref_dec(n->pages[i])==0)free_page(n->pages[i]);
		kvfree(n->pages);
	}
	if(n->target)free(n->target);
	perm_acl_put(n->acl);
	perm_acl_put(n->dflt);
	security_inode_free(n->security);
	security_blob_free(n->security);
	while (n->xattrs) {
		tmpfs_xattr *attr = n->xattrs;
		n->xattrs = attr->next;
		free(attr->name);
		free(attr->value);
		free(attr);
	}
	if(sb){
		spinlock_lock(&sb->lock);
		if(sb->bytes>=n->size)sb->bytes-=n->size;
		if(n->charged&&sb->nodes>0)sb->nodes--;
		spinlock_unlock(&sb->lock);
	}
	free(n);
	tmpfs_super_unref(sb);
}

void tmpfs_node_unref(tmpfs_node*n){
	bool release=false,free_node=false;
	if(unlikely(!n))return;
	spinlock_lock(&n->refs_lock);
	/* Drop pages when the last tree or handle reference disappears. */
	if(!n->charge_releasing&&!n->cache_releasing&&!n->active_refs&&
		n->refcnt==n->charge_refs+n->cache_refs+1){
		n->charge_releasing=true;
		n->refcnt++;
		release=true;
	}
	if(--n->refcnt==0)free_node=true;
	spinlock_unlock(&n->refs_lock);
	if(release){
		tmpfs_node_release_owned_pages(n);
		spinlock_lock(&n->refs_lock);
		n->charge_releasing=false;
		if(--n->refcnt==0)free_node=true;
		spinlock_unlock(&n->refs_lock);
	}
	if(free_node)node_free(n);
}

void tmpfs_node_cache_ref(void*data){
	tmpfs_node*n=data;
	if(!n)return;
	spinlock_lock(&n->refs_lock);
	n->refcnt++;
	n->cache_refs++;
	spinlock_unlock(&n->refs_lock);
	tmpfs_super_ref(n->super);
}

void tmpfs_node_cache_unref(void*data){
	tmpfs_node*n=data;
	tmpfs_super*sb;
	if(!n)return;
	sb=n->super;
	spinlock_lock(&n->refs_lock);
	if(n->cache_refs)n->cache_refs--;
	spinlock_unlock(&n->refs_lock);
	tmpfs_node_unref(n);
	tmpfs_super_unref(sb);
}

void tmpfs_node_touch(tmpfs_node*n,tmpfs_time_kind kind){
	timespec now;
	if(unlikely(!n))return;
	if(kernel_clock_gettime(CLOCK_REALTIME,&now)!=0)return;
	/* A write is also a change, which is why modify carries change with it. */
	if(kind&TMPFS_TIME_MODIFY)kind|=TMPFS_TIME_CHANGE;
	if(kind&TMPFS_TIME_ACCESS)
		n->times.access=(int64_t)now.tv_sec,
		n->times.access_nsec=(uint64_t)now.tv_nsec;
	if(kind&TMPFS_TIME_MODIFY)
		n->times.modify=(int64_t)now.tv_sec,
		n->times.modify_nsec=(uint64_t)now.tv_nsec;
	if(kind&TMPFS_TIME_CHANGE)
		n->times.change=(int64_t)now.tv_sec,
		n->times.change_nsec=(uint64_t)now.tv_nsec;
}

tmpfs_node*tmpfs_node_new(file_type type,mode_t mode,uint64_t ino){
	tmpfs_node*n;
	if(unlikely(!(n=zalloc(sizeof(tmpfs_node)))))EPRET(ENOMEM);
	n->type=type;
	n->mode=mode;
	n->ino=ino;
	filemap_init(&n->mapping,&tmpfs_filemap_aops,0);
	n->mapping.private=n;
	n->mapping.owner_get=tmpfs_node_cache_ref;
	n->mapping.owner_put=tmpfs_node_cache_unref;
	spinlock_init(&n->refs_lock);
	n->refcnt=1;
	tmpfs_node_touch(n,TMPFS_TIME_ALL);
	n->birth=n->times.modify;
	n->birth_nsec=n->times.modify_nsec;
	return n;
}

// an entry that takes over the caller's reference on the node
tmpfs_dirent*tmpfs_dirent_new(const char*name,tmpfs_node*n){
	tmpfs_dirent*entry;
	if(unlikely(!(entry=zalloc(sizeof(tmpfs_dirent)))))EPRET(ENOMEM);
	strlcpy(entry->name,name,sizeof(entry->name));
	entry->inode=n;
	return entry;
}

// an entry of dir starts to stand for a node
void tmpfs_name_get(tmpfs_node*dir,tmpfs_node*n){
	n->names++;
	if(n->type!=FILE_FOLDER)return;
	n->parent=dir;
	dir->subdirs++;
}

// and stops to
void tmpfs_name_put(tmpfs_node*dir,tmpfs_node*n){
	n->names--;
	if(n->type!=FILE_FOLDER)return;
	n->parent=NULL;
	dir->subdirs--;
}

/*
 * The entry a listing at this position returns: the lowest offset not below
 * it. An offset never moves while its entry stays, so removing others neither
 * skips nor repeats one.
 */
tmpfs_dirent*tmpfs_dir_next(tmpfs_node*dir,size_t position){
	list*l;
	tmpfs_dirent*found=NULL;
	uint64_t index=position;
	if(position>TMPFS_OFFSET_MAX)return NULL;
	if(dir->indexed)return xa_find(&dir->offsets,&index,TMPFS_OFFSET_MAX,XA_PRESENT);
	if((l=list_first(dir->children)))do{
		container_val(c,l,tmpfs_dirent,node);
		if(c->offset>=position&&(!found||c->offset<found->offset))found=c;
	}while((l=list_next(l)));
	return found;
}

// offsets count up, and only after a wrap can one still be in use
static uint32_t dir_offset_alloc(tmpfs_node*dir){
	tmpfs_dirent*used;
	uint32_t offset=dir->next_offset;
	if(offset>TMPFS_OFFSET_MAX)offset=0,dir->offset_wrapped=true;
	if(dir->offset_wrapped)while((used=tmpfs_dir_next(dir,offset))&&used->offset==offset)
		offset=offset==TMPFS_OFFSET_MAX?0:offset+1;
	dir->next_offset=offset+1;
	return offset;
}

static void dir_index_drop(tmpfs_node*dir){
	list*l;
	if((l=list_first(dir->children)))do{
		container_val(c,l,tmpfs_dirent,node);
		xa_erase(&dir->offsets,c->offset);
	}while((l=list_next(l)));
	dir->indexed=false;
}

// index the offsets, or leave the directory on linear scan
static void dir_index_build(tmpfs_node*dir){
	list*l;
	if((l=list_first(dir->children)))do{
		container_val(c,l,tmpfs_dirent,node);
		if(xa_insert(&dir->offsets,c->offset,c)==0)continue;
		dir_index_drop(dir);
		return;
	}while((l=list_next(l)));
	dir->indexed=true;
}

// build the name hash and fill it, or leave the directory on linear scan
static void dir_hash_build(tmpfs_node*dir){
	list*l;
	if(dir->by_name.buckets)return;
	if(hashmap_init(&dir->by_name,dir->child_count*2)!=0)return;
	if((l=list_first(dir->children)))do{
		container_val(c,l,tmpfs_dirent,node);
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
			container_val(c,l,tmpfs_dirent,hnode);
			l->prev=l->next=NULL;
			hashmap_add(&dir->by_name,&c->hnode,hash_string(c->name));
			l=n;
		}
	}
	free(old);
}

/*
 * The list owns the entry and with it the reference on its node. Adding takes
 * both over from the caller and deleting hands them back, so a move keeps them.
 */
void tmpfs_dir_add(tmpfs_node*dir,tmpfs_dirent*entry){
	tmpfs_dir_add_at(dir,entry,dir_offset_alloc(dir));
}

// add at an offset the caller just took from another entry of the directory
void tmpfs_dir_add_at(tmpfs_node*dir,tmpfs_dirent*entry,uint32_t offset){
	tmpfs_name_get(dir,entry->inode);
	entry->offset=offset;
	entry->hnode.prev=entry->hnode.next=NULL;
	list_obj_add(&dir->children,&entry->node);
	dir->child_count++;
	if(dir->indexed){
		if(xa_insert(&dir->offsets,offset,entry)!=0)dir_index_drop(dir);
	}else if(dir->child_count>=TMPFS_HASH_MIN)dir_index_build(dir);
	if(dir->by_name.buckets){
		hashmap_add(&dir->by_name,&entry->hnode,hash_string(entry->name));
		if(hashmap_should_grow(&dir->by_name))dir_hash_grow(dir);
	}else if(dir->child_count>=TMPFS_HASH_MIN)dir_hash_build(dir);
}

void tmpfs_dir_del(tmpfs_node*dir,tmpfs_dirent*entry){
	tmpfs_name_put(dir,entry->inode);
	list_obj_strip(&dir->children,&entry->node);
	if(dir->child_count>0)dir->child_count--;
	if(dir->by_name.buckets)
		hashmap_del(&dir->by_name,&entry->hnode,hash_string(entry->name));
	entry->hnode.prev=entry->hnode.next=NULL;
	if(dir->indexed)xa_erase(&dir->offsets,entry->offset);
	if(!dir->children)dir->indexed=false;
}

tmpfs_dirent*tmpfs_dir_lookup(tmpfs_node*dir,const char*name){
	list*l;
	if(unlikely(!dir||dir->type!=FILE_FOLDER))return NULL;
	// a directory big enough to have a hash is looked up through it
	if(dir->by_name.buckets){
		for(
			l=hashmap_bucket(&dir->by_name,hash_string(name));
			l;l=list_next(l)
		){
			container_val(c,l,tmpfs_dirent,hnode);
			if(strncmp(c->name,name,sizeof(c->name))!=0)continue;
			return c;
		}
		return NULL;
	}
	if((l=list_first(dir->children)))do{
		container_val(c,l,tmpfs_dirent,node);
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
	while(want<=index){
		if(want>SIZE_MAX/2/sizeof(page*))RET(ENOMEM);
		want*=2;
	}
	if(want>SIZE_MAX/sizeof(page*))RET(ENOMEM);
	if(unlikely(!(np=want*sizeof(page*)>PAGE_SIZE?kvmalloc(want*sizeof(page*)):
		mm_slab_alloc_flags(want*sizeof(page*),0))))RET(ENOMEM);
	memzero(np,want*sizeof(page*));
	for(i=0;i<n->page_slots;i++)np[i]=n->pages[i];
	if(n->pages)kvfree(n->pages);
	n->pages=np;
	n->page_slots=want;
	return 0;
}

/*
 * the page holding byte offset off, allocating it when asked, or when reclaim has
 * put it away: without memory that is NULL too, and tmpfs_node_page_away() true
 */
page*tmpfs_node_page(tmpfs_node*n,size_t off,bool create){
	size_t index=off/PAGE_SIZE;
	page*p;
	cgroup*origin=NULL;
	if(index<n->page_slots&&n->pages[index])return n->pages[index];
	if(!create&&!mm_file_cache_peek(n,index,NULL))return NULL;
	if(unlikely(ensure_slots(n,index)!=0))return NULL;
	/* file_map can be entered with a VMA spinlock and always holds sb->lock. */
	if(unlikely(!(p=alloc_pages_flags(0,0))))return NULL;
	if(mm_file_cache_peek(n,index,&origin)){
		if(unlikely(cgroup_memory_charge_page_to(p,CGROUP_MEMORY_FILE,origin))){
			cgroup_put(origin);
			free_page(p);
			return NULL;
		}
		cgroup_put(origin);
		if(!mm_file_cache_take(n,index,page_to_virt(p)))
			memzero(page_to_virt(p),PAGE_SIZE);
	}else if(unlikely(cgroup_memory_charge_page(p,CGROUP_MEMORY_FILE))){
		free_page(p);
		return NULL;
	}else memzero(page_to_virt(p),PAGE_SIZE);
	tmpfs_super_ref(n->super);
	spinlock_lock(&n->refs_lock);
	n->refcnt++;
	n->charge_refs++;
	spinlock_unlock(&n->refs_lock);
	cgroup_memory_set_file_reclaim_ref_active(
		p,tmpfs_node_drop_page,n,tmpfs_node_reclaim_get,
		tmpfs_node_reclaim_put,tmpfs_node_reclaim_active_put
	);
	n->pages[index]=p;
	return p;
}

bool tmpfs_node_page_away(tmpfs_node*n,size_t off){
	return mm_file_cache_peek(n,off/PAGE_SIZE,NULL);
}

bool tmpfs_node_drop_page(page*p,bool from_cache){
	tmpfs_node*n;
	bool found=false,drop_cache_ref=false;
	cgroup*origin;
	if(!p||!(n=cgroup_memory_file_data(p))||!n->super)return false;
	origin=cgroup_memory_page_group(p);
	spinlock_lock(&n->super->lock);
#ifdef CONFIG_SELFTEST
	if(__atomic_load_n(&tmpfs_owner_race_pause,__ATOMIC_ACQUIRE))
		task_msleep(100);
#endif
	for(size_t i=0;i<n->page_slots;i++){
		if(n->pages[i]!=p)continue;
		if(page_ref_read(p)!=(from_cache?2:1))break;
		tmpfs_node_cache_ref(n);
		if(!mm_file_cache_store(n,i,page_to_virt(p),origin,tmpfs_node_cache_unref)){
			n->pages[i]=NULL;
			found=true;
		}else drop_cache_ref=true;
		break;
	}
	spinlock_unlock(&n->super->lock);
	if(drop_cache_ref)tmpfs_node_cache_unref(n);
	cgroup_put(origin);
	return found;
}

void tmpfs_node_truncate(tmpfs_super*sb,tmpfs_node*n,uint64_t size){
	size_t i;
	uint64_t first;
	uint64_t old_size=n->size;
	// drop every page that is now entirely past the end
	if(size<=SIZE_MAX){
		first=size/PAGE_SIZE+!!(size%PAGE_SIZE);
		for(i=first;i<n->page_slots;i++){
			if(n->pages[i]){
				if(page_ref_dec(n->pages[i])==0)free_page(n->pages[i]);
			}else mm_file_cache_discard(n,i);
			n->pages[i]=NULL;
		}
		// zero the tail of the last surviving page so a regrow reads as zeroes
		if(size%PAGE_SIZE&&(size_t)size/PAGE_SIZE<n->page_slots){
			page*p=n->pages[(size_t)size/PAGE_SIZE];
			if(p)memzero(page_to_virt(p)+(size%PAGE_SIZE),PAGE_SIZE-(size%PAGE_SIZE));
			else mm_file_cache_zero_tail(n,(size_t)size/PAGE_SIZE,size%PAGE_SIZE);
		}
	}
	if(sb){
		if(old_size<=SIZE_MAX&&sb->bytes>=(size_t)old_size)
			sb->bytes-=(size_t)old_size;
		if(size<=SIZE_MAX)sb->bytes+=(size_t)size;
	}
	n->size=size;
}

tmpfs_super*tmpfs_file_super(file*fo){
	if(unlikely(!fo||!fo->fs))return NULL;
	return fo->fs->userdata;
}

tmpfs_node*tmpfs_file_node(file*fo){
	if(unlikely(!fo))return NULL;
	return fo->userdata;
}

// attach a node to a file handle, taking a reference for it
static void attach(file*fo,tmpfs_node*n){
	// the caller holds sb->lock, or a reference of its own
	fo->userdata=node_ref(n);
	fo->f_mapping=n->type==FILE_NORMAL?&n->mapping:NULL;
	fo->type=n->type;
	fo->mode=n->mode;
	fo->rdev=n->rdev;
	fo->ino=n->ino;
}

int tmpfs_mount(filesystem*fs,file*root){
	tmpfs_super*sb;
	size_t size_limit;
	int r;
	if(unlikely(!fs||!root))RET(EINVAL);
	if(unlikely((r=tmpfs_size_limit(fs->mount_options,&size_limit))!=0))return r;
	if(!(sb=fs->userdata)){
		// first mount of this filesystem, build its root directory
		if(unlikely(!(sb=zalloc(sizeof(tmpfs_super)))))RET(ENOMEM);
		sb->refs=1;
		sb->lock=(spinlock)spinlock_initiator;
	sb->root=tmpfs_node_new(FILE_FOLDER,S_IRWXU|S_IRGRP|S_IXGRP|S_IROTH|S_IXOTH,1);
		if(unlikely(!sb->root)){
			free(sb);
			RET(ENOMEM);
		}
		sb->root->super=sb;
		tmpfs_super_ref(sb);
		sb->next_ino=2;
		sb->nodes=1;
		sb->nodes_limit=MAX((size_t)2,total_pages_count/2);
		sb->size_limit=size_limit;
		fs->userdata=sb;
	}else if(size_limit<sb->bytes)RET(ENOSPC);
	else sb->size_limit=size_limit;
	attach(root,sb->root);
	return 0;
}

int tmpfs_umount(filesystem*fs){
	tmpfs_super*sb;
	if(unlikely(!fs||!(sb=fs->userdata)))RET(EINVAL);
	fs->userdata=NULL;
	// the tree itself is released as the last handles drop their nodes
	tmpfs_node_unref(sb->root);
	tmpfs_super_unref(sb);
	return 0;
}

int tmpfs_open(file*parent,file**out,const char*name,file_flag flag){
	file*fo;
	tmpfs_node*dir,*n;
	tmpfs_dirent*entry;
	tmpfs_super*sb=tmpfs_file_super(parent);
	(void)flag;
	if(unlikely(!parent||!out||!name))RET(EINVAL);
	if(unlikely(!sb||!(dir=tmpfs_file_node(parent))))RET(EBADF);
	spinlock_lock(&sb->lock);
	/*
	 * Reference it before dropping the lock. A concurrent remove in that
	 * window would otherwise drop the last reference and free the node
	 * before attach() got to increment it.
	 */
	entry=tmpfs_dir_lookup(dir,name);
	n=entry?node_ref(entry->inode):NULL;
	spinlock_unlock(&sb->lock);
	if(unlikely(!n))RET(ENOENT);
	if(unlikely(!(fo=file_new_child(parent,name,n->type)))){
		tmpfs_node_unref(n);
		RET(ENOMEM);
	}
	attach(fo,n);
	// attach took its own reference, release the lookup's
	tmpfs_node_unref(n);
	*out=fo;
	return 0;
}

static int tmpfs_create_typed(
	file*parent,file**out,const char*name,
	file_type type,mode_t mode,dev_t rdev,const char*target
){
	file*fo;
	tmpfs_node*dir,*n;
	tmpfs_dirent*entry;
	tmpfs_super*sb=tmpfs_file_super(parent);
	if(unlikely(!parent||!out||!name||!name[0]))RET(EINVAL);
	if(unlikely(!sb||!(dir=tmpfs_file_node(parent))))RET(EBADF);
	if(unlikely(dir->type!=FILE_FOLDER))RET(ENOTDIR);
	spinlock_lock(&sb->lock);
	if(sb->bytes>sb->size_limit){
		spinlock_unlock(&sb->lock);
		RET(EIO);
	}
	if(sb->nodes>=sb->nodes_limit){
		spinlock_unlock(&sb->lock);
		RET(ENOSPC);
	}
	if(target&&strlen(target)>sb->size_limit-sb->bytes){
		spinlock_unlock(&sb->lock);
		RET(ENOSPC);
	}
	if(unlikely(tmpfs_dir_lookup(dir,name))){
		spinlock_unlock(&sb->lock);
		RET(EEXIST);
	}
	if(unlikely(!(n=tmpfs_node_new(type,mode,sb->next_ino++)))){
		spinlock_unlock(&sb->lock);
		RET(ENOMEM);
	}
	n->super=sb;
	tmpfs_super_ref(sb);
	if(unlikely(sb->next_ino==0))sb->next_ino=2;
	n->rdev=rdev;
	if(target){
		if(unlikely(!(n->target=strdup(target)))){
			spinlock_unlock(&sb->lock);
			tmpfs_node_unref(n);
			RET(ENOMEM);
		}
		n->size=strlen(target);
		sb->bytes+=n->size;
	}
	// the parent's entry owns the reference node_new created
	if(unlikely(!(entry=tmpfs_dirent_new(name,n)))){
		spinlock_unlock(&sb->lock);
		tmpfs_node_unref(n);
		RET(ENOMEM);
	}
	tmpfs_dir_add(dir,entry);
	n->charged=true;
	sb->nodes++;
	// hold it across the unlock, same race as in tmpfs_open
	node_ref(n);
	spinlock_unlock(&sb->lock);
	if(unlikely(!(fo=file_new_child(parent,name,type)))){
		bool removed=false;
		spinlock_lock(&sb->lock);
		if((entry=tmpfs_dir_lookup(dir,name))&&entry->inode==n){
			tmpfs_dir_del(dir,entry);
			free(entry);
			tmpfs_name_uncharge(sb,n);
			removed=true;
		}
		spinlock_unlock(&sb->lock);
		if(removed)tmpfs_node_unref(n);
		tmpfs_node_unref(n);
		RET(ENOMEM);
	}
	attach(fo,n);
	tmpfs_node_unref(n);
	*out=fo;
	return 0;
}

int tmpfs_create(file*parent,file**out,const char*name,file_flag flag,mode_t mode){
	file_type type=has_bit(flag,FILE_DIR)?FILE_FOLDER:FILE_NORMAL;
	return tmpfs_create_typed(parent,out,name,type,mode,0,NULL);
}

int tmpfs_mknod(file*parent,file**out,const char*name,file_type type,mode_t mode,dev_t rdev){
	if(unlikely(type!=FILE_CHAR&&type!=FILE_BLOCK&&type!=FILE_SOCKET&&type!=FILE_PIPE))RET(EINVAL);
	return tmpfs_create_typed(parent,out,name,type,mode,rdev,NULL);
}

int tmpfs_symlink(file*parent,file**out,const char*name,const char*target){
	if(unlikely(!target||!target[0]))RET(EINVAL);
	return tmpfs_create_typed(
		parent,out,name,FILE_SYMLINK,
		S_IRWXU|S_IRWXG|S_IRWXO,0,target
	);
}

int tmpfs_readlink(file*fo,char*target,size_t len,size_t*used){
	size_t copy;
	tmpfs_node*n;
	tmpfs_super*sb=tmpfs_file_super(fo);
	if(unlikely(!fo||!target||len==0))RET(EINVAL);
	if(unlikely(!sb||!(n=tmpfs_file_node(fo))))RET(EBADF);
	if(unlikely(n->type!=FILE_SYMLINK||!n->target))RET(EINVAL);
	spinlock_lock(&sb->lock);
	copy=MIN(len,n->size);
	memcpy(target,n->target,copy);
	spinlock_unlock(&sb->lock);
	if(used)*used=copy;
	return 0;
}
