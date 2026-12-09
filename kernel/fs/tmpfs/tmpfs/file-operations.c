#include"tmpfs-private.h"
#include<kernel/fs/dcache.h>
#include<kernel/fs/tmpfs.h>
#include<kernel/mm/vma.h>
#include<kernel/fs/uio.h>
#include<kernel/fs/perm.h>
#include<kernel/task/signal.h>
#include<kernel/task/task-api.h>
#include<kernel/ns/capable.h>

static const char zero_page[PAGE_SIZE];

static fs_driver devtmpfs_driver;

static int tmpfs_read_folio(struct address_space*m,folio*f){
	tmpfs_node*n=m?m->private:NULL;
	tmpfs_super*sb;
	page*p;
	if(!n||!f)return EINVAL;
	sb=n->super;
	if(!sb)return EINVAL;
	spinlock_lock(&sb->lock);
	if(f->index*PAGE_SIZE>=n->size){
		spinlock_unlock(&sb->lock);
		return ENXIO;
	}
	p=tmpfs_node_page(n,f->index*PAGE_SIZE,false);
	if(p)page_ref_inc(p);
	spinlock_unlock(&sb->lock);
	if(p){
		memcpy(page_to_virt(f),page_to_virt(p),PAGE_SIZE);
		if(page_ref_dec(p)==0)free_page(p);
	}else memzero(page_to_virt(f),PAGE_SIZE);
	return 0;
}

const struct address_space_operations tmpfs_filemap_aops={
	.read_folio=tmpfs_read_folio,
};

static int tmpfs_close(file*fo){
	tmpfs_node*n;
	if(unlikely(!fo))RET(EINVAL);
	n=tmpfs_file_node(fo);
	fo->userdata=NULL;
	if(!n)return 0;
	tmpfs_node_unref(n);
	return 0;
}

static int tmpfs_read_iter(file*fo,struct iov_iter*iter,off_t*pos){
	size_t off,left,chunk,done=0;
	int r=0,range;
	page*p;
	tmpfs_node*n;
	tmpfs_super*sb=tmpfs_file_super(fo);
	if(unlikely(!fo||!iter))RET(EINVAL);
	if(unlikely(!sb||!(n=tmpfs_file_node(fo))))RET(EBADF);
	if(unlikely(n->type!=FILE_NORMAL))RET(EISDIR);
	off_t at=file_io_offset(fo,pos);
	if(unlikely(at<0))RET(EINVAL);
	spinlock_lock(&sb->lock);
	range=tmpfs_read_range_to_size((uint64_t)at,
		iov_iter_count(iter),n->size,SIZE_MAX,&off,&left);
	if(unlikely(range!=0)){
		spinlock_unlock(&sb->lock);
		RET(range);
	}
	spinlock_unlock(&sb->lock);
	while(iov_iter_count(iter)){
		if(signal_pending_fatal(task_current())){r=EINTR;break;}
		spinlock_lock(&sb->lock);
		if(off>=n->size){spinlock_unlock(&sb->lock);break;}
		left=MIN(iov_iter_count(iter),n->size-off);
		chunk=MIN(left,PAGE_SIZE-(off%PAGE_SIZE));
		p=tmpfs_node_page(n,off,false);
		bool cached=!p&&mm_file_cache_peek(n,off/PAGE_SIZE,NULL);
		if(!p&&cached)p=tmpfs_node_page(n,off,true);
		if(!p&&cached){
			spinlock_unlock(&sb->lock);
			r=ENOMEM;
			break;
		}
		if(p)page_ref_inc(p);
		spinlock_unlock(&sb->lock);
		size_t copied=copy_to_iter(p?page_to_virt(p)+(off%PAGE_SIZE):zero_page,chunk,iter);
		if(p&&page_ref_dec(p)==0)free_page(p);
		off+=copied,done+=copied;
		if(copied<chunk){r=EFAULT;break;}
	}
	file_io_advance(fo,pos,done);
	spinlock_lock(&sb->lock);
	if(!has_bit(fo->flags,FILE_NOATIME))tmpfs_node_touch(n,TMPFS_TIME_ACCESS);
	spinlock_unlock(&sb->lock);
	return r;
}

