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
	else if(tmpfs_node_page_away(n,f->index*PAGE_SIZE)){
		spinlock_unlock(&sb->lock);
		return ENOMEM;
	}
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
		if(!p&&tmpfs_node_page_away(n,off)){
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

/* A write of any size is taken from the caller in pieces no larger than this. */
#define TMPFS_WRITE_PIECE (64U*1024U)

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
	size_t requested=left,capacity=MIN(requested,(size_t)TMPFS_WRITE_PIECE);
	void*buffer=NULL;
	/* Fragmented memory only makes the pieces smaller. */
	while(capacity>PAGE_SIZE&&!(buffer=mm_slab_alloc_flags(capacity,0)))capacity/=2;
	if(!buffer)buffer=malloc(capacity);
	if(!buffer)return ENOMEM;
	struct iov_iter cursor=*iter;
	/*
	 * The caller's pages are read without the mapping lock, which their fault
	 * may take, and the caller holds off other writers for the whole write.
	 */
	while(done<requested&&!r){
		size_t wanted=MIN(requested-done,capacity),copied=0,taken=0;
		for(unsigned retries=0;copied<wanted&&retries<8;retries++){
			size_t got=copy_from_iter((uint8_t*)buffer+copied,
				wanted-copied,&cursor);
			copied+=got;
			if(copied<wanted&&!got)task_yield();
		}
		if(!copied){r=EFAULT;break;}
		if(copied<wanted)r=EFAULT;
		left=copied;start=off;
		int locked=filemap_write_lock(&n->mapping);
		if(locked){r=locked;break;}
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
			memcpy(page_to_virt(p)+(off%PAGE_SIZE),(uint8_t*)buffer+taken,chunk);
			if(page_ref_dec(p)==0)free_page(p);
			off+=chunk,done+=chunk,taken+=chunk,left-=chunk;
			spinlock_lock(&sb->lock);
			sb->bytes-=reserved;
			if(off>n->size){
				sb->bytes+=off-n->size;
				n->size=off;
			}
			spinlock_unlock(&sb->lock);
		}
		spinlock_lock(&sb->lock);
		if(taken)tmpfs_node_touch(n,TMPFS_TIME_MODIFY);
		spinlock_unlock(&sb->lock);
		if(taken)filemap_write_end_locked(&n->mapping,start,off);
		filemap_write_unlock(&n->mapping);
		/* What did not fit ends the write. */
		if(taken<copied)break;
	}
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

static int tmpfs_get_nlink(file*fo,unsigned*links){
	tmpfs_node*n;
	tmpfs_super*sb=tmpfs_file_super(fo);
	if(unlikely(!fo||!links))RET(EINVAL);
	if(unlikely(!sb||!(n=tmpfs_file_node(fo))))RET(EBADF);
	spinlock_lock(&sb->lock);
	*links=n->names;
	// a directory also counts itself and the parent links of those in it
	if(n->type==FILE_FOLDER&&(n->names||n==sb->root))*links=2+n->subdirs;
	spinlock_unlock(&sb->lock);
	return 0;
}

static int tmpfs_readdir(file*fo,size_t index,char*name,size_t len,file_dirent_info*info){
	tmpfs_node*n;
	tmpfs_dirent*c;
	tmpfs_super*sb=tmpfs_file_super(fo);
	if(unlikely(!fo||!name))RET(EINVAL);
	if(unlikely(!sb||!(n=tmpfs_file_node(fo))))RET(EBADF);
	if(unlikely(n->type!=FILE_FOLDER))RET(ENOTDIR);
	spinlock_lock(&sb->lock);
	if((c=tmpfs_dir_next(n,index))){
		strlcpy(name,c->name,len);
		info->ino=c->inode->ino;
		info->type=file_type_to_dtype(c->inode->type);
		info->next=(size_t)c->offset+1;
	}
	spinlock_unlock(&sb->lock);
	if(!c)RET(ENOENT);
	return 0;
}

