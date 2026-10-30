/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Filesystem driver registry and mounting
 *
 */

#include"fs.h"
#include<kernel/fs/mount-generation.h>
#include<kernel/ns/mnt.h>
#include<kernel/task/fs.h>
#include<kernel/task/task-api.h>

typedef struct fs_driver_entry{
	list list;
	fs_driver*drv;
}fs_driver_entry;

static list*fs_drivers=NULL;
static spinlock drv_lock=spinlock_initiator;

static fs_driver*lookup_locked(const char*name){
	list*l;
	if((l=list_first(fs_drivers)))do{
		container_val(e,l,fs_driver_entry,list);
		if(unlikely(!e->drv))continue;
		if(strncmp(e->drv->name,name,sizeof(e->drv->name))!=0)continue;
		return e->drv;
	}while((l=list_next(l)));
	return NULL;
}

int fs_driver_register(fs_driver*drv){
	fs_driver_entry*e;
	if(unlikely(!drv||!drv->name[0]))RET(EINVAL);
	// a driver that cannot look anything up is of no use to the core
	if(unlikely(!drv->fs_open))RET(EINVAL);
	spinlock_lock(&drv_lock);
	if(unlikely(lookup_locked(drv->name))){
		spinlock_unlock(&drv_lock);
		RET(EEXIST);
	}
	if(unlikely(!(e=zalloc(sizeof(fs_driver_entry))))){
		spinlock_unlock(&drv_lock);
		RET(ENOMEM);
	}
	e->drv=drv;
	list_obj_add(&fs_drivers,&e->list);
	spinlock_unlock(&drv_lock);
	log_verb("registered filesystem driver %s",drv->name);
	return 0;
}

fs_driver*fs_driver_lookup(const char*name){
	fs_driver*drv;
	if(unlikely(!name||!name[0]))EPRET(EINVAL);
	spinlock_lock(&drv_lock);
	drv=lookup_locked(name);
	spinlock_unlock(&drv_lock);
	if(unlikely(!drv))EPRET(ENODEV);
	return drv;
}

int fs_driver_snapshot(
	fs_driver**out,size_t cap,size_t*written,size_t*total
){
	list*l;
	size_t count=0,copied=0;
	if(unlikely(!written||!total||(!out&&cap)))RET(EINVAL);
	*written=0,*total=0;
	spinlock_lock(&drv_lock);
	if((l=list_first(fs_drivers)))do{
		container_val(e,l,fs_driver_entry,list);
		if(unlikely(!e->drv))continue;
		if(copied<cap)out[copied++]=e->drv;
		count++;
	}while((l=list_next(l)));
	spinlock_unlock(&drv_lock);
	*written=copied,*total=count;
	return 0;
}

void fs_driver_dump(void){
	list*l;
	size_t cnt=0;
	spinlock_lock(&drv_lock);
	if((l=list_first(fs_drivers)))do{
		container_val(e,l,fs_driver_entry,list);
		if(unlikely(!e->drv))continue;
		cnt++;
		log_info("filesystem driver %s",e->drv->name);
	}while((l=list_next(l)));
	spinlock_unlock(&drv_lock);
	log_info("%"FMT_S" filesystem drivers registered",cnt);
}

/*
 * Mounts are recorded against the resolved path of the mount point, not
 * against a particular file object. There is no dentry cache, so every
 * lookup builds fresh objects from the parent's driver; keying on the path
 * is what lets file_lookup() notice that a folder it just resolved is a
 * mount point and redirect into the mounted filesystem instead.
 */
typedef struct mount_entry{
	list list;
	char path[FILE_PATH_MAX];
	filesystem*fs;
	/* Identity of this mount edge, distinct for every bind alias. */
	uint64_t id;
	/* Bind alias root, referenced; NULL for an ordinary mount. */
	file*alias;
	/* Per-mount flags; a bind may differ from its superblock's first edge. */
	uint64_t flags;
	/* MS_PRIVATE, MS_SHARED, MS_SLAVE or MS_UNBINDABLE. */
	unsigned propagation;
	/* Shared peer group; zero when the mount does not propagate. */
	uint64_t peer;
	/* The first MNT_EXPIRE probe leaves this set for the second call. */
	bool expired;
	bool mounting;
	bool unmounting;
	/* This namespace created the edge and owns the filesystem's mount link. */
	bool owner;
	/* Mount-point reference detached with the namespace, freed outside lock. */
	file*detached;
}mount_entry;

static spinlock mount_lock=spinlock_initiator;
static uint64_t next_mount_id=(UL(1)<<31)+1;
static uint64_t next_peer_id=1;
static uint64_t mount_generation=1;

uint64_t filesystem_mount_generation(void){
	uint64_t generation;
	spinlock_lock(&mount_lock);
	generation=mount_generation;
	spinlock_unlock(&mount_lock);
	return generation;
}

static void notify_mount_change(void){
	FOREACH_INITDATA(INITDATA_FS_MOUNT_OBSERVER,item){
		filesystem_mount_observer observer=item.data->value;
		observer();
	}
}

static mount_entry*mount_lookup_locked(mnt_namespace*ns,const char*path){
	list*l;
	if(ns&&(l=list_first(ns->mounts)))do{
		container_val(e,l,mount_entry,list);
		if(strncmp(e->path,path,sizeof(e->path))!=0)continue;
		return e;
	}while((l=list_next(l)));
	return NULL;
}

/*
 * Returns a *referenced* filesystem, or NULL. Taking the reference inside the
 * lock is what stops a concurrent umount from freeing it between the lookup
 * and the caller's own ref. The caller owns the reference and must drop it.
 */
static filesystem*mount_lookup_fs_locked(mnt_namespace*ns,const char*path){
	mount_entry*e;
	filesystem*fs=NULL;
	if((e=mount_lookup_locked(ns,path))&&!e->mounting)fs=filesystem_ref(e->fs);
	return fs;
}

static file*mount_lookup_alias_locked(mnt_namespace*ns,const char*path){
	mount_entry*e;
	file*alias=NULL;
	if((e=mount_lookup_locked(ns,path))&&!e->mounting&&e->alias)
		alias=file_ref(e->alias);
	return alias;
}

file*filesystem_lookup_mount_alias(const char*path){
	file*alias;
	mnt_namespace*ns;
	if(unlikely(!path))return NULL;
	if(unlikely(!(ns=mnt_ns_current())))return NULL;
	spinlock_lock(&mount_lock);
	alias=mount_lookup_alias_locked(ns,path);
	spinlock_unlock(&mount_lock);
	ns_put(&ns->ns);
	return alias;
}