static int tmpfs_write_iter(file*fo,struct iov_iter*iter,off_t*pos){
	size_t off,left,chunk,done=0,start;
	int r=0,range;
	page*p;
	tmpfs_node*n;
	tmpfs_super*sb=tmpfs_file_super(fo);
	if(unlikely(!fo||!iter))RET(EINVAL);
	if(unlikely(!sb||!(n=tmpfs_file_node(fo))))RET(EBADF);
	if(unlikely(n->type!=FILE_NORMAL))RET(EISDIR);
	off_t at=file_io_offset(fo,pos);
	if(unlikely(at<0))RET(EINVAL);
	left=iov_iter_count(iter);
	spinlock_lock(&sb->lock);
	range=tmpfs_write_range_to_size((uint64_t)at,left,SIZE_MAX,&off);
	if(unlikely(range!=0)){
		spinlock_unlock(&sb->lock);
		RET(range);
	}
	if(unlikely(left>SIZE_MAX-off||left>(uint64_t)INT64_MAX-off)){
		spinlock_unlock(&sb->lock);
		RET(EFBIG);
	}
	spinlock_unlock(&sb->lock);
	start=off;
	size_t requested=left;
	void*buffer=malloc(requested);
	if(!buffer)return ENOMEM;
	struct iov_iter cursor=*iter;
	size_t copied=0;
	for(unsigned retries=0;copied<requested&&retries<8;retries++){
		size_t got=copy_from_iter((uint8_t*)buffer+copied,
			requested-copied,&cursor);
		copied+=got;
		if(copied<requested&&!got)task_yield();
	}
	if(!copied){free(buffer);RET(EFAULT);}
	if(copied<requested)r=EFAULT;
	left=copied;
	if((r=filemap_write_lock(&n->mapping))){free(buffer);return r;}
	while(left>0){
		if(signal_pending_fatal(task_current())){r=EINTR;break;}
		chunk=MIN(left,PAGE_SIZE-(off%PAGE_SIZE));
		spinlock_lock(&sb->lock);
		if(off+chunk>n->size){
			size_t available=sb->size_limit>sb->bytes?
				sb->size_limit-sb->bytes:0;
			size_t growth=off+chunk-n->size;
			if(growth>available){
				size_t permitted=n->size>SIZE_MAX-available?
					SIZE_MAX:n->size+available;
				chunk=off<permitted?MIN(chunk,permitted-off):0;
			}
			if(!chunk){
				spinlock_unlock(&sb->lock);
				r=ENOSPC;
				break;
			}
		}
		if(unlikely(!(p=tmpfs_node_page(n,off,true)))){
			spinlock_unlock(&sb->lock);
			r=ENOSPC;
			break;
		}
		page_ref_inc(p);
		size_t reserved=off+chunk>n->size?off+chunk-n->size:0;
		sb->bytes+=reserved;
		spinlock_unlock(&sb->lock);
		memcpy(page_to_virt(p)+(off%PAGE_SIZE),(uint8_t*)buffer+done,chunk);
		if(page_ref_dec(p)==0)free_page(p);
		off+=chunk,done+=chunk,left-=chunk;
		spinlock_lock(&sb->lock);
		sb->bytes-=reserved;
		if(off>n->size){
			sb->bytes+=off-n->size;
			n->size=off;
		}
		spinlock_unlock(&sb->lock);
	}
	spinlock_lock(&sb->lock);
	if(done)tmpfs_node_touch(n,TMPFS_TIME_MODIFY);
	spinlock_unlock(&sb->lock);
	if(done)filemap_write_end_locked(&n->mapping,start,off);
	filemap_write_unlock(&n->mapping);
	free(buffer);
	iov_iter_advance(iter,done);
	file_io_advance(fo,pos,done);
	return done?0:r;
}