/*
 * The entry a handle was opened by, under the superblock lock. A file can have
 * other names, so one that lost this name is not found through them.
 */
static int file_dirent(file*fo,tmpfs_node**dir,tmpfs_dirent**entry){
	tmpfs_node*n=tmpfs_file_node(fo);
	if(unlikely(!n->names))return ENOENT;
	*dir=fo->parent?tmpfs_file_node(fo->parent):NULL;
	*entry=*dir?tmpfs_dir_lookup(*dir,fo->name):NULL;
	return *entry&&(*entry)->inode==n?0:ENOENT;
}

static int tmpfs_link(file*source,file*parent,const char*name){
	int r=0;
	tmpfs_node*n,*dir;
	tmpfs_dirent*entry;
	tmpfs_super*sb=tmpfs_file_super(parent);
	if(unlikely(!source||!parent||!name||!name[0]))RET(EINVAL);
	if(unlikely(!sb||!(n=tmpfs_file_node(source))||!(dir=tmpfs_file_node(parent))))RET(EBADF);
	if(unlikely(n->super!=sb))RET(EXDEV);
	if(unlikely(n->type==FILE_FOLDER))RET(EPERM);
	if(unlikely(!(entry=tmpfs_dirent_new(name,n))))RET(ENOMEM);
	spinlock_lock(&sb->lock);
	if(tmpfs_dir_lookup(dir,name))r=EEXIST;
	// a file or directory whose last name went does not come back
	else if(!n->names||(!dir->names&&dir!=sb->root))r=ENOENT;
	else if(sb->nodes>=sb->nodes_limit)r=ENOSPC;
	else{
		tmpfs_node_ref(n);
		tmpfs_dir_add(dir,entry);
		sb->nodes++;
		tmpfs_node_touch(n,TMPFS_TIME_CHANGE);
		tmpfs_node_touch(dir,TMPFS_TIME_MODIFY);
	}
	spinlock_unlock(&sb->lock);
	if(r){
		free(entry);
		RET(r);
	}
	return 0;
}

static int tmpfs_remove(file*fo){
	int r;
	tmpfs_node*n,*parent;
	tmpfs_dirent*entry;
	tmpfs_super*sb=tmpfs_file_super(fo);
	if(unlikely(!fo))RET(EINVAL);
	if(unlikely(!sb||!(n=tmpfs_file_node(fo))))RET(EBADF);
	spinlock_lock(&sb->lock);
	if(unlikely((r=file_dirent(fo,&parent,&entry))!=0)){
		spinlock_unlock(&sb->lock);
		RET(r);
	}
	// a folder has to be empty before it can go
	if(n->type==FILE_FOLDER&&n->children){
		spinlock_unlock(&sb->lock);
		RET(ENOTEMPTY);
	}
	tmpfs_dir_del(parent,entry);
	tmpfs_name_uncharge(sb,n);
	tmpfs_node_touch(n,TMPFS_TIME_CHANGE);
	spinlock_unlock(&sb->lock);
	free(entry);
	/*
	 * Drop the reference the entry held. Other names keep the node, and so
	 * do handles that are still open until they close, which is what makes
	 * unlinking an open file safe.
	 */
	tmpfs_node_unref(n);
	return 0;
}