filesystem*filesystem_lookup_mount(const char*path){
	filesystem*fs;
	mnt_namespace*ns;
	if(unlikely(!path))return NULL;
	if(unlikely(!(ns=mnt_ns_current())))return NULL;
	spinlock_lock(&mount_lock);
	fs=mount_lookup_fs_locked(ns,path);
	spinlock_unlock(&mount_lock);
	ns_put(&ns->ns);
	return fs;
}

static bool mount_path_contains(const char*parent,const char*path){
	size_t len;
	if(unlikely(!parent||!path))return false;
	len=strlen(parent);
	if(!len||strncmp(parent,path,len))return false;
	if(len==1&&parent[0]=='/')return path[0]=='/';
	return path[len]==0||path[len]=='/';
}

static bool mount_has_descendant_locked(mnt_namespace*ns,mount_entry*entry){
	list*l;
	if(unlikely(!entry))return false;
	if(ns&&(l=list_first(ns->mounts)))do{
		container_val(child,l,mount_entry,list);
		if(child!=entry&&mount_path_contains(entry->path,child->path))
			return true;
	}while((l=list_next(l)));
	return false;
}

/*
 * The table and the permanent mount-point handle account for the two base
 * filesystem references.  The caller may be that permanent handle or a
 * freshly resolved alias, and the unmount path optionally holds one private
 * reference while it calls into the driver without the mount lock held.
 */
static bool mount_has_external_refs_locked(
	mount_entry*entry,file*at,bool temporary
){
	int expected=1;
	bool busy;
	filesystem*fs=entry?entry->fs:NULL;
	if(unlikely(!fs))return true;
	/* Shared mounts have peer edges in other namespaces by design. */
	if(entry->peer)return false;
	if(fs->mount)expected++;
	if(at&&at!=fs->mount&&at->fs==fs)expected++;
	if(temporary)expected++;
	spinlock_lock(&fs_lock);
	busy=fs->refcnt>expected;
	spinlock_unlock(&fs_lock);
	return busy;
}

static bool mount_overlaps_unmount_locked(mnt_namespace*ns,const char*path){
	list*l;
	if(unlikely(!path))return true;
	if(ns&&(l=list_first(ns->mounts)))do{
		container_val(entry,l,mount_entry,list);
		if(!entry->unmounting)continue;
		if(mount_path_contains(entry->path,path)||mount_path_contains(path,entry->path))return true;
	}while((l=list_next(l)));
	return false;
}

static uint64_t mount_parent_id_locked(mnt_namespace*ns,mount_entry*entry){
	list*l;
	mount_entry*best=NULL;
	size_t bestlen=0,len;
	if(unlikely(!entry||!entry->fs))return 0;
	if(!strcmp(entry->path,"/"))return entry->id;
	if(ns&&(l=list_first(ns->mounts)))do{
		container_val(candidate,l,mount_entry,list);
		if(candidate==entry||candidate->mounting||!candidate->fs)continue;
		if(!mount_path_contains(candidate->path,entry->path))continue;
		len=strlen(candidate->path);
		if(len<=bestlen)continue;
		best=candidate,bestlen=len;
	}while((l=list_next(l)));
	return best?best->id:entry->id;
}

int filesystem_mount_snapshot_ns(
	mnt_namespace*ns,
	filesystem_mount_record*out,size_t cap,size_t*written,size_t*total
){
	list*l;
	size_t n=0,copied=0;
	if(unlikely(!written||!total||(!out&&cap)))RET(EINVAL);
	*written=0,*total=0;
	spinlock_lock(&mount_lock);
	if(ns&&(l=list_first(ns->mounts)))do{
		container_val(e,l,mount_entry,list);
		filesystem*fs=e->fs;
		filesystem_mount_record*info;
		if(e->mounting||!fs||!fs->drv)continue;
		if(copied<cap){
			info=&out[copied++];
			memzero(info,sizeof(*info));
			info->mount_id=e->id;
			info->parent_id=mount_parent_id_locked(ns,e);
			info->dev=fs->dev;
			info->flags=e->flags;
			info->magic=fs->drv->sign;
			strlcpy(
				info->source,fs->source_name[0]?fs->source_name:fs->name,
				sizeof(info->source)
			);
			strlcpy(info->target,e->path,sizeof(info->target));
			strlcpy(info->type,fs->drv->name,sizeof(info->type));
			strlcpy(info->options,fs->mount_options,sizeof(info->options));
		}
		n++;
	}while((l=list_next(l)));
	spinlock_unlock(&mount_lock);
	*written=copied,*total=n;
	return 0;
}

int filesystem_mount_snapshot(
	filesystem_mount_record*out,size_t cap,size_t*written,size_t*total
){
	mnt_namespace*ns;
	int r;
	if(unlikely(!(ns=mnt_ns_current())))RET(ENOENT);
	r=filesystem_mount_snapshot_ns(ns,out,cap,written,total);
	ns_put(&ns->ns);
	return r;
}

void filesystem_dump_mounts(void){
	mnt_namespace*ns;
	list*l;
	size_t i,idx,n=0;
	bool found;
	char path[FILE_PATH_MAX],name[FILE_NAME_MAX],drv[FILE_NAME_MAX];
	if(unlikely(!(ns=mnt_ns_current())))return;
	/*
	 * One entry at a time: logging allocates so it cannot happen under the
	 * lock, and a whole snapshot of these buffers would not fit in the
	 * 4 KiB the build allows a stack frame.
	 */
	for(idx=0;;idx++){
		found=false,i=0;
		spinlock_lock(&mount_lock);
		if((l=list_first(ns->mounts)))do{
			container_val(e,l,mount_entry,list);
			if(e->mounting)continue;
			if(i++!=idx)continue;
			// copy the strings, not pointers into an entry umount could free
			strlcpy(path,e->path,sizeof(path));
			strlcpy(name,e->fs?e->fs->name:"?",sizeof(name));
			strlcpy(drv,(e->fs&&e->fs->drv)?e->fs->drv->name:"?",sizeof(drv));
			found=true;
			break;
		}while((l=list_next(l)));
		spinlock_unlock(&mount_lock);
		if(!found)break;
		log_info("%s on %s type %s",name,path,drv);
		n++;
	}
	log_info("%"FMT_S" filesystems mounted",n);
	ns_put(&ns->ns);
}