static int tmpfs_truncate(file*fo,uint64_t size){
	tmpfs_node*n;
	tmpfs_super*sb=tmpfs_file_super(fo);
	if(unlikely(!fo))RET(EINVAL);
	if(fo->url_view)RET(EROFS);
	if(unlikely(!sb||!(n=tmpfs_file_node(fo))))RET(EBADF);
	if(unlikely(n->type!=FILE_NORMAL))RET(EISDIR);
	int r=filemap_truncate_lock(&n->mapping);
	if(r)return r;
	spinlock_lock(&sb->lock);
	uint64_t old_size=n->size;
	if(size>old_size&&size<=SIZE_MAX&&
		size-old_size>sb->size_limit-sb->bytes){
		spinlock_unlock(&sb->lock);
		filemap_truncate_unlock(&n->mapping);
		RET(ENOSPC);
	}
	tmpfs_node_truncate(sb,n,size);
	tmpfs_node_touch(n,TMPFS_TIME_MODIFY);
	spinlock_unlock(&sb->lock);
	r=filemap_truncate_locked(&n->mapping,size);
	filemap_truncate_unlock(&n->mapping);
	fo->mapping_truncate_done=true;
	return r;
}

static int tmpfs_get_times(file*fo,file_times*times){
	tmpfs_node*n;
	if(unlikely(!fo||!times))RET(EINVAL);
	if(unlikely(!(n=tmpfs_file_node(fo))))RET(EBADF);
	*times=n->times;
	return 0;
}

static int tmpfs_get_size(file*fo,size_t*size){
	tmpfs_node*n;
	if(unlikely(!fo||!size))RET(EINVAL);
	if(unlikely(!(n=tmpfs_file_node(fo))))RET(EBADF);
	if(unlikely(n->size>SIZE_MAX))RET(EOVERFLOW);
	*size=(size_t)n->size;
	return 0;
}

static int tmpfs_get_size64(file*fo,uint64_t*size){
	tmpfs_node*n;
	if(unlikely(!fo||!size))RET(EINVAL);
	if(unlikely(!(n=tmpfs_file_node(fo))))RET(EBADF);
	*size=n->size;
	return 0;
}

static int tmpfs_readdir(file*fo,size_t index,char*name,size_t len,file_dirent_info*info){
	list*l;
	size_t i;
	tmpfs_node*n;
	tmpfs_super*sb=tmpfs_file_super(fo);
	if(unlikely(!fo||!name))RET(EINVAL);
	if(unlikely(!sb||!(n=tmpfs_file_node(fo))))RET(EBADF);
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
		info->ino=c->ino;
		info->type=file_type_to_dtype(c->type);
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
	tmpfs_node*n,*parent;
	tmpfs_super*sb=tmpfs_file_super(fo);
	if(unlikely(!fo))RET(EINVAL);
	if(unlikely(!sb||!(n=tmpfs_file_node(fo))))RET(EBADF);
	if(unlikely(!n->parent))RET(EBUSY);
	spinlock_lock(&sb->lock);
	if(unlikely(!n->parent)){
		spinlock_unlock(&sb->lock);
		RET(EBUSY);
	}
	parent=fo->parent?tmpfs_file_node(fo->parent):NULL;
	if(unlikely(!parent||n->parent!=parent||
		tmpfs_node_lookup(parent,fo->name)!=n)){
		spinlock_unlock(&sb->lock);
		RET(ENOENT);
	}
	// a folder has to be empty before it can go
	if(n->type==FILE_FOLDER&&n->children){
		spinlock_unlock(&sb->lock);
		RET(ENOTEMPTY);
	}
	tmpfs_dir_del(n->parent,n);
	n->parent=NULL;
	if(sb->nodes>0)sb->nodes--;
	spinlock_unlock(&sb->lock);
	/*
	 * Drop the reference the parent held. Handles that are still open keep
	 * the node alive until they close, which is what makes unlinking an
	 * open file safe.
	 */
	tmpfs_node_unref(n);
	return 0;
}

