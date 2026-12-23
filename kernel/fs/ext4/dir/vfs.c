#include"../ext4.h"
#include<kernel/fs/fiemap.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/signal.h>

static int ext_quota_check_node(ext_node*node){
	if(!node||!node->sb)return 0;
	return ext_quota_check_ids(node->sb,node->uid,node->gid,node->projid);
}

static int ext_close_cb(file*fo){
	ext_super*sb=ext_file_super(fo);
	ext_node*node=ext_file_node(fo);
	bool tx=false;
	int r=0,ur;
	if(unlikely(!fo))RET(EINVAL);
	fo->userdata=NULL;
	if(!node)return 0;
	if(sb)mutex_lock_uninterruptible(&sb->lock);
	if(sb&&!sb->read_only){
		r=ext_txn_begin(sb);
		tx=!r;
	}
	ur=ext_node_unref_locked(node);
	if(!r&&ur)r=ur;
	if(tx){
		if(!r)r=ext_txn_commit(sb);
		else ext_txn_abort(sb,r);
	}
	if(sb)mutex_unlock(&sb->lock);
	return r;
}

static int ext_readdir_cb(file*fo,size_t index,char*name,size_t len,file_dirent_info*info){
	ext_super*sb=ext_file_super(fo);
	ext_node*dir=ext_file_node(fo);
	ext_dirloc loc;
	int r;
	if(unlikely(!fo||!name||!len||!sb||!dir))RET(EINVAL);
	mutex_lock_uninterruptible(&sb->lock);
	r=ext_dir_nth(dir,index,&loc);
	if(!r){
		if(strlcpy(name,loc.name,len)>=len){r=ENAMETOOLONG;goto done;}
		info->ino=loc.ino;
		switch(loc.file_type){
			case EXT_FT_REG_FILE:info->type=FILE_DT_REG;break;
			case EXT_FT_DIR:info->type=FILE_DT_DIR;break;
			case EXT_FT_CHRDEV:info->type=FILE_DT_CHR;break;
			case EXT_FT_BLKDEV:info->type=FILE_DT_BLK;break;
			case EXT_FT_FIFO:info->type=FILE_DT_FIFO;break;
			case EXT_FT_SOCK:info->type=FILE_DT_SOCK;break;
			case EXT_FT_SYMLINK:info->type=FILE_DT_LNK;break;
			default:break;
		}
	}
done:
	mutex_unlock(&sb->lock);
	return r;
}

static int ext_remove_cb(file*fo){
	ext_super*sb=ext_file_super(fo);
	ext_node*node=ext_file_node(fo),*dir;
	ext_dirloc loc;
	bool tx=false;
	int r;
	if(unlikely(!fo||!sb||!node||node->ino==EXT_ROOT_INO))RET(EINVAL);
	mutex_lock_uninterruptible(&sb->lock);
	if(unlikely(sb->read_only)){
		r=EROFS;
		goto out;
	}
	if(unlikely(ext_node_deep_extent(node))){
		r=ENOTSUP;
		goto out;
	}
	if(unlikely(node->unlinked)){
		r=ENOENT;
		goto out;
	}
	if(unlikely((r=ext_txn_begin(sb))!=0))goto out;
	tx=true;
	dir=fo->parent?ext_node_ref(ext_file_node(fo->parent)):NULL;
	if(unlikely(!dir||dir->sb!=sb)){
		r=EIO;
		goto put_dir;
	}
	if(unlikely((r=ext_dir_check_mutable(dir))!=0))goto put_dir;
	if(unlikely((r=ext_quota_check_ids(sb,node->uid,node->gid,
		node->projid))!=0))goto put_dir;
	if(unlikely((r=ext_quota_check_ids(sb,dir->uid,dir->gid,
		dir->projid))!=0))goto put_dir;
	r=ext_dir_find(dir,fo->name,&loc);
	if(!r&&loc.ino!=node->ino)r=ENOENT;
	if(!r&&ext_node_is_dir(node))r=ext_dir_empty(node);
	if(!r&&ext_node_is_dir(node)&&unlikely(!dir->links))r=EIO;
	if(!r)r=ext_dir_delete(dir,&loc);
	if(!r){
		if(ext_node_is_dir(node))node->links=0;
		else if(node->links)node->links--;
		node->unlinked=!node->links;
		if(node->unlinked)r=ext_orphan_add(node);
		else{
			ext_inode_times_touch(node,false,true);
			r=ext_inode_sync(node);
		}
	}
	if(!r){
		if(ext_node_is_dir(node))ext_dir_link_dec(dir);
		ext_inode_times_touch(dir,true,true);
		r=ext_inode_sync(dir);
	}
	put_dir:
	if(dir){
		int ur=ext_node_unref_locked(dir);
		if(!r&&ur)r=ur;
	}
out:
	if(tx){
		if(!r)r=ext_txn_commit(sb);
		else ext_txn_abort(sb,r);
	}
	mutex_unlock(&sb->lock);
	return r;
}