int filesystem_sync_all(void){
	mnt_namespace*ns;
	filesystem**mounted=NULL;
	list*l;
	size_t count=0,used=0,i;
	int first=0,r;
	if(unlikely(!(ns=mnt_ns_current())))RET(ENOENT);
	spinlock_lock(&mount_lock);
	if((l=list_first(ns->mounts)))do{
		container_val(e,l,mount_entry,list);
		if(!e->mounting&&e->fs)count++;
	}while((l=list_next(l)));
	spinlock_unlock(&mount_lock);
	if(count&&unlikely(!(mounted=malloc(count*sizeof(*mounted))))){
		ns_put(&ns->ns);
		RET(ENOMEM);
	}
	spinlock_lock(&mount_lock);
	if((l=list_first(ns->mounts)))do{
		container_val(e,l,mount_entry,list);
		if(e->mounting||!e->fs||used>=count)continue;
		mounted[used++]=filesystem_ref(e->fs);
	}while((l=list_next(l)));
	spinlock_unlock(&mount_lock);
	for(i=0;i<used;i++){
		if(mounted[i]->drv&&mounted[i]->drv->fs_sync&&(r=mounted[i]->drv->fs_sync(mounted[i]))!=0&&!first)first=r;
		filesystem_unref(mounted[i]);
	}
	free(mounted);
	ns_put(&ns->ns);
	return first;
}

static size_t mount_count_locked(mnt_namespace*ns){
	list*l;
	size_t count=0;
	if(ns&&(l=list_first(ns->mounts)))do count++;while((l=list_next(l)));
	return count;
}

uint32_t filesystem_mount_namespace_count(mnt_namespace*ns){
	uint32_t count;
	spinlock_lock(&mount_lock);
	count=(uint32_t)mount_count_locked(ns);
	spinlock_unlock(&mount_lock);
	return count;
}

int filesystem_mount_namespace_clone(mnt_namespace*from,mnt_namespace*to){
	mount_entry**copy=NULL;
	list*l;
	size_t count=0,seen=0,i;
	int attempt;
	if(unlikely(!from||!to||from==to||to->mounts))RET(EINVAL);
	for(attempt=0;attempt<4;attempt++){
		spinlock_lock(&mount_lock);
		count=mount_count_locked(from);
		spinlock_unlock(&mount_lock);
		if(!count)return 0;
		if(unlikely(!(copy=calloc(count,sizeof(*copy)))))RET(ENOMEM);
		for(i=0;i<count;i++)if(unlikely(!(copy[i]=zalloc(sizeof(*copy[i]))))){
			while(i)free(copy[--i]);
			free(copy),copy=NULL;
			RET(ENOMEM);
		}
		spinlock_lock(&mount_lock);
		if(unlikely(count!=mount_count_locked(from))){
			spinlock_unlock(&mount_lock);
			for(i=0;i<count;i++)free(copy[i]);
			free(copy),copy=NULL;
			continue;
		}
		for(l=list_first(from->mounts);l;l=list_next(l)){
			mount_entry*src=container_of(l,mount_entry,list);
			if(src->mounting||src->unmounting){
				spinlock_unlock(&mount_lock);
				for(i=0;i<count;i++)free(copy[i]);
				free(copy);
				copy=NULL;
				RET(EBUSY);
			}
		}
		for(l=list_first(from->mounts);l;l=list_next(l)){
			mount_entry*src=container_of(l,mount_entry,list);
			mount_entry*dst=copy[seen++];
			dst->fs=filesystem_ref(src->fs);
			dst->id=next_mount_id++;
			if(unlikely(next_mount_id==0))next_mount_id=(UL(1)<<31)+1;
			dst->alias=src->alias?file_ref(src->alias):NULL;
			dst->flags=src->flags;
			dst->propagation=src->propagation;
			dst->peer=src->peer;
			dst->mounting=src->mounting;
			dst->unmounting=false;
			dst->owner=false;
			strlcpy(dst->path,src->path,sizeof(dst->path));
			list_obj_add(&to->mounts,&dst->list);
		}
		spinlock_unlock(&mount_lock);
		free(copy);
		return 0;
	}
	return EBUSY;
}

void filesystem_mount_namespace_release(mnt_namespace*ns){
	mount_entry*entry;
	list*mounts,*node,*next;
	if(unlikely(!ns))return;
	spinlock_lock(&mount_lock);
	mounts=ns->mounts;
	ns->mounts=NULL;
	for(node=mounts?list_first(mounts):NULL;node;node=list_next(node)){
		entry=container_of(node,mount_entry,list);
		if(entry->owner&&entry->fs&&entry->fs->mount){
			entry->detached=entry->fs->mount;
			entry->fs->mount=NULL;
		}
	}
	spinlock_unlock(&mount_lock);
	for(node=mounts?list_first(mounts):NULL;node;node=next){
		next=list_next(node);
		entry=container_of(node,mount_entry,list);
		if(entry->detached)file_unref(entry->detached);
		if(entry->alias)file_unref(entry->alias);
		filesystem_unref(entry->fs);
		free(entry);
	}
}

static bool mount_hidden_by_unbindable_locked(
	mnt_namespace*ns,mount_entry*item,const char*source
){
	mount_entry*candidate;
	list*l;
	if(item->propagation==MS_UNBINDABLE)return true;
	if(ns&&(l=list_first(ns->mounts)))do{
		candidate=container_of(l,mount_entry,list);
		if(candidate->propagation!=MS_UNBINDABLE)continue;
		if(!strcmp(candidate->path,source))continue;
		if(mount_path_contains(candidate->path,item->path))return true;
	}while((l=list_next(l)));
	return false;
}

static mount_entry*mount_parent_locked(mnt_namespace*ns,const char*path){
	mount_entry*best=NULL;
	size_t best_len=0,len;
	list*l;
	if(ns&&(l=list_first(ns->mounts)))do{
		mount_entry*item=container_of(l,mount_entry,list);
		if(item->mounting||item->unmounting)continue;
		if(!strcmp(item->path,path)||!mount_path_contains(item->path,path))continue;
		len=strlen(item->path);
		if(len<best_len)continue;
		best=item,best_len=len;
	}while((l=list_next(l)));
	return best;
}

static file*mount_edge_root_locked(mount_entry*entry){
	if(!entry)return NULL;
	if(entry->alias)return file_ref(entry->alias);
	if(entry->fs&&entry->fs->mount)return file_ref(entry->fs->mount);
	return NULL;
}

static void mount_inherit_propagation_locked(mnt_namespace*ns,mount_entry*entry){
	mount_entry*parent;
	if(!entry->peer&&(parent=mount_parent_locked(ns,entry->path))&&parent->peer){
		entry->propagation=MS_SHARED;
		entry->peer=parent->peer;
	}
}