int tmpfs_replace_devices_atomic(file*root,file*const*files,size_t count,
	const tmpfs_device_spec*devices,size_t added){
	tmpfs_super*sb;
	filesystem*fs;
	tmpfs_node*dir;
	tmpfs_dirent**prepared=NULL;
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
		tmpfs_node*n=tmpfs_node_new(device->type,device->mode,0);
		if(!n){r=ENOMEM;goto out;}
		n->super=sb;
		tmpfs_super_ref(sb);
		n->rdev=device->rdev;
		n->uid=device->uid;
		n->gid=device->gid;
		if(!(prepared[i]=tmpfs_dirent_new(device->name,n))){
			tmpfs_node_unref(n);
			r=ENOMEM;goto out;
		}
	}
	if((r=dcache_mutation_begin(fs))!=0)goto out;
	mutation=true;
	spinlock_lock(&sb->lock);
	for(size_t i=0;i<count;i++){
		file*fo=files[i];
		tmpfs_node*n,*parent;
		tmpfs_dirent*entry;
		if(!fo||fo->fs!=fs||fo->alias_of||!fo->parent||fo->parent->fs!=fs||
		   !(n=tmpfs_file_node(fo))||file_dirent(fo,&parent,&entry)||
		   (n->type!=FILE_CHAR&&n->type!=FILE_BLOCK)){
			r=EBUSY;
			break;
		}
		for(size_t j=0;j<i;j++)if(tmpfs_file_node(files[j])==n){r=EINVAL;break;}
		if(r)break;
	}
	// those removed go as soon as the caller closes them
	if(!r&&sb->nodes-count+added>sb->nodes_limit)r=ENOSPC;
	for(size_t i=0;!r&&i<added;i++){
		tmpfs_dirent*existing=tmpfs_dir_lookup(dir,prepared[i]->name);
		if(existing){
			bool removing=false;
			for(size_t j=0;j<count;j++)if(tmpfs_file_node(files[j])==existing->inode){removing=true;break;}
			if(!removing)r=EEXIST;
		}
		for(size_t j=0;!r&&j<i;j++)if(!strcmp(prepared[i]->name,prepared[j]->name))r=EINVAL;
	}
	if(!r)for(size_t i=0;i<count;i++){
		tmpfs_node*n=tmpfs_file_node(files[i]),*parent;
		tmpfs_dirent*entry;
		if(file_dirent(files[i],&parent,&entry))continue;
		tmpfs_dir_del(parent,entry);
		free(entry);
		tmpfs_name_uncharge(sb,n);
		if(sb->bytes>=n->size)sb->bytes-=n->size;
	}
	if(!r)for(size_t i=0;i<added;i++){
		prepared[i]->inode->ino=sb->next_ino++;
		if(!sb->next_ino)sb->next_ino=2;
		tmpfs_dir_add(dir,prepared[i]);
		prepared[i]->inode->charged=true;
		sb->nodes++;
		prepared[i]=NULL;
	}
	spinlock_unlock(&sb->lock);
	dcache_mutation_end(fs);
	mutation=false;
	if(!r)for(size_t i=0;i<count;i++)tmpfs_node_unref(tmpfs_file_node(files[i]));
out:
	if(mutation)dcache_mutation_end(fs);
	for(size_t i=0;i<added;i++)if(prepared[i]){
		tmpfs_node_unref(prepared[i]->inode);
		free(prepared[i]);
	}
	free(prepared);
	return r;
}

int tmpfs_remove_files_atomic(file*const*files,size_t count){
	if(!files||!count||!files[0])return EINVAL;
	return tmpfs_replace_devices_atomic(files[0]->parent,files,count,NULL,0);
}
static int tmpfs_move(file*fo,file*folder){
	int r;
	tmpfs_node*n,*dir,*from;
	tmpfs_dirent*entry;
	tmpfs_super*sb=tmpfs_file_super(fo);
	if(unlikely(!fo||!folder))RET(EINVAL);
	if(unlikely(!sb||!(n=tmpfs_file_node(fo))||!(dir=tmpfs_file_node(folder))))RET(EBADF);
	if(fo->alias_of)fo=fo->alias_of,n=tmpfs_file_node(fo);
	if(folder->alias_of)dir=tmpfs_file_node(folder->alias_of);
	if(unlikely(dir->type!=FILE_FOLDER))RET(ENOTDIR);
	spinlock_lock(&sb->lock);
	if(unlikely((r=file_dirent(fo,&from,&entry))!=0)){
		spinlock_unlock(&sb->lock);
		RET(r);
	}
	if(n->type==FILE_FOLDER){
		for(tmpfs_node*parent=dir;parent;parent=parent->parent)
			if(parent==n){
				spinlock_unlock(&sb->lock);
				RET(EINVAL);
			}
	}
	if(unlikely(tmpfs_dir_lookup(dir,entry->name))){
		spinlock_unlock(&sb->lock);
		RET(EEXIST);
	}
	tmpfs_dir_del(from,entry);
	tmpfs_dir_add(dir,entry);
	spinlock_unlock(&sb->lock);
	return 0;
}