static int ext_directory_cycle(ext_node*node,ext_node*target){
	ext_super*sb=node->sb;
	ext_node*cur;
	ext_dirloc dotdot;
	uint32_t ino=target->ino;
	unsigned walked=0;
	int r=0;
	if(!ext_node_is_dir(node))return 0;
	while(ino!=EXT_ROOT_INO){
		if(ino==node->ino)RET(EINVAL);
		if(unlikely(++walked>sb->inode_count))RET(ELOOP);
		if((r=ext_node_get(sb,ino,0,NULL,&cur)))return r;
		r=ext_dir_find(cur,"..",&dotdot);
		ext_node_unref_locked(cur);
		if(r)return r;
		if(unlikely(!dotdot.ino||dotdot.ino==ino))RET(EIO);
		ino=dotdot.ino;
	}
	return ino==node->ino?EINVAL:0;
}

static int ext_exchange(ext_node*node,ext_node*victim,ext_node*old_dir,ext_node*new_dir,
	const ext_dirloc*src,const ext_dirloc*dst,const char*old_name,const char*name){
	bool cross=old_dir!=new_dir;
	bool src_dir=ext_node_is_dir(node),dst_dir=ext_node_is_dir(victim);
	int delta=dst_dir-src_dir;
	int r;
	if((r=ext_directory_cycle(victim,old_dir)))return r;
	if(cross&&delta){
		ext_node*gain=delta>0?old_dir:new_dir;
		ext_node*lose=delta>0?new_dir:old_dir;
		if(unlikely(!lose->links))return EIO;
		if(unlikely(!ext_dir_link_inc_allowed(gain)))return EMLINK;
	}
	r=ext_dir_replace(old_dir,src,victim->ino,ext_node_file_type(victim));
	if(r)return r;
	if((r=ext_dir_replace(new_dir,dst,node->ino,ext_node_file_type(node))))goto failed;
	if(cross&&src_dir&&(r=ext_dir_set_parent(node,new_dir->ino)))goto failed;
	if(cross&&dst_dir&&(r=ext_dir_set_parent(victim,old_dir->ino)))goto failed;
	if(cross&&delta){
		if(delta>0){
			ext_dir_link_inc(old_dir);
			ext_dir_link_dec(new_dir);
		}else{
			ext_dir_link_dec(old_dir);
			ext_dir_link_inc(new_dir);
		}
	}
	node->parent_ino=new_dir->ino,victim->parent_ino=old_dir->ino;
	strlcpy(node->name,name,sizeof(node->name));
	strlcpy(victim->name,old_name,sizeof(victim->name));
	ext_inode_times_touch(node,false,true);
	if((r=ext_inode_sync(node)))goto failed;
	ext_inode_times_touch(victim,false,true);
	if((r=ext_inode_sync(victim)))goto failed;
	ext_inode_times_touch(old_dir,true,true);
	if((r=ext_inode_sync(old_dir)))goto failed;
	if(new_dir!=old_dir){
		ext_inode_times_touch(new_dir,true,true);
		if((r=ext_inode_sync(new_dir)))goto failed;
	}
	return 0;
failed:
	return r;
}