static __attribute__((noinline)) int mount_insert_peer(
	mnt_namespace*ns,const char*path,const char*base,file*parent_root,file*root,
	uint64_t flags,unsigned propagation,uint64_t peer
){
	char parent_path[FILE_PATH_MAX],relative[FILE_PATH_MAX];
	file*parent=NULL,*alias=NULL;
	filesystem*fs=NULL;
	mount_entry*e;
	char*leaf;
	int r;
	strlcpy(parent_path,path,sizeof(parent_path));
	leaf=strrchr(parent_path,'/');
	if(!leaf||!leaf[1])RET(EINVAL);
	*leaf++=0;
	if(!strcmp(parent_path,base))parent=file_ref(parent_root);
	else{
		const char*from=parent_path+strlen(base);
		while(*from=='/')from++;
		strlcpy(relative,from,sizeof(relative));
		r=file_open(parent_root,&parent,relative,
			FILE_PATH|FILE_DIR|FILE_NOFOLLOW);
		if(r)return r;
	}
	if(unlikely(!(alias=file_new_alias(root,parent,leaf)))){
		r=ENOMEM;
		goto done;
	}
	if(unlikely(!(e=zalloc(sizeof(*e))))){
		r=ENOMEM;
		goto done;
	}
	if(root->fs)fs=filesystem_ref(root->fs);
	strlcpy(e->path,path,sizeof(e->path));
	e->fs=fs,e->alias=alias;
	e->flags=flags,e->propagation=propagation,e->peer=peer;
	e->mounting=true;
	spinlock_lock(&mount_lock);
	if(mount_lookup_locked(ns,e->path)||mount_overlaps_unmount_locked(ns,e->path)){
		spinlock_unlock(&mount_lock);
		if(e->fs)filesystem_unref(e->fs);
		file_unref(e->alias);
		free(e);
		r=EBUSY;
		goto done;
	}
	e->id=next_mount_id++;
	if(unlikely(!next_mount_id))next_mount_id=(UL(1)<<31)+1;
	list_obj_add(&ns->mounts,&e->list);
	e->mounting=false;
	mount_generation++;
	spinlock_unlock(&mount_lock);
	r=0;
	alias=NULL,fs=NULL;
done:
	if(parent)file_unref(parent);
	if(alias)file_unref(alias);
	if(fs)filesystem_unref(fs);
	return r;
}

static __attribute__((noinline)) void mount_propagate_add(
	mnt_namespace*source_ns,const char*path,file*root,
	uint64_t flags,unsigned propagation,uint64_t peer
){
	mnt_namespace**namespaces=NULL;
	size_t count=0,i;
	char*storage=NULL,*source_parent_path,*suffix,*target_path,*peer_base;
	mount_entry*source_parent,*peer_entry;
	file*parent_root=NULL;
	uint64_t group;
	if(mnt_ns_snapshot(&namespaces,&count))return;
	if(!(storage=malloc(4*FILE_PATH_MAX)))goto done;
	source_parent_path=storage,suffix=source_parent_path+FILE_PATH_MAX;
	target_path=suffix+FILE_PATH_MAX,peer_base=target_path+FILE_PATH_MAX;
	spinlock_lock(&mount_lock);
	source_parent=mount_parent_locked(source_ns,path);
	group=source_parent?source_parent->peer:0;
	if(group)strlcpy(source_parent_path,source_parent->path,
		FILE_PATH_MAX);
	spinlock_unlock(&mount_lock);
	if(!group)goto done;
	if(!strcmp(source_parent_path,"/"))
		strlcpy(suffix,path,FILE_PATH_MAX);
	else strlcpy(suffix,path+strlen(source_parent_path),FILE_PATH_MAX);
	for(i=0;i<count;i++){
		if(namespaces[i]==source_ns)continue;
		parent_root=NULL,peer_entry=NULL,peer_base[0]=0;
		spinlock_lock(&mount_lock);
		for(list*l=list_first(namespaces[i]->mounts);l;l=list_next(l)){
			mount_entry*item=container_of(l,mount_entry,list);
			if(item->peer!=group||item->mounting||item->unmounting)continue;
			peer_entry=item;
			break;
		}
		if(peer_entry){
			strlcpy(peer_base,peer_entry->path,FILE_PATH_MAX);
			if(!strcmp(peer_entry->path,"/"))
				strlcpy(target_path,suffix,FILE_PATH_MAX);
			else if(snprintf(target_path,FILE_PATH_MAX,"%s%s",
				peer_entry->path,suffix)>=FILE_PATH_MAX)target_path[0]=0;
			if(target_path[0])parent_root=mount_edge_root_locked(peer_entry);
		}
		spinlock_unlock(&mount_lock);
		if(parent_root&&target_path[0])
			(void)mount_insert_peer(namespaces[i],target_path,peer_base,parent_root,
				root,flags,propagation,peer);
		if(parent_root)file_unref(parent_root);
	}
done:
	for(i=0;i<count;i++)ns_put(&namespaces[i]->ns);
	free(namespaces);
	free(storage);
}

static void mount_propagate_remove(mnt_namespace*source_ns,uint64_t peer){
	mnt_namespace**namespaces=NULL;
	size_t count=0,i;
	char base[FILE_PATH_MAX];
	mount_entry*entry;
	filesystem*fs;
	file*alias,*detached;
	list*l;
	if(!peer||mnt_ns_snapshot(&namespaces,&count))return;
	for(i=0;i<count;i++){
		if(namespaces[i]==source_ns)continue;
		base[0]=0;
		spinlock_lock(&mount_lock);
		for(l=list_first(namespaces[i]->mounts);l;l=list_next(l)){
			entry=container_of(l,mount_entry,list);
			if(entry->peer==peer&&!entry->mounting&&!entry->unmounting){
				strlcpy(base,entry->path,sizeof(base));
				break;
			}
		}
		spinlock_unlock(&mount_lock);
		if(!base[0])continue;
		for(;;){
			entry=NULL;
			spinlock_lock(&mount_lock);
			for(l=list_first(namespaces[i]->mounts);l;l=list_next(l)){
				mount_entry*item=container_of(l,mount_entry,list);
				if(!mount_path_contains(base,item->path))continue;
				entry=item;
				break;
			}
			if(!entry){
				spinlock_unlock(&mount_lock);
				break;
			}
			list_obj_strip(&namespaces[i]->mounts,&entry->list);
			fs=entry->fs,alias=entry->alias,detached=NULL;
			entry->alias=NULL;
			if(entry->owner&&fs&&fs->mount){
				detached=fs->mount;
				fs->mount=NULL;
			}
			mount_generation++;
			spinlock_unlock(&mount_lock);
			if(detached)file_unref(detached);
			if(alias)file_unref(alias);
			if(fs)filesystem_unref(fs);
			free(entry);
		}
	}
	for(i=0;i<count;i++)ns_put(&namespaces[i]->ns);
	free(namespaces);
}