static int tmpfs_rename(file*fo,file*folder,const char*name,file*target,unsigned flags){
	int r;
	tmpfs_node*n,*dir,*from,*old=NULL;
	tmpfs_dirent*entry,*at;
	tmpfs_super*sb=tmpfs_file_super(fo);
	if(unlikely(!fo||!folder||!name||!name[0]))RET(EINVAL);
	if(unlikely(!sb||!(n=tmpfs_file_node(fo))||!(dir=tmpfs_file_node(folder))))RET(EBADF);
	if(unlikely(dir->type!=FILE_FOLDER))RET(ENOTDIR);
	spinlock_lock(&sb->lock);
	if(unlikely((r=file_dirent(fo,&from,&entry))!=0)){
		spinlock_unlock(&sb->lock);
		RET(r);
	}
	if(n->type==FILE_FOLDER){
		for(tmpfs_node*parent=dir;parent;parent=parent->parent)
			if(parent==n){
				spinlock_unlock(&sb->lock);
				RET(EINVAL);
			}
	}
	if((at=tmpfs_dir_lookup(dir,name)))old=at->inode;
	if(old&&(flags&FILE_RENAME_NOREPLACE)){
		spinlock_unlock(&sb->lock);
		RET(EEXIST);
	}
	// two names of one file, or one name twice, both stay as they are
	if(old==n){
		spinlock_unlock(&sb->lock);
		return 0;
	}
	if(old){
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
		if(!old||old!=tmpfs_file_node(target)){
			spinlock_unlock(&sb->lock);
			RET(ENOENT);
		}
		for(tmpfs_node*parent=from;parent;parent=parent->parent)if(parent==old){
			spinlock_unlock(&sb->lock);
			RET(EINVAL);
		}
		// each name keeps its offset, so a listing still meets it once
		tmpfs_name_put(from,n);
		tmpfs_name_put(dir,old);
		entry->inode=old,at->inode=n;
		tmpfs_name_get(from,old);
		tmpfs_name_get(dir,n);
		spinlock_unlock(&sb->lock);
		return 0;
	}
	if(old){
		if(old->type==FILE_FOLDER&&old->children){
			spinlock_unlock(&sb->lock);
			RET(ENOTEMPTY);
		}
		if((old->type==FILE_FOLDER)!=(n->type==FILE_FOLDER)){
			spinlock_unlock(&sb->lock);
			RET(old->type==FILE_FOLDER?EISDIR:ENOTDIR);
		}
		// a replaced name stays where it was and stands for the file from now on
		tmpfs_dir_del(from,entry);
		tmpfs_name_put(dir,old);
		at->inode=n;
		tmpfs_name_get(dir,n);
		tmpfs_name_uncharge(sb,old);
		tmpfs_node_touch(old,TMPFS_TIME_CHANGE);
	}else{
		uint32_t offset=entry->offset;
		tmpfs_dir_del(from,entry);
		strlcpy(entry->name,name,sizeof(entry->name));
		// and so does an entry renamed in place
		if(from==dir)tmpfs_dir_add_at(dir,entry,offset);
		else tmpfs_dir_add(dir,entry);
	}
	strlcpy(fo->name,name,sizeof(fo->name));
	spinlock_unlock(&sb->lock);
	if(old){
		free(entry);
		tmpfs_node_unref(old);
	}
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
	.fs_link=tmpfs_link,
	.fs_get_nlink=tmpfs_get_nlink,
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