int tmpfs_replace_devices_atomic(file*root,file*const*files,size_t count,
	const tmpfs_device_spec*devices,size_t added){
	tmpfs_super*sb;
	filesystem*fs;
	tmpfs_node*dir,**prepared=NULL;
	bool mutation=false;
	int r=0;
	if((count&&!files)||(added&&!devices)||!root||!(fs=root->fs)||
	   fs->drv!=&devtmpfs_driver||!(sb=tmpfs_file_super(root))||
	   !(dir=tmpfs_file_node(root))||dir->type!=FILE_FOLDER)return EINVAL;
	if(fs->mount_flags&MS_RDONLY)return EROFS;
	if(added&&!(prepared=calloc(added,sizeof(*prepared))))return ENOMEM;
	for(size_t i=0;i<added;i++){
		const tmpfs_device_spec*device=&devices[i];
		if(!device->name||!*device->name||strlen(device->name)>=FILE_NAME_MAX||
		   strchr(device->name,'/')||(device->type!=FILE_BLOCK&&device->type!=FILE_CHAR)){
			r=EINVAL;goto out;
		}
		prepared[i]=tmpfs_node_new(device->name,device->type,device->mode,0);
		if(!prepared[i]){r=ENOMEM;goto out;}
		prepared[i]->super=sb;
		tmpfs_super_ref(sb);
		prepared[i]->rdev=device->rdev;
		prepared[i]->uid=device->uid;
		prepared[i]->gid=device->gid;
	}
	if((r=dcache_mutation_begin(fs))!=0)goto out;
	mutation=true;
	spinlock_lock(&sb->lock);
	for(size_t i=0;i<count;i++){
		file*fo=files[i];
		tmpfs_node*n;
		if(!fo||fo->fs!=fs||fo->alias_of||!fo->parent||fo->parent->fs!=fs||
		   !(n=tmpfs_file_node(fo))||!n->parent||n->parent!=tmpfs_file_node(fo->parent)||
		   strcmp(n->name,fo->name)||tmpfs_node_lookup(n->parent,n->name)!=n||
		   (n->type!=FILE_CHAR&&n->type!=FILE_BLOCK)){
			r=EBUSY;
			break;
		}
		for(size_t j=0;j<i;j++)if(tmpfs_file_node(files[j])==n){r=EINVAL;break;}
		if(r)break;
	}
	if(!r&&added>sb->nodes_limit-(sb->nodes-count))r=ENOSPC;
	for(size_t i=0;!r&&i<added;i++){
		tmpfs_node*existing=tmpfs_node_lookup(dir,prepared[i]->name);
		if(existing){
			bool removing=false;
			for(size_t j=0;j<count;j++)if(tmpfs_file_node(files[j])==existing){removing=true;break;}
			if(!removing)r=EEXIST;
		}
		for(size_t j=0;!r&&j<i;j++)if(!strcmp(prepared[i]->name,prepared[j]->name))r=EINVAL;
	}
	if(!r)for(size_t i=0;i<count;i++){
		tmpfs_node*n=tmpfs_file_node(files[i]);
		tmpfs_dir_del(n->parent,n);
		n->parent=NULL;
		if(sb->nodes>0)sb->nodes--;
		if(sb->bytes>=n->size)sb->bytes-=n->size;
	}
	if(!r)for(size_t i=0;i<added;i++){
		tmpfs_node*n=prepared[i];
		n->ino=sb->next_ino++;
		if(!sb->next_ino)sb->next_ino=2;
		n->parent=dir;
		tmpfs_dir_add(dir,n);
		sb->nodes++;
		prepared[i]=NULL;
	}
	spinlock_unlock(&sb->lock);
	dcache_mutation_end(fs);
	mutation=false;
	if(!r)for(size_t i=0;i<count;i++)tmpfs_node_unref(tmpfs_file_node(files[i]));
out:
	if(mutation)dcache_mutation_end(fs);
	for(size_t i=0;i<added;i++)if(prepared[i])tmpfs_node_unref(prepared[i]);
	free(prepared);
	return r;
}