static int ext_rename_cb(file*fo,file*folder,const char*name,file*target,unsigned flags){
	ext_super*sb=ext_file_super(fo);
	ext_node*node=ext_file_node(fo),*new_dir=ext_file_node(folder);
	ext_node*old_dir=NULL,*victim=NULL;
	file*old_parent_file=NULL;
	ext_dirloc src,dst;
	bool published=false,cross;
	bool invalid;
	bool tx=false;
	int r,ur;
	invalid=!fo||!folder||!name||!name[0]||!sb||!node||!new_dir||node->ino==EXT_ROOT_INO;
	if(unlikely(invalid))RET(EINVAL);
	if(fo->alias_of)node=ext_file_node(fo->alias_of);
	if(folder->alias_of)new_dir=ext_file_node(folder->alias_of);
	if(new_dir->sb!=sb)RET(EXDEV);
	mutex_lock_uninterruptible(&sb->lock);
	if(unlikely(sb->read_only)){
		r=EROFS;
		goto out;
	}
	if(unlikely(ext_node_deep_extent(node))){
		r=ENOTSUP;
		goto out;
	}
	if(unlikely((r=ext_txn_begin(sb))!=0))goto out;
	tx=true;
	if(unlikely((r=ext_directory_cycle(node,new_dir))!=0))goto out;
	old_dir=fo->parent?ext_node_ref(ext_file_node(fo->parent)):NULL;
	if(unlikely(!old_dir||old_dir->sb!=sb)){
		r=EIO;
		goto out;
	}
	cross=old_dir->ino!=new_dir->ino;
	if(unlikely((r=ext_dir_check_mutable(old_dir))!=0))goto out;
	if(unlikely((r=ext_dir_check_mutable(new_dir))!=0))goto out;
	if(cross&&ext_node_is_dir(node)&&
		unlikely((r=ext_dir_check_mutable(node))!=0))goto out;
	if(unlikely((r=ext_quota_check_node(node))!=0))goto out;
	if(unlikely((r=ext_quota_check_node(old_dir))!=0))goto out;
	if(unlikely((r=ext_quota_check_node(new_dir))!=0))goto out;
	if(((old_dir->flags&EXT_ENCRYPT_FL)&&
		!fscrypt_keyring_contains(&sb->keys,old_dir->crypt.policy.key_reference))||
		((new_dir->flags&EXT_ENCRYPT_FL)&&
		!fscrypt_keyring_contains(&sb->keys,new_dir->crypt.policy.key_reference))){
		r=ENOKEY;
		goto out;
	}
	if((r=ext_crypt_check_child(new_dir,node)))goto out;
	if(unlikely((r=ext_dir_find(old_dir,fo->name,&src))!=0||src.ino!=node->ino)){
		if(!r)r=ENOENT;
		goto out;
	}
	r=ext_dir_find(new_dir,name,&dst);
	if(!r){
		if(flags&FILE_RENAME_NOREPLACE){r=EEXIST;goto out;}
		if((flags&FILE_RENAME_EXCHANGE)&&(!target||dst.ino!=target->ino)){r=ENOENT;goto out;}
		if(dst.ino==node->ino)goto out;
		if((r=ext_node_get(sb,dst.ino,new_dir->ino,name,&victim)))goto out;
		if(unlikely((r=ext_quota_check_node(victim))!=0))goto out;
		{
			perm_cred cred;
			perm_cred_current(&cred);
			if((r=file_rename_target_check_cred(
				&cred,new_dir->uid,new_dir->mode,victim->uid))!=0)goto out;
		}
		if(flags&FILE_RENAME_EXCHANGE){
			if(cross&&ext_node_is_dir(victim)&&
				unlikely((r=ext_dir_check_mutable(victim))!=0))goto out;
			r=ext_exchange(node,victim,old_dir,new_dir,&src,&dst,fo->name,name);
			if(r)goto out;
			goto success;
		}
		if(ext_node_is_dir(victim)!=ext_node_is_dir(node)){
			r=ext_node_is_dir(victim)?EISDIR:ENOTDIR;
			goto out;
		}
		if(unlikely(ext_node_deep_extent(victim))){
			r=ENOTSUP;
			goto out;
		}
		if(ext_node_is_dir(victim)&&unlikely((r=ext_dir_empty(victim))!=0))goto out;
		if(unlikely(ext_node_is_dir(node)&&!old_dir->links)){
			r=EIO;
			goto out;
		}
		r=ext_dir_replace(new_dir,&dst,node->ino,ext_node_file_type(node));
		if(!r){
			published=true;
			if(ext_node_is_dir(victim))victim->links=0;
			else if(victim->links)victim->links--;
			victim->unlinked=!victim->links;
			if(victim->unlinked)r=ext_orphan_add(victim);
			else{
				ext_inode_times_touch(victim,false,true);
				r=ext_inode_sync(victim);
			}
			if(unlikely(r!=0))goto corrupt;
		}
	}else if(r==ENOENT){
		if(flags&FILE_RENAME_EXCHANGE)goto out;
		if(unlikely(ext_node_is_dir(node)&&cross&&
			(!old_dir->links||!ext_dir_link_inc_allowed(new_dir)))){
			r=!old_dir->links?EIO:EMLINK;
			goto out;
		}
		r=ext_dir_add(new_dir,name,node->ino,ext_node_file_type(node),&dst);
		if(!r)published=true;
	}
	if(unlikely(r))goto out;
	if(cross&&ext_node_is_dir(node)&&unlikely((r=ext_dir_set_parent(node,new_dir->ino))!=0))goto corrupt;
	if(unlikely((r=ext_dir_delete(old_dir,&src))!=0))goto corrupt;
	if(ext_node_is_dir(node)&&(cross||victim)){
		ext_dir_link_dec(old_dir);
		if(cross&&!victim)ext_dir_link_inc(new_dir);
	}
	ext_inode_times_touch(node,false,true);
	if(unlikely((r=ext_inode_sync(node))!=0))goto corrupt;
	ext_inode_times_touch(old_dir,true,true);
	if(unlikely((r=ext_inode_sync(old_dir))!=0))goto corrupt;
	if(cross){
		ext_inode_times_touch(new_dir,true,true);
		if(unlikely((r=ext_inode_sync(new_dir))!=0))goto corrupt;
	}
	node->parent_ino=new_dir->ino;
	strlcpy(node->name,name,sizeof(node->name));
success:
	if(cross){
		old_parent_file=fo->parent;
		fo->parent=file_ref(folder);
	}
	strlcpy(fo->name,name,sizeof(fo->name));
	r=0;goto out;
corrupt:
	if(published){
		log_error("rename of inode %u was only partially committed",node->ino);
	}
out:
	if(victim){
		ur=ext_node_unref_locked(victim);
		if(!r&&ur)r=ur;
	}
	if(old_dir){
		ur=ext_node_unref_locked(old_dir);
		if(!r&&ur)r=ur;
	}
	if(tx){
		if(!r)r=ext_txn_commit(sb);
		else ext_txn_abort(sb,r);
	}
	mutex_unlock(&sb->lock);
	if(old_parent_file)file_unref(old_parent_file);
	return r;
}