static __attribute__((noinline)) int bind_descendant_mounts(
	mnt_namespace*ns,const char*source,const char*target
){
	mount_entry*candidate;
	file*root=NULL,*parent=NULL;
	file*alias=NULL;
	filesystem*fs=NULL;
	mount_entry*e;
	char target_path[FILE_PATH_MAX],parent_path[FILE_PATH_MAX];
	char suffix[FILE_PATH_MAX];
	char*leaf;
	uint64_t flags=0;
	size_t source_len=strlen(source),best=SIZE_MAX;
	list*l;
	int r=0;
	for(;;){
		candidate=NULL,best=SIZE_MAX;
		spinlock_lock(&mount_lock);
		if((l=list_first(ns->mounts)))do{
			mount_entry*item=container_of(l,mount_entry,list);
			size_t len;
			if(item->mounting||!mount_path_contains(source,item->path)||
				!strcmp(source,item->path))continue;
			if(mount_hidden_by_unbindable_locked(ns,item,source))continue;
			len=strlen(item->path);
			if(len>=best)continue;
			if(len==source_len)suffix[0]=0;
			else strlcpy(suffix,item->path+source_len,sizeof(suffix));
			if(!strcmp(source,"/"))strlcpy(suffix,item->path,sizeof(suffix));
			if(snprintf(target_path,sizeof(target_path),"%s%s",target,suffix)>=FILE_PATH_MAX)
				continue;
			if(mount_lookup_locked(ns,target_path))continue;
			candidate=item,best=len;
		}while((l=list_next(l)));
		if(!candidate){
			spinlock_unlock(&mount_lock);
			break;
		}
		root=candidate->alias?file_ref(candidate->alias):
			(candidate->fs&&candidate->fs->mount?file_ref(candidate->fs->mount):NULL);
		fs=candidate->fs?filesystem_ref(candidate->fs):NULL;
		flags=candidate->flags;
		spinlock_unlock(&mount_lock);
		if(!root||!fs){
			r=EINVAL;
			goto fail;
		}
		snprintf(target_path,sizeof(target_path),"%s%s",target,suffix);
		strlcpy(parent_path,target_path,sizeof(parent_path));
		leaf=strrchr(parent_path,'/');
		if(!leaf||leaf==parent_path||!leaf[1]){
			r=EINVAL;
			goto fail;
		}
		*leaf++=0;
		if((r=file_open(NULL,&parent,parent_path,FILE_PATH|FILE_DIR|FILE_NOFOLLOW)))goto fail;
		if(unlikely(!(alias=file_new_alias(root,parent,leaf)))){
			r=ENOMEM;
			goto fail;
		}
		if(unlikely(!(e=zalloc(sizeof(*e))))){
			r=ENOMEM;
			goto fail;
		}
		strlcpy(e->path,target_path,sizeof(e->path));
		e->fs=fs,fs=NULL;
		e->alias=alias,alias=NULL;
		e->flags=flags;
		e->mounting=true;
		spinlock_lock(&mount_lock);
		if(unlikely(mount_lookup_locked(ns,e->path)||mount_overlaps_unmount_locked(ns,e->path))){
			spinlock_unlock(&mount_lock);
			filesystem_unref(e->fs);
			file_unref(e->alias);
			free(e);
			r=EBUSY;
			goto fail;
		}
		e->id=next_mount_id++;
		if(unlikely(next_mount_id==0))next_mount_id=(UL(1)<<31)+1;
		mount_inherit_propagation_locked(ns,e);
		list_obj_add(&ns->mounts,&e->list);
		e->mounting=false;
		mount_generation++;
		spinlock_unlock(&mount_lock);
		mount_propagate_add(ns,e->path,e->alias,e->flags,
			e->propagation,e->peer);
		file_unref(parent),parent=NULL;
		file_unref(root),root=NULL;
	}
	return 0;
fail:
	if(parent)file_unref(parent);
	if(root)file_unref(root);
	if(alias)file_unref(alias);
	if(fs)filesystem_unref(fs);
	return r;
}

int filesystem_bind(file*source,file*target,bool recursive){
	int r;
	char source_path[FILE_PATH_MAX],target_path[FILE_PATH_MAX];
	file*alias;
	mount_entry*e;
	mnt_namespace*ns;
	if(unlikely(!source||!target))RET(EINVAL);
	if(unlikely(!(ns=mnt_ns_current())))RET(ENOENT);
	if(unlikely(!file_get_path(source,source_path,sizeof(source_path))||
		!file_get_path(target,target_path,sizeof(target_path)))){
		r=ENAMETOOLONG;
		goto done;
	}
	if(unlikely(!strcmp(target_path,"/"))){
		r=EBUSY;
		goto done;
	}
	if(source->type==FILE_FOLDER&&target->type!=FILE_FOLDER){
		r=ENOTDIR;
		goto done;
	}
	if(source->type!=FILE_FOLDER&&target->type==FILE_FOLDER){
		r=EINVAL;
		goto done;
	}
	if(unlikely(!source->fs||!source->fs->drv)){
		r=EINVAL;
		goto done;
	}
	spinlock_lock(&mount_lock);
	mount_entry*source_entry=mount_lookup_locked(ns,source_path);
	if(source_entry&&source_entry->propagation==MS_UNBINDABLE){
		spinlock_unlock(&mount_lock);
		r=EINVAL;
		goto done;
	}
	spinlock_unlock(&mount_lock);
	if(unlikely(!(alias=file_new_alias(source,target->parent,target->name)))){
		r=ENOMEM;
		goto done;
	}
	if(unlikely(!(e=zalloc(sizeof(*e))))){
		file_unref(alias);
		r=ENOMEM;
		goto done;
	}
	strlcpy(e->path,target_path,sizeof(e->path));
	e->fs=filesystem_ref(source->fs);
	e->alias=alias;
	e->flags=source->fs->mount_flags;
	e->propagation=MS_PRIVATE;
	if(source_entry)e->peer=source_entry->peer;
	e->mounting=true;
	spinlock_lock(&mount_lock);
	if(unlikely(mount_lookup_locked(ns,e->path)||mount_overlaps_unmount_locked(ns,e->path))){
		spinlock_unlock(&mount_lock);
		filesystem_unref(e->fs);
		file_unref(e->alias);
		free(e);
		r=EBUSY;
		goto done;
	}
	e->id=next_mount_id++;
	if(unlikely(next_mount_id==0))next_mount_id=(UL(1)<<31)+1;
	mount_inherit_propagation_locked(ns,e);
	list_obj_add(&ns->mounts,&e->list);
	e->mounting=false;
	mount_generation++;
	spinlock_unlock(&mount_lock);
	mount_propagate_add(ns,target_path,alias,e->flags,
		e->propagation,e->peer);
	notify_mount_change();
	log_info("bound %s on %s",source_path,target_path);
	if(recursive&&source->type==FILE_FOLDER)r=bind_descendant_mounts(ns,source_path,target_path);
	else r=0;
done:
	ns_put(&ns->ns);
	return r;
}