int tmpfs_remove_files_atomic(file*const*files,size_t count){
	if(!files||!count||!files[0])return EINVAL;
	return tmpfs_replace_devices_atomic(files[0]->parent,files,count,NULL,0);
}
static int tmpfs_move(file*fo,file*folder){
	tmpfs_node*n,*dir;
	tmpfs_super*sb=tmpfs_file_super(fo);
	if(unlikely(!fo||!folder))RET(EINVAL);
	if(unlikely(!sb||!(n=tmpfs_file_node(fo))||!(dir=tmpfs_file_node(folder))))RET(EBADF);
	if(fo->alias_of)n=tmpfs_file_node(fo->alias_of);
	if(folder->alias_of)dir=tmpfs_file_node(folder->alias_of);
	if(unlikely(dir->type!=FILE_FOLDER))RET(ENOTDIR);
	if(unlikely(!n->parent))RET(EBUSY);
	spinlock_lock(&sb->lock);
	if(unlikely(!n->parent)){
		spinlock_unlock(&sb->lock);
		RET(EBUSY);
	}
	if(n->type==FILE_FOLDER){
		for(tmpfs_node*parent=dir;parent;parent=parent->parent)
			if(parent==n){
				spinlock_unlock(&sb->lock);
				RET(EINVAL);
			}
	}
	if(unlikely(tmpfs_node_lookup(dir,n->name))){
		spinlock_unlock(&sb->lock);
		RET(EEXIST);
	}
	tmpfs_dir_del(n->parent,n);
	n->parent=dir;
	tmpfs_dir_add(dir,n);
	spinlock_unlock(&sb->lock);
	return 0;
}

static int tmpfs_rename(file*fo,file*folder,const char*name,file*target,unsigned flags){
	tmpfs_node*n,*dir,*old;
	tmpfs_super*sb=tmpfs_file_super(fo);
	if(unlikely(!fo||!folder||!name||!name[0]))RET(EINVAL);
	if(unlikely(!sb||!(n=tmpfs_file_node(fo))||!(dir=tmpfs_file_node(folder))))RET(EBADF);
	if(unlikely(dir->type!=FILE_FOLDER))RET(ENOTDIR);
	if(unlikely(!n->parent))RET(EBUSY);
	spinlock_lock(&sb->lock);
	if(unlikely(!n->parent)){
		spinlock_unlock(&sb->lock);
		RET(EBUSY);
	}
	if(n->type==FILE_FOLDER){
		for(tmpfs_node*parent=dir;parent;parent=parent->parent)
			if(parent==n){
				spinlock_unlock(&sb->lock);
				RET(EINVAL);
			}
	}
	old=tmpfs_node_lookup(dir,name);
	if(old&&(flags&FILE_RENAME_NOREPLACE)){
		spinlock_unlock(&sb->lock);
		RET(EEXIST);
	}
	if(old&&old!=n){
		perm_cred cred;
		perm_cred_current(&cred);
		int target_r=file_rename_target_check_cred(
			&cred,dir->uid,dir->mode,old->uid);
		if(target_r){
			spinlock_unlock(&sb->lock);
			RET(target_r);
		}
	}
	if(flags&FILE_RENAME_EXCHANGE){
		tmpfs_node*parent=n->parent;
		if(!old||old!=tmpfs_file_node(target)||parent!=tmpfs_file_node(fo->parent)||strcmp(n->name,fo->name)){
			spinlock_unlock(&sb->lock);
			RET(ENOENT);
		}
		for(tmpfs_node*at=parent;at;at=at->parent)if(at==old){
			spinlock_unlock(&sb->lock);
			RET(EINVAL);
		}
		if(old!=n){
			tmpfs_dir_del(parent,n);
			tmpfs_dir_del(dir,old);
			strlcpy(old->name,n->name,sizeof(old->name));
			strlcpy(n->name,name,sizeof(n->name));
			old->parent=parent,n->parent=dir;
			tmpfs_dir_add(parent,old);
			tmpfs_dir_add(dir,n);
		}
		spinlock_unlock(&sb->lock);
		return 0;
	}
	if(old&&old!=n){
		if(old->type==FILE_FOLDER&&old->children){
			spinlock_unlock(&sb->lock);
			RET(ENOTEMPTY);
		}
		if((old->type==FILE_FOLDER)!=(n->type==FILE_FOLDER)){
			spinlock_unlock(&sb->lock);
			RET(old->type==FILE_FOLDER?EISDIR:ENOTDIR);
		}
		tmpfs_dir_del(dir,old);
		old->parent=NULL;
		if(sb->nodes>0)sb->nodes--;
	}
	tmpfs_dir_del(n->parent,n);
	strlcpy(n->name,name,sizeof(n->name));
	n->parent=dir;
	tmpfs_dir_add(dir,n);
	strlcpy(fo->name,name,sizeof(fo->name));
	spinlock_unlock(&sb->lock);
	if(old&&old!=n)tmpfs_node_unref(old);
	return 0;
}