static int ext_move_cb(file*fo,file*folder){
	if(unlikely(!ext_file_node(fo)))RET(EINVAL);
	return ext_rename_cb(fo,folder,fo->name,NULL,0);
}

static int ext_link_cb(file*source,file*parent,const char*name){
	ext_node*node=ext_file_node(source),*dir=ext_file_node(parent);
	ext_super*sb=ext_file_super(parent);
	uint32_t old_ctime_nsec=0;
	int64_t old_ctime=0;
	bool tx=false;
	int r=0;
	if(!node||!dir||!sb||node->sb!=sb)return EXDEV;
	mutex_lock_uninterruptible(&sb->lock);
	if(sb->read_only)r=EROFS;
	else if(!node->links||node->unlinked)r=ENOENT;
	else if(node->links==UINT16_MAX)r=EMLINK;
	else if((node->flags&EXT_ENCRYPT_FL)&&
		!fscrypt_keyring_contains(&sb->keys,node->crypt.policy.key_reference))r=ENOKEY;
	else if(!(r=ext_crypt_check_child(dir,node))){
		if((r=ext_dir_check_mutable(dir))!=0)goto out;
		if((r=ext_quota_check_node(dir))!=0)goto out;
		if((r=ext_txn_begin(sb))!=0)goto out;
		tx=true;
		old_ctime=node->ctime,old_ctime_nsec=node->ctime_nsec;
		r=ext_dir_add(dir,name,node->ino,ext_node_file_type(node),NULL);
		if(r)goto out;
		node->links++;
		ext_inode_times_touch(node,false,true);
		r=ext_inode_sync(node);
		if(r){
			node->links--;
			node->ctime=old_ctime,node->ctime_nsec=old_ctime_nsec;
			goto out;
		}
		ext_inode_times_touch(dir,true,true);
		r=ext_inode_sync(dir);
	}
out:
	if(tx){
		if(!r)r=ext_txn_commit(sb);
		else ext_txn_abort(sb,r);
	}
	mutex_unlock(&sb->lock);
	return r;
}