int filesystem_move(file*source,file*target){
	char source_path[FILE_PATH_MAX],target_path[FILE_PATH_MAX];
	file*root=NULL,*alias=NULL;
	mount_entry*e;
	mnt_namespace*ns;
	int r;
	if(unlikely(!source||!target))RET(EINVAL);
	if(unlikely(!(ns=mnt_ns_current())))RET(ENOENT);
	if(unlikely(!file_get_path(source,source_path,sizeof(source_path))||
		!file_get_path(target,target_path,sizeof(target_path)))){
		r=ENAMETOOLONG;
		goto done;
	}
	if(!strcmp(source_path,"/")||!strcmp(source_path,target_path)||
		mount_path_contains(source_path,target_path)||
		!target->parent||!target->name[0]){
		r=EINVAL;
		goto done;
	}
	root=file_ref(source);
	if(unlikely(!(alias=file_new_alias(root,target->parent,target->name)))){
		r=ENOMEM;
		goto done;
	}
	spinlock_lock(&mount_lock);
	if(unlikely(!(e=mount_lookup_locked(ns,source_path)))||e->mounting||e->unmounting||
		mount_lookup_locked(ns,target_path)){
		spinlock_unlock(&mount_lock);
		r=EINVAL;
		goto done;
	}
	if(unlikely(mount_overlaps_unmount_locked(ns,target_path))){
		spinlock_unlock(&mount_lock);
		r=EBUSY;
		goto done;
	}
	list_obj_strip(&ns->mounts,&e->list);
	strlcpy(e->path,target_path,sizeof(e->path));
	file*old=e->alias;
	e->alias=alias,alias=NULL;
	list_obj_add(&ns->mounts,&e->list);
	mount_generation++;
	spinlock_unlock(&mount_lock);
	if(old)file_unref(old);
	notify_mount_change();
	log_info("moved mount to %s",target_path);
	r=0;
done:
	if(root)file_unref(root);
	if(alias)file_unref(alias);
	ns_put(&ns->ns);
	return r;
}

int filesystem_pivot_root(file*new_root,file*put_old){
	char*storage=NULL,*new_path,*old_path,*put_path,*cwd_path;
	file*old_root=NULL,*cwd=NULL;
	fs_context*ctx=NULL;
	mount_entry*entry;
	mnt_namespace*ns;
	task*tsk=task_current();
	int r=0;
	if(unlikely(!new_root||!put_old||!tsk))RET(EINVAL);
	if(unlikely(new_root->type!=FILE_FOLDER||put_old->type!=FILE_FOLDER))
		RET(ENOTDIR);
	if(unlikely(!(ns=mnt_ns_current())))RET(ENOENT);
	if(unlikely(!(storage=malloc(4*FILE_PATH_MAX)))){
		r=ENOMEM;
		goto done;
	}
	new_path=storage,old_path=new_path+FILE_PATH_MAX;
	put_path=old_path+FILE_PATH_MAX,cwd_path=put_path+FILE_PATH_MAX;
	old_root=task_get_root(tsk);
	if(!old_root&&filesystem_get_root())old_root=file_ref(filesystem_get_root());
	if(unlikely(!old_root)){
		r=ENOENT;
		goto done;
	}
	if(unlikely(!file_get_path(new_root,new_path,FILE_PATH_MAX)||
		!file_get_path(put_old,put_path,FILE_PATH_MAX)||
		!file_get_path(old_root,old_path,FILE_PATH_MAX))){
		r=ENAMETOOLONG;
		goto done;
	}
	if(new_root==old_root||!strcmp(new_path,old_path)||
		!strcmp(new_path,put_path)){
		r=EBUSY;
		goto done;
	}
	if(!mount_path_contains(new_path,put_path)||!strcmp(new_path,put_path)){
		r=EINVAL;
		goto done;
	}
	spinlock_lock(&mount_lock);
	entry=mount_lookup_locked(ns,new_path);
	if(!entry||entry->mounting||entry->unmounting||strcmp(entry->path,new_path)||
		!mount_lookup_locked(ns,old_path)||mount_lookup_locked(ns,put_path)){
		spinlock_unlock(&mount_lock);
		r=EINVAL;
		goto done;
	}
	spinlock_unlock(&mount_lock);
	if(unlikely(!(ctx=task_fs_get(tsk)))){
		r=ENOENT;
		goto done;
	}
	/* Reattach the old root as a real mount edge below the new root. */
	if((r=filesystem_bind(old_root,put_old,false))!=0)goto done;
	cwd=fs_context_get_cwd(ctx);
	if(!cwd||!file_get_path_from_root(new_root,cwd,cwd_path,FILE_PATH_MAX)){
		if(cwd)file_unref(cwd);
		if(unlikely(!(cwd=file_ref(new_root)))){
			r=ENOMEM;
			goto done;
		}
	}
	if((r=fs_context_pivot(ctx,new_root,cwd))==0)
		log_info("pivoted root from %s to %s",old_path,new_path);
done:
	if(cwd)file_unref(cwd);
	if(ctx)fs_context_put(ctx);
	if(old_root)file_unref(old_root);
	ns_put(&ns->ns);
	free(storage);
	return r;
}

int filesystem_remount(file*at,uint64_t flags){
	char path[FILE_PATH_MAX];
	mount_entry*e;
	mnt_namespace*ns;
	int r;
	if(unlikely(!at||!(ns=mnt_ns_current())))RET(EINVAL);
	if(unlikely(!file_get_path(at,path,sizeof(path)))){
		ns_put(&ns->ns);
		return ENAMETOOLONG;
	}
	spinlock_lock(&mount_lock);
	if(unlikely(!(e=mount_lookup_locked(ns,path)))||e->mounting||e->unmounting){
		spinlock_unlock(&mount_lock);
		r=EINVAL;
	}else{
		e->flags=flags&~(uint64_t)MS_REMOUNT;
		if(e->fs)e->fs->mount_flags=e->flags;
		mount_generation++;
		spinlock_unlock(&mount_lock);
		notify_mount_change();
		r=0;
	}
	ns_put(&ns->ns);
	return r;
}