/*
 * A mapping is just the address of the page holding the offset, so it can
 * only cover one page and cannot straddle a boundary. That is enough for the
 * loader, and it means no copy is made.
 */
static int tmpfs_map_common(
	file*fo,uintptr_t*addr,off_t off,size_t len,file_flag flag,page**held
){
	page*p;
	tmpfs_node*n;
	tmpfs_super*sb=tmpfs_file_super(fo);
	if(unlikely(!fo||!addr))RET(EINVAL);
	if(unlikely(!sb||!(n=tmpfs_file_node(fo))))RET(EBADF);
	if(unlikely(n->type!=FILE_NORMAL))RET(EISDIR);
	if(unlikely(off<0))RET(EINVAL);
	if(unlikely((off%PAGE_SIZE)+len>PAGE_SIZE))RET(ENOTSUP);
	spinlock_lock(&sb->lock);
	size_t mapped;
	if(unlikely(tmpfs_offset_to_size((uint64_t)off,SIZE_MAX,&mapped)!=0)){
		spinlock_unlock(&sb->lock);
		RET(EOVERFLOW);
	}
	if(unlikely(mapped>=n->size||len>n->size-mapped)){
		spinlock_unlock(&sb->lock);
		RET(EINVAL);
	}
	p=tmpfs_node_page(n,mapped,has_bit(flag,FILE_WRITE));
	if(p&&held){
		if(unlikely(page_ref_inc(p)<=1)){
			spinlock_unlock(&sb->lock);
			RET(EFAULT);
		}
		*held=p;
	}
	spinlock_unlock(&sb->lock);
	if(unlikely(!p))RET(ENOENT);
	*addr=(uintptr_t)page_to_virt(p)+(mapped%PAGE_SIZE);
	return 0;
}

static int tmpfs_map(file*fo,uintptr_t*addr,off_t off,size_t len,file_flag flag){
	return tmpfs_map_common(fo,addr,off,len,flag,NULL);
}