static int ext_get_nlink(file*fo,unsigned*links){
	ext_node*node=ext_file_node(fo);
	if(!node||!links)return EINVAL;
	mutex_lock_uninterruptible(&node->sb->lock);
	*links=node->links;
	mutex_unlock(&node->sb->lock);
	return 0;
}

static int ext_sync_cb(filesystem*fs){
	ext_super*sb=fs?fs->userdata:NULL;
	int r;
	if(unlikely(!sb))RET(EINVAL);
	mutex_lock_uninterruptible(&sb->lock);
	r=ext_super_sync(sb,false);
	if(!r&&(!sb->read_only||sb->error_seen))r=ext_flush_media(sb);
	mutex_unlock(&sb->lock);
	return r;
}

static int ext_statfs_cb(filesystem*fs,struct statfs*st){
	ext_super*sb=fs?fs->userdata:NULL;
	if(unlikely(!sb||!st))RET(EINVAL);
	mutex_lock_uninterruptible(&sb->lock);
	st->f_type=EXT_MAGIC;
	st->f_bsize=sb->block_size;
	st->f_frsize=sb->block_size;
	st->f_blocks=sb->blocks_count;
	st->f_bfree=sb->free_blocks;
	st->f_bavail=sb->free_blocks>sb->reserved_blocks?
		sb->free_blocks-sb->reserved_blocks:0;
	st->f_files=sb->inode_count;
	st->f_ffree=sb->free_inodes;
	st->f_namelen=255;
	if(sb->read_only)st->f_flags|=ST_RDONLY;
	mutex_unlock(&sb->lock);
	return 0;
}

#define EXT_WRITABLE_INCOMPAT (EXT_INCOMPAT_FILETYPE|EXT_INCOMPAT_EXTENTS|\
	EXT_INCOMPAT_64BIT|EXT_INCOMPAT_FLEX_BG|EXT_INCOMPAT_ENCRYPT|\
	EXT_INCOMPAT_CSUM_SEED|EXT_INCOMPAT_RECOVER)
#define EXT_WRITABLE_RO_COMPAT (EXT_RO_SPARSE_SUPER|EXT_RO_LARGE_FILE|\
	EXT_RO_BTREE_DIR|EXT_RO_HUGE_FILE|EXT_RO_EXTRA_ISIZE|\
	EXT_RO_METADATA_CSUM|EXT_RO_DIR_NLINK)