int filesystem_set_propagation(file*at,uint64_t flags,bool recursive){
	char path[FILE_PATH_MAX];
	mount_entry*e;
	mnt_namespace*ns;
	unsigned kind;
	list*l;
	int r=0;
	if(unlikely(!at||!(ns=mnt_ns_current())))RET(EINVAL);
	if(unlikely(!file_get_path(at,path,sizeof(path)))){
		ns_put(&ns->ns);
		return ENAMETOOLONG;
	}
	if(flags&MS_SHARED)kind=MS_SHARED;
	else if(flags&MS_SLAVE)kind=MS_SLAVE;
	else if(flags&MS_PRIVATE)kind=MS_PRIVATE;
	else if(flags&MS_UNBINDABLE)kind=MS_UNBINDABLE;
	else{
		ns_put(&ns->ns);
		return EINVAL;
	}
	spinlock_lock(&mount_lock);
	if(unlikely(!(e=mount_lookup_locked(ns,path)))||e->mounting||e->unmounting){
		r=EINVAL;
		goto unlock;
	}
	if((l=list_first(ns->mounts)))do{
		mount_entry*item=container_of(l,mount_entry,list);
		if(!strcmp(item->path,path)||
			(recursive&&mount_path_contains(path,item->path))){
			item->propagation=kind;
			if(kind==MS_SHARED){
				item->peer=next_peer_id++;
				if(!next_peer_id)next_peer_id=1;
			}else item->peer=0;
		}
	}while((l=list_next(l)));
	mount_generation++;
unlock:
	spinlock_unlock(&mount_lock);
	ns_put(&ns->ns);
	return r;
}

static int filesystem_mount_ex_ns(
	mnt_namespace*ns,
	file*at,const char*driver,const char*name,void*userdata,
	uint64_t flags,const char*options,filesystem**out
){
	int r;
	filesystem*fs,*old;
	void*old_data;
	fs_driver*drv;
	mount_entry*e;
	char mounted_at[FILE_PATH_MAX];
	if(unlikely(!ns||!at||!driver))RET(EINVAL);
	if(unlikely(at->type!=FILE_FOLDER))RET(ENOTDIR);
	if(unlikely(!(drv=fs_driver_lookup(driver))))RET(ENODEV);
	if(unlikely(!(e=zalloc(sizeof(mount_entry)))))RET(ENOMEM);
	if(unlikely(!file_get_path(at,e->path,sizeof(e->path)))){
		free(e);
		RET(ENAMETOOLONG);
	}
	// cheap early rejection, re-checked under the lock before inserting
	spinlock_lock(&mount_lock);
	old=mount_lookup_fs_locked(ns,e->path);
	spinlock_unlock(&mount_lock);
	if(unlikely(old)){
		// the lookup handed us a reference, give it straight back
		filesystem_unref(old);
		free(e);
		RET(EBUSY);
	}
	if(unlikely(!(fs=filesystem_new()))){
		free(e);
		RET(ENOMEM);
	}
	fs->drv=drv;
	fs->source=userdata;
	fs->userdata=NULL;
	fs->mount_flags=flags;
	strlcpy(fs->name,name?:driver,sizeof(fs->name));
	strlcpy(fs->source_name,name?:driver,sizeof(fs->source_name));
	if(options)strlcpy(fs->mount_options,options,sizeof(fs->mount_options));
	e->fs=fs,e->mounting=true,e->owner=true;
	e->flags=flags;
	spinlock_lock(&mount_lock);
	if(unlikely(mount_lookup_locked(ns,e->path)||mount_overlaps_unmount_locked(ns,e->path))){
		spinlock_unlock(&mount_lock);
		filesystem_unref(fs);
		free(e);
		RET(EBUSY);
	}
	e->id=next_mount_id++;
	if(unlikely(next_mount_id==0))next_mount_id=(UL(1)<<31)+1;
	mount_inherit_propagation_locked(ns,e);
	fs->mount_id=e->id;
	list_obj_add(&ns->mounts,&e->list);
	spinlock_unlock(&mount_lock);
	/*
	 * Hand the mount point to the driver so it can turn it into its root
	 * directory. This is also what every later lookup that lands on the
	 * mount point calls, so the two paths produce identical roots.
	 *
	 * The old filesystem is kept until that has succeeded: releasing it
	 * first and then failing would leave the directory with no filesystem
	 * at all, and every path below it unreachable.
	 */
	old=at->fs;
	old_data=at->userdata;
	at->fs=fs;
	at->userdata=NULL;
	if(drv->fs_mount&&unlikely((r=drv->fs_mount(fs,at))!=0)){
		at->fs=old;
		at->userdata=old_data;
		spinlock_lock(&mount_lock);
		list_obj_strip(&ns->mounts,&e->list);
		spinlock_unlock(&mount_lock);
		filesystem_unref(fs);
		free(e);
		RET(r);
	}
	// the mount succeeded, only now is the old filesystem finished with
	if(old){
		if(old->drv&&old->drv->fs_close&&old_data){
			void*keep=at->userdata;
			filesystem*keepfs=at->fs;
			// let the old driver release the state it attached
			at->fs=old,at->userdata=old_data;
			old->drv->fs_close(at);
			at->fs=keepfs,at->userdata=keep;
		}
		filesystem_unref(old);
	}
	// the table holds a reference of its own, independent of any handle
	filesystem_ref(fs);
	fs->mount=file_ref(at);
	spinlock_lock(&mount_lock);
	e->mounting=false;
	mount_inherit_propagation_locked(ns,e);
	mount_generation++;
	strlcpy(mounted_at,e->path,sizeof(mounted_at));
	spinlock_unlock(&mount_lock);
	if(out)*out=fs;
	mount_propagate_add(ns,mounted_at,at,e->flags,e->propagation,e->peer);
	notify_mount_change();
	log_info("mounted %s (%s) on %s",fs->name,drv->name,mounted_at);
	return 0;
}

int filesystem_mount_ex(
	file*at,const char*driver,const char*name,void*userdata,
	uint64_t flags,const char*options,filesystem**out
){
	mnt_namespace*ns;
	int r;
	if(unlikely(!(ns=mnt_ns_current())))RET(ENOENT);
	r=filesystem_mount_ex_ns(ns,at,driver,name,userdata,flags,options,out);
	ns_put(&ns->ns);
	return r;
}