static int tmpfs_map_ref(
	file*fo,uintptr_t*addr,off_t off,size_t len,file_flag flag,page**held
){
	if(unlikely(!held))RET(EINVAL);
	*held=NULL;
	return tmpfs_map_common(fo,addr,off,len,flag,held);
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
	.fs_open_inode=tmpfs_open_inode,
	.fs_inode_get=tmpfs_inode_get,
	.fs_inode_put=tmpfs_inode_put,
	.name="tmpfs",
	.buffered_direct_io=true,
	.supports_acl=true,
	.sign=0x01021994,
	.accepts_options=true,
	.fs_mount=tmpfs_mount,
	.fs_umount=tmpfs_umount,
	.fs_statfs=tmpfs_statfs,
	.fs_open=tmpfs_open,
	.fs_create=tmpfs_create,
	.fs_mknod=tmpfs_mknod,
	.fs_symlink=tmpfs_symlink,
	.fs_readlink=tmpfs_readlink,
	.fs_close=tmpfs_close,
	.fs_read_iter=tmpfs_read_iter,
	.fs_write_iter=tmpfs_write_iter,
	.fs_truncate=tmpfs_truncate,
	.fs_readdir=tmpfs_readdir,
	.fs_remove=tmpfs_remove,
	.fs_move=tmpfs_move,
	.fs_rename=tmpfs_rename,
	.fs_get_size=tmpfs_get_size,.fs_get_size64=tmpfs_get_size64,
	.fs_get_times=tmpfs_get_times,
	.fs_get_metadata=tmpfs_get_metadata,
	.fs_set_metadata=tmpfs_set_metadata,
	.fs_get_label=tmpfs_get_label,
	.fs_set_label=tmpfs_set_label,
	.fs_map=tmpfs_map,
	.fs_map_ref=tmpfs_map_ref,
	.fs_get_perm=tmpfs_get_perm,
	.fs_get_security=tmpfs_get_security,.fs_set_security=tmpfs_set_security,
	.fs_set_perm=tmpfs_set_perm,
	.fs_get_default_acl=tmpfs_get_default_acl,
	.fs_set_default_acl=tmpfs_set_default_acl,
	.fs_getxattr=tmpfs_getxattr,
	.fs_setxattr=tmpfs_setxattr,
	.fs_listxattr=tmpfs_listxattr,
	.fs_removexattr=tmpfs_removexattr,
};

static fs_driver devtmpfs_driver={
	.fs_open_inode=tmpfs_open_inode,
	.fs_inode_get=tmpfs_inode_get,
	.fs_inode_put=tmpfs_inode_put,
	.name="devtmpfs",
	.supports_acl=true,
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
	.fs_read_iter=tmpfs_read_iter,
	.fs_write_iter=tmpfs_write_iter,
	.fs_truncate=tmpfs_truncate,
	.fs_readdir=tmpfs_readdir,
	.fs_remove=tmpfs_remove,
	.fs_move=tmpfs_move,
	.fs_rename=tmpfs_rename,
	.fs_get_size=tmpfs_get_size,.fs_get_size64=tmpfs_get_size64,
	.fs_get_times=tmpfs_get_times,
	.fs_map=tmpfs_map,
	.fs_map_ref=tmpfs_map_ref,
	// device nodes are given to users and groups like any file
	.fs_get_perm=tmpfs_get_perm,
	.fs_get_security=tmpfs_get_security,.fs_set_security=tmpfs_set_security,
	.fs_set_perm=tmpfs_set_perm,
};

REGISTER_FILESYSTEM_DRIVER(tmpfs_driver);
REGISTER_FILESYSTEM_DRIVER(devtmpfs_driver);

int tmpfs_create_anon_file(size_t size,file**out){
	filesystem*fs;
	file*root=NULL,*fo=NULL;
	int r;
	if(unlikely(!out||!size||size>SIZE_MAX-(PAGE_SIZE-1)))RET(EINVAL);
	*out=NULL;
	size=round_up(size,PAGE_SIZE);
	if(unlikely(!(fs=filesystem_new())))return ENOMEM;
	fs->anonymous=true;
	fs->drv=&tmpfs_driver;
	strlcpy(fs->name,"tmpfs",sizeof(fs->name));
	if(unlikely(!(root=file_new()))){
		filesystem_unref(fs);
		RET(ENOMEM);
	}
	root->fs=filesystem_ref(fs);
	root->type=FILE_FOLDER;
	root->mode=0700;
	root->flags=FILE_READ|FILE_WRITE;
	if((r=tmpfs_mount(fs,root)))goto fail;
	if((r=tmpfs_create(
		root,&fo,"anonymous",FILE_READ|FILE_WRITE,0600
	)))goto fail;
	fo->flags=FILE_READ|FILE_WRITE;
	if((r=tmpfs_truncate(fo,size)))goto fail;
	file_unref(root);
	filesystem_unref(fs);
	*out=fo;
	return 0;
fail:
	if(fo)file_unref(fo);
	if(root)file_unref(root);
	filesystem_unref(fs);
	return r;
}