/* Compat features are accepted except orphan_file; active journals set RECOVER. */
#define EXT_WRITABLE_COMPAT (~(uint32_t)EXT_COMPAT_ORPHAN_FILE)

static int ext_write_snapshot(filesystem*fs,fs_write_features*out){
	ext_super*sb=fs?fs->userdata:NULL;
	if(!sb||!out)RET(EINVAL);
	out->word[0]=sb->incompat;
	out->word[1]=sb->ro_compat;
	out->word[2]=sb->compat;
	return 0;
}

static int ext_write_check(filesystem*fs){
	ext_super*sb=fs?fs->userdata:NULL;
	if(!sb||sb->read_only||sb->mounted_dirty)RET(EROFS);
	if(!ext_journal_scan_limit_ok(sb))RET(EROFS);
	if(sb->compat&EXT_COMPAT_ORPHAN_FILE)RET(EROFS);
	if((sb->incompat&EXT_INCOMPAT_RECOVER)&&!sb->journal_active)RET(EROFS);
	if(sb->ro_compat&EXT_RO_WRITE_REFUSED)RET(EROFS);
	if(blk_disk_read_only(sb->disk))RET(EROFS);
	return 0;
}

static bool ext_write_exclusive(filesystem*fs){
	ext_super*sb=fs?fs->userdata:NULL;
	return sb&&sb->claimed&&!sb->shared_claim&&sb->disk&&
		sb->claim_start==0&&sb->claim_count==sb->disk->capacity;
}

static int ext_write_fallback(filesystem*fs){
	ext_super*sb=fs?fs->userdata:NULL;
	bool mount_fallback;
	if(!sb)RET(EINVAL);
	mount_fallback=!__atomic_load_n(&fs->fs_readonly,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&fs->poisoned,__ATOMIC_ACQUIRE);
	if(sb->claimed&&!sb->shared_claim&&sb->claim_count){
		int r=blk_convert_range(sb->disk,sb,sb->claim_start,
			sb->claim_count,true);
		if(r)return r;
		sb->shared_claim=true;
	}
	sb->read_only=true;
	if(mount_fallback)
		sb->intrinsic_read_only=true,sb->fallback_read_only=true;
	fs->mount_flags|=MS_RDONLY;
	fs->fixed_flags|=MS_RDONLY;
	return 0;
}

static int ext_remount_readonly(filesystem*fs){
	ext_super*sb=fs?fs->userdata:NULL;
	int r;
	if(!sb)RET(EINVAL);
	mutex_lock_uninterruptible(&sb->lock);
	r=ext_super_sync(sb,true);
	if(!r)r=ext_flush_media(sb);
	mutex_unlock(&sb->lock);
	if(r)return r;
	return ext_write_fallback(fs);
}

static const fs_write_gate ext_write_gate={
	.writable={{EXT_WRITABLE_INCOMPAT,EXT_WRITABLE_RO_COMPAT,
		EXT_WRITABLE_COMPAT,0}},
	.snapshot=ext_write_snapshot,
	.check=ext_write_check,
	.exclusive_claim=ext_write_exclusive,
	.fallback=ext_write_fallback,
	.remount_readonly=ext_remount_readonly,
};