int filesystem_mount(
	file*at,const char*driver,const char*name,void*userdata,filesystem**out
){
	return filesystem_mount_ex(at,driver,name,userdata,0,NULL,out);
}

static int filesystem_umount_ns(mnt_namespace*ns,file*at,bool replace_root){
	char path[FILE_PATH_MAX];
	mount_entry*e;
	filesystem*fs;
	file*alias=NULL;
	int r;
	uint64_t peer=0;
	if(unlikely(!ns||!at))RET(EINVAL);
	if(unlikely(!file_get_path(at,path,sizeof(path))))RET(EINVAL);
	/* A URL mount has no mount point: unmounting its root ends it. */
	if(at->fs&&at->fs->anonymous&&!replace_root){
		if(unlikely(strcmp(path,"/")))RET(EINVAL);
		return file_url_umount(at->fs);
	}
	/* The global root object has no replacement to reveal after detachment. */
	if(unlikely(!strcmp(path,"/")&&!replace_root))RET(EBUSY);
	spinlock_lock(&mount_lock);
	if(unlikely(!(e=mount_lookup_locked(ns,path)))||e->mounting||e->unmounting){
		spinlock_unlock(&mount_lock);
		RET(e?EBUSY:EINVAL);
	}
	/* A parent cannot disappear while mounts below it remain reachable. */
	if(unlikely(mount_has_descendant_locked(ns,e)||
		(!e->alias&&mount_has_external_refs_locked(e,at,false)))){
		spinlock_unlock(&mount_lock);
		RET(EBUSY);
	}
	e->unmounting=true;
	fs=filesystem_ref(e->fs);
	spinlock_unlock(&mount_lock);
	if(fs&&fs->drv&&fs->drv->fs_sync&&unlikely((r=fs->drv->fs_sync(fs))!=0)){
		spinlock_lock(&mount_lock);
		e=mount_lookup_locked(ns,path);
		if(e&&e->fs==fs)e->unmounting=false;
		spinlock_unlock(&mount_lock);
		filesystem_unref(fs);
		RET(r);
	}
	spinlock_lock(&mount_lock);
	e=mount_lookup_locked(ns,path);
	if(unlikely(!e||e->fs!=fs||e->mounting||!e->unmounting)){
		spinlock_unlock(&mount_lock);
		filesystem_unref(fs);
		RET(EBUSY);
	}
	/* Opens may have raced with writeback; child insertion is rechecked too. */
	if(unlikely(mount_has_descendant_locked(ns,e)||
		(!e->alias&&mount_has_external_refs_locked(e,at,true)))){
		e->unmounting=false;
		spinlock_unlock(&mount_lock);
		filesystem_unref(fs);
		RET(EBUSY);
	}
	list_obj_strip(&ns->mounts,&e->list);
	peer=e->peer;
	alias=e->alias;
	e->alias=NULL;
	mount_generation++;
	spinlock_unlock(&mount_lock);
	log_info("unmounting %s from %s",fs?fs->name:"?",path);
	if(fs){
		// break the cycle the mount point and the filesystem share
		if(e->owner&&fs->mount){
			file*m=fs->mount;
			fs->mount=NULL;
			file_unref(m);
		}
		// drop the table's own reference
		filesystem_unref(fs);
	}
	/* Drop the temporary reference acquired before syncing. */
	if(fs)filesystem_unref(fs);
	if(alias)file_unref(alias);
	free(e);
	if(peer)mount_propagate_remove(ns,peer);
	notify_mount_change();
	return 0;
}

int filesystem_umount(file*at){
	mnt_namespace*ns;
	int r;
	if(unlikely(!(ns=mnt_ns_current())))RET(ENOENT);
	r=filesystem_umount_ns(ns,at,false);
	ns_put(&ns->ns);
	return r;
}

int filesystem_umount2(file*at,unsigned flags){
	char base[FILE_PATH_MAX];
	file*detached=NULL;
	file*alias=NULL;
	filesystem*fs;
	mount_entry*e;
	mnt_namespace*ns;
	list*l;
	bool removed=false;
	uint64_t peer=0;
	int r;
	if(unlikely(!at||flags&~((unsigned)MNT_FORCE|MNT_DETACH|MNT_EXPIRE|
		UMOUNT_NOFOLLOW)))RET(EINVAL);
	if (unlikely(flags & MNT_FORCE))
		RET(EOPNOTSUPP);
	if(unlikely(!(ns=mnt_ns_current())))RET(ENOENT);
	if(unlikely(!file_get_path(at,base,sizeof(base)))){
		ns_put(&ns->ns);
		RET(ENAMETOOLONG);
	}
	if(flags&MNT_EXPIRE){
		spinlock_lock(&mount_lock);
		e=mount_lookup_locked(ns,base);
		if(!e){spinlock_unlock(&mount_lock);r=EINVAL;}
		else if(!e->expired){e->expired=true;spinlock_unlock(&mount_lock);r=EAGAIN;}
		else{e->expired=false;spinlock_unlock(&mount_lock);r=0;}
		if(r)goto done;
	}
	if(!(flags&MNT_DETACH)){
		r=filesystem_umount_ns(ns,at,false);
		goto done;
	}
	for(;;){
		e=NULL;
		spinlock_lock(&mount_lock);
		if((l=list_first(ns->mounts)))do{
			mount_entry*item=container_of(l,mount_entry,list);
			if(mount_path_contains(base,item->path)){
				e=item;
				break;
			}
		}while((l=list_next(l)));
		if(!e){
			spinlock_unlock(&mount_lock);
			break;
		}
		list_obj_strip(&ns->mounts,&e->list);
		fs=e->fs;
		alias=e->alias;
		peer=e->peer;
		e->alias=NULL;
		detached=NULL;
		if(e->owner&&fs&&fs->mount){
			detached=fs->mount;
			fs->mount=NULL;
		}
		mount_generation++;
		spinlock_unlock(&mount_lock);
		if(detached)file_unref(detached);
		if(alias)file_unref(alias);
		if(fs)filesystem_unref(fs);
		free(e);
		if(peer)mount_propagate_remove(ns,peer);
		removed=true;
	}
	r=removed?0:EINVAL;
done:
	ns_put(&ns->ns);
	return r;
}

int filesystem_replace_root(file*root){
	mnt_namespace*ns;
	int r;
	if(unlikely(!root||root!=filesystem_get_root()))RET(EINVAL);
	if(unlikely(!(ns=mnt_ns_current())))RET(ENOENT);
	r=filesystem_umount_ns(ns,root,true);
	ns_put(&ns->ns);
	return r;
}