static int ext_file_fiemap(file*fo,fiemap_ctx*ctx){
	ext_super*sb=ext_file_super(fo);
	ext_node*node=ext_file_node(fo);
	if(unlikely(!sb||!node||!ctx))RET(EINVAL);
	if(fo->type!=FILE_NORMAL)RET(EINVAL);
	mutex_lock_uninterruptible(&sb->lock);
	int r=ext_check_media(sb);
	if(!r){
		uint32_t enc=(node->flags&EXT_ENCRYPT_FL)?
			(FIEMAP_EXTENT_ENCODED|FIEMAP_EXTENT_DATA_ENCRYPTED):0;
		if(node->flags&EXT_INLINE_DATA_FL){
			if(node->size>0)
				r=vfs_fiemap_emit(ctx,0,0,node->size,
					FIEMAP_EXTENT_DATA_INLINE|FIEMAP_EXTENT_NOT_ALIGNED|enc);
		}else{
			uint64_t bs=sb->block_size;
			uint64_t total=(node->size+bs-1U)/bs;
			uint64_t start_blk=ctx->start/bs;
			for(uint64_t blk=start_blk;!r&&!ctx->stop&&blk<total;blk++){
				uint64_t phys=0;
				bool unwritten=false;
				if(blk>UINT32_MAX){r=EFBIG;break;}
				/* a huge sparse file is a long walk */
				if(!(blk%4096U)&&task_current()&&signal_pending_fatal(task_current())){r=EINTR;break;}
				r=ext_map_block(node,(uint32_t)blk,false,&phys,&unwritten);
				if(r||!phys)continue;
				uint32_t fl=enc|(unwritten?FIEMAP_EXTENT_UNWRITTEN:0);
				r=vfs_fiemap_emit(ctx,blk*bs,unwritten?0:phys*bs,bs,fl);
			}
		}
	}
	mutex_unlock(&sb->lock);
	return r;
}

#define EXT_DRIVER(_name,_getxattr,_listxattr,_removexattr) { \
	.fs_inode_get=ext_inode_get,.fs_inode_put=ext_inode_put, \
	.fs_open_inode=ext_open_inode,.fs_d_revalidate=ext_d_revalidate, \
	.name=_name, \
	.sign=EXT_MAGIC, \
	.requires_device=true, \
	.accepts_options=true, \
	.write_gate=&ext_write_gate, \
	.fs_probe=ext_probe, \
	.fs_probe_metadata=ext_probe_metadata, \
	.fs_mount=ext_super_mount, \
	.fs_shutdown=ext_super_shutdown, \
	.fs_umount=ext_super_umount, \
	.fs_sync=ext_sync_cb, \
	.fs_statfs=ext_statfs_cb, \
	.fs_open=ext_open_cb, \
	.fs_create_with_perm=ext_create_cb, \
	.fs_close=ext_close_cb, \
	.fs_remove=ext_remove_cb, \
	.fs_link=ext_link_cb, \
	.fs_get_nlink=ext_get_nlink, \
	.fs_symlink_with_perm=ext_symlink_cb, \
	.fs_readlink=ext_readlink_cb, \
	.fs_move=ext_move_cb, \
	.fs_rename=ext_rename_cb, \
	.fs_read=ext_file_read, \
	.fs_write=ext_file_write, \
	.fs_readdir=ext_readdir_cb, \
	.fs_truncate=ext_file_truncate, \
	.fs_get_size=ext_file_get_size,.fs_get_size64=ext_file_get_size64, \
	.fs_get_metadata=ext_file_get_metadata, \
	.fs_get_perm=ext_file_get_perm, \
	.supports_acl=true, \
	.fs_set_perm=ext_file_set_perm, \
	.fs_get_default_acl=ext_file_get_default_acl, \
	.fs_check_metadata=ext_file_check_metadata, \
	.fs_set_metadata=ext_file_set_metadata, \
	.fs_get_label=ext_get_label, \
	.fs_set_label=ext_set_label, \
	.fs_getxattr=_getxattr, \
	.fs_listxattr=_listxattr, \
	.fs_removexattr=_removexattr, \
	.fs_fiemap=ext_file_fiemap, \
}

fs_driver ext4_driver=EXT_DRIVER("ext4",ext_file_getxattr,ext_file_listxattr,ext_file_removexattr);
static fs_driver ext3_driver=EXT_DRIVER("ext3",NULL,NULL,NULL);
static fs_driver ext2_driver=EXT_DRIVER("ext2",NULL,NULL,NULL);
REGISTER_FILESYSTEM_DRIVER(ext4_driver);
REGISTER_FILESYSTEM_DRIVER(ext3_driver);
REGISTER_FILESYSTEM_DRIVER(ext2_driver);
