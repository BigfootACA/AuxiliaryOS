/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * VFS integration for FAT12/FAT16/FAT32
 */

#include"fat.h"
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>

static fat_node*open_node_locked(fat_node*dir,const fat_dirent*de){
	fat_node*node=fat_node_get_locked(dir->sb,de);
	if(node&&node->parent_cluster!=de->parent_cluster)
		fat_node_relocate_locked(node,de->parent_cluster,node->dir_index);
	return node;
}

static int fat_open_cb(file*parent,file**out,const char*name,file_flag flag){
	fat_super*sb=fat_file_super(parent);
	fat_node*dir=fat_file_node(parent),*node=NULL;
	fat_dirent de;
	file*fo=NULL;
	int r;
	(void)flag;
	if(unlikely(!parent||!out||!name||!sb||!dir))RET(EINVAL);
	if(unlikely((r=mutex_lock(&sb->lock))!=0))return r;
	if(unlikely((r=fat_dir_find(dir,name,&de))!=0))goto done;
	if((has_bit(de.attr,FAT_ATTR_DIRECTORY)||de.size)&&unlikely(!fat_cluster_valid(sb,de.start))){
		r=EIO;
		fat_io_error(sb,r);
		goto done;
	}
	if(unlikely(!(node=open_node_locked(dir,&de)))){
		r=ENOMEM;
		goto done;
	}
	if(unlikely(!(fo=file_new_child(parent,de.name,node->directory)))){
		r=ENOMEM;
		goto done;
	}
	fat_attach(fo,node);
	*out=fo;
	r=0;
done:
	if(node){
		int unref_r=fat_node_unref_locked(node);
		if(!r&&unref_r)r=unref_r;
	}
	mutex_unlock(&sb->lock);
	return r;
}

static int fat_create_cb(file*parent,file**out,const char*name,file_flag flag,mode_t mode){
	fat_super*sb=fat_file_super(parent);
	fat_node*dir=fat_file_node(parent),*node=NULL;
	fat_dirent de,found;
	file*fo=NULL;
	bool directory=has_bit(flag,FILE_DIR);
	int r;
	(void)mode;
	if(unlikely(!parent||!out||!name||!name[0]||!sb||!dir))RET(EINVAL);
	if(unlikely((r=mutex_lock(&sb->lock))!=0))return r;
	if(unlikely(sb->crashed)){
		r=ECANCELED;
		goto done;
	}
	if(unlikely(sb->failed)){
		r=EIO;
		goto done;
	}
	if(unlikely(dir->unlinked)){
		r=ENOENT;
		goto done;
	}
	/* Repeat the existence check while serialized with the actual creation. */
	if(fat_dir_find(dir,name,&found)==0){
		r=EEXIST;
		goto done;
	}
	if(unlikely((r=fat_dir_create(dir,name,directory,&de))!=0))goto done;
	if(unlikely(!(node=open_node_locked(dir,&de)))){
		int cleanup_r=fat_dir_delete(dir,&de);
		if(cleanup_r)fat_io_error(sb,cleanup_r);
		if(de.start){
			sb->recovery_depth++;
			cleanup_r=fat_chain_free(sb,de.start);
			sb->recovery_depth--;
			if(cleanup_r)fat_io_error(sb,cleanup_r);
		}
		r=ENOMEM;
		goto done;
	}
	if(unlikely(!(fo=file_new_child(parent,name,directory?FILE_FOLDER:FILE_NORMAL)))){
		int cleanup_r=fat_dir_delete(dir,&de);
		if(cleanup_r)fat_io_error(sb,cleanup_r);
		if(de.start){
			sb->recovery_depth++;
			cleanup_r=fat_chain_free(sb,de.start);
			sb->recovery_depth--;
			if(cleanup_r)fat_io_error(sb,cleanup_r);
		}
		node->unlinked=true;
		node->start=0;
		r=ENOMEM;
		goto done;
	}
	fat_attach(fo,node);
	*out=fo;
	r=0;
done:
	if(node){
		int unref_r=fat_node_unref_locked(node);
		if(!r)r=unref_r;
	}
	mutex_unlock(&sb->lock);
	return r;
}

static int fat_close_cb(file*fo){
	fat_super*sb=fat_file_super(fo);
	fat_node*node=fat_file_node(fo);
	if(unlikely(!fo))RET(EINVAL);
	fo->userdata=NULL;
	if(!node)return 0;
	if(sb)mutex_lock_uninterruptible(&sb->lock);
	{
		int r=fat_node_unref_locked(node);
		if(sb)mutex_unlock(&sb->lock);
		return r;
	}
}

static int fat_readdir_cb(file*fo,size_t index,char*name,size_t len,file_dirent_info*info){
	fat_super*sb=fat_file_super(fo);
	fat_node*dir=fat_file_node(fo);
	fat_dirent de;
	int r;
	if(unlikely(!fo||!name||!len||!sb||!dir))RET(EINVAL);
	if(unlikely((r=mutex_lock(&sb->lock))!=0))return r;
	r=fat_dir_nth(dir,index,&de);
	if(!r){
		strlcpy(name,de.name,len);
		info->ino=fat_dirent_ino_locked(sb,&de);
		info->type=has_bit(de.attr,FAT_ATTR_DIRECTORY)?FILE_DT_DIR:FILE_DT_REG;
	}
	mutex_unlock(&sb->lock);
	return r;
}

static void node_dirent(fat_node*node,fat_dirent*de){
	memzero(de,sizeof(*de));
	de->attr=node->attr,de->start=node->start,de->size=node->size;
	de->parent_cluster=node->parent_cluster,de->index=node->dir_index;
	de->lfn_count=node->lfn_count;
}

static void fake_parent(fat_node*node,fat_node*parent){
	memzero(parent,sizeof(*parent));
	parent->sb=node->sb,parent->directory=true,parent->start=node->parent_cluster;
	if(!node->parent_cluster&&node->sb->kind!=FAT_KIND_32)parent->root=true;
}

static int fat_remove_cb(file*fo){
	fat_super*sb=fat_file_super(fo);
	fat_node*node=fat_file_node(fo),parent;
	fat_dirent de;
	int r;
	if(unlikely(!fo||!sb||!node||node->root))RET(EINVAL);
	if(unlikely((r=mutex_lock(&sb->lock))!=0))return r;
	if(unlikely(node->unlinked)){
		r=ENOENT;
		goto out;
	}
	if(unlikely(sb->crashed)){
		r=ECANCELED;
		goto out;
	}
	if(unlikely(sb->failed)){
		r=EIO;
		goto out;
	}
	if(unlikely(sb->read_only)){
		r=EROFS;
		goto out;
	}
	if(node->directory&&unlikely((r=fat_dir_empty(node))!=0))goto out;
	fake_parent(node,&parent),node_dirent(node,&de);
	if(unlikely((r=fat_dir_delete(&parent,&de))!=0)){
		fat_io_error(sb,r);
		goto out;
	}
	node->unlinked=true;
	r=0;
out:
	mutex_unlock(&sb->lock);
	return r;
}

static int directory_cycle(fat_node*node,fat_node*target){
	fat_super*sb=node->sb;
	fat_node cur;
	uint8_t raw[32];
	uint32_t cluster;
	unsigned walked=0;
	int r;
	if(!node->directory)return 0;
	if(target==node||target->start==node->start)RET(EINVAL);
	cur=*target;
	while(!cur.root){
		if(unlikely(++walked>sb->data_clusters))RET(ELOOP);
		if(unlikely((r=fat_dir_slot_read(sb,&cur,1,raw))!=0))RET(r);
		if(!fat_dotdot_valid(raw))RET(EIO);
		cluster=fat_dirent_start(sb,raw);
		if(!cluster)return 0;
		if(cluster==node->start)RET(EINVAL);
		if(unlikely(!fat_cluster_valid(sb,cluster)))RET(EIO);
		memzero(&cur,sizeof(cur));
		cur.sb=sb,cur.directory=true,cur.start=cluster;
		if(cluster==sb->root_cluster&&sb->kind==FAT_KIND_32)cur.root=true;
	}
	return 0;
}

static int fat_rename_cb(file*fo,file*folder,const char*name,file*target,unsigned flags){
	fat_super*sb=fat_file_super(fo);
	fat_node*node=fat_file_node(fo),*dir=fat_file_node(folder),*victim=NULL;
	fat_dirent existing;
	bool replace=false;
	int r;
	if(unlikely(!fo||!folder||!name||!name[0]||!sb||!node||!dir||node->root))RET(EINVAL);
	if(unlikely((r=mutex_lock(&sb->lock))!=0))return r;
	if(unlikely(sb->crashed)){
		r=ECANCELED;
		goto out;
	}
	if(unlikely(sb->failed)){
		r=EIO;
		goto out;
	}
	if(unlikely(sb->read_only)){
		r=EROFS;
		goto out;
	}
	if(unlikely(node->unlinked||dir->unlinked)){
		r=ENOENT;
		goto out;
	}
	if(unlikely((r=directory_cycle(node,dir))!=0))goto out;
	r=fat_dir_find(dir,name,&existing);
	if(!r&&(flags&FILE_RENAME_NOREPLACE)){r=EEXIST;goto out;}
	if(flags&FILE_RENAME_EXCHANGE){
		fat_node*parent=fo->parent?fat_file_node(fo->parent):NULL;
		if(r)goto out;
		if(!(victim=open_node_locked(dir,&existing))){r=ENOMEM;goto out;}
		if(!target||victim!=fat_file_node(target)||!parent){r=ENOENT;goto out;}
		if(victim!=node&&((r=directory_cycle(victim,parent))||(r=fat_dir_exchange(node,victim))))goto out;
		goto success;
	}
	if(!r&&existing.parent_cluster==node->parent_cluster&&existing.index==node->dir_index){
		if(!strcmp(existing.name,name)){
			r=0;
			goto success;
		}
	}else if(!r){
		if(unlikely(!(victim=open_node_locked(dir,&existing)))){
			r=ENOMEM;
			goto out;
		}
			{
				file victim_file={
					.fs=fo->fs,.userdata=victim,.parent=folder,
					.type=victim->directory?FILE_FOLDER:FILE_NORMAL,
					.mode=0666,.ino=victim->parent_cluster
				};
				if((r=file_rename_target_check(folder,&victim_file))!=0)
					goto out;
			}
		if(victim->directory!=node->directory){
			r=victim->directory?EISDIR:ENOTDIR;
			goto out;
		}
		if(victim->directory&&unlikely((r=fat_dir_empty(victim))!=0))goto out;
		replace=true;
	}else if(r!=ENOENT)goto out;
	r=fat_dir_relocate(node,dir,name,replace);
	if(r)goto out;
	if(victim)victim->unlinked=true;
success:
	strlcpy(fo->name,name,sizeof(fo->name));
	r=0;
out:
	if(victim){
		int unref_r=fat_node_unref_locked(victim);
		if(!r&&unref_r)r=unref_r;
	}
	if((r==EIO||r==ELOOP)&&sb)fat_io_error(sb,r);
	mutex_unlock(&sb->lock);
	return r;
}

static int fat_move_cb(file*fo,file*folder){
	if(unlikely(!fo))RET(EINVAL);
	return fat_rename_cb(fo,folder,fo->name,NULL,0);
}

static int fat_flush_locked(fat_super*sb){
	int r;
	if(sb->crashed)return ECANCELED;
	if(sb->failed)return EIO;
	if(sb->read_only)return sync_mapping_buffers(&sb->buffers);
	r=fat_fsinfo_sync(sb);
	if(!r)r=fat_flush_media(sb);
	/* A lost medium is settled when the volume is closed. */
	if(r==ESTALE||r==ENOMEDIUM)sb->read_only=true;
	else if(r&&r!=EIO)fat_io_error(sb,r);
	return r;
}

static int fat_sync_cb(filesystem*fs){
	fat_super*sb=fs?fs->userdata:NULL;
	int r;
	if(unlikely(!sb))RET(EINVAL);
	if(unlikely((r=mutex_lock(&sb->lock))!=0))RET(r);
	r=fat_flush_locked(sb);
	mutex_unlock(&sb->lock);
	return r;
}

static int fat_fsync_cb(file*fo,off_t start,off_t end,bool datasync){
	fat_super*sb=fo&&fo->fs?fo->fs->userdata:NULL;
	int r;
	(void)start;
	(void)end;
	(void)datasync;
	if(unlikely(!sb))RET(EINVAL);
	if(unlikely((r=mutex_lock(&sb->lock))!=0))RET(r);
	if(unlikely(sb->crashed))r=ECANCELED;
	else if(unlikely(sb->failed))r=EIO;
	else r=fat_flush_locked(sb);
	mutex_unlock(&sb->lock);
	return r;
}

static int fat_statfs_cb(filesystem*fs,struct statfs*st){
	fat_super*sb;
	uint32_t free=0;
	int r;
	if(unlikely(!fs||!st||!(sb=fs->userdata)))RET(EINVAL);
	if(unlikely((r=mutex_lock(&sb->lock))!=0))RET(r);
	if(sb->free_count_valid)free=sb->free_clusters;
	else if(!(r=fat_recount_free(sb,&free))){
		sb->free_clusters=free;
		sb->free_count_valid=true;
		sb->free_count_recounted=true;
	}
	if(!r){
		st->f_type=0x4d44;
		st->f_bsize=(statfs_word_t)sb->bytes_per_sector*sb->sectors_per_cluster;
		st->f_frsize=st->f_bsize;
		st->f_blocks=sb->data_clusters;
		st->f_bfree=free;
		st->f_bavail=free;
		st->f_namelen=255;
		if(sb->read_only)st->f_flags|=ST_RDONLY;
	}
	mutex_unlock(&sb->lock);
	return r;
}

#define FAT_WRITE_FEATURE_12 0x1U
#define FAT_WRITE_FEATURE_16 0x2U
#define FAT_WRITE_FEATURE_32 0x4U

static int fat_write_snapshot(filesystem*fs,fs_write_features*out){
	fat_super*sb=fs?fs->userdata:NULL;
	if(!sb||!out)return EINVAL;
	switch(sb->kind){
		case FAT_KIND_12:out->word[0]|=FAT_WRITE_FEATURE_12;break;
		case FAT_KIND_16:out->word[0]|=FAT_WRITE_FEATURE_16;break;
		case FAT_KIND_32:out->word[0]|=FAT_WRITE_FEATURE_32;break;
		default:return EUCLEAN;
	}
	return 0;
}

static int fat_write_check(filesystem*fs){
	fat_super*sb=fs?fs->userdata:NULL;
	if(!sb||sb->read_only)RET(EROFS);
	/* FAT12 remains read-only until the feat/fsrw-fat12 writer lands. */
	if(sb->kind==FAT_KIND_12)RET(EROFS);
	if(sb->was_dirty&&!filesystem_write_required(fs))RET(EROFS);
	if(has_bit(fs->mount_flags,FAT_MOUNT_NO_RECOVERY)&&sb->was_dirty)RET(EUCLEAN);
	return 0;
}

static bool fat_write_exclusive(filesystem*fs){
	fat_super*sb=fs?fs->userdata:NULL;
	return sb&&sb->claimed&&!sb->shared_claim&&sb->disk&&
		sb->claim_start==0&&sb->claim_count==sb->disk->capacity;
}

int fat_write_fallback(filesystem*fs){
	fat_super*sb=fs?fs->userdata:NULL;
	bool mount_fallback;
	if(!sb)RET(EINVAL);
	mount_fallback=!__atomic_load_n(&fs->fs_readonly,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&fs->poisoned,__ATOMIC_ACQUIRE);
	if(sb->claimed&&!sb->shared_claim){
		int r=blk_convert_range(sb->disk,sb,sb->claim_start,sb->claim_count,true);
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

static const fs_write_gate fat_write_gate={
	.writable={{FAT_WRITE_FEATURE_16|FAT_WRITE_FEATURE_32,0,0,0}},
	.snapshot=fat_write_snapshot,
	.check=fat_write_check,
	.exclusive_claim=fat_write_exclusive,
	.fallback=fat_write_fallback,
	.remount_readonly=fat_remount_readonly,
};

#define FAT_DRIVER(_name) { \
	.fs_inode_get=fat_inode_get,.fs_inode_put=fat_inode_put, \
	.fs_open_inode=fat_open_inode,.fs_d_revalidate=fat_d_revalidate, \
	.name=_name, \
	.sign=0x4d44, \
	.requires_device=true, \
	.accepts_options=true, \
	.case_insensitive=true, \
	.write_gate=&fat_write_gate, \
	.fs_probe=fat_probe, \
	.fs_probe_metadata=fat_probe_metadata, \
	.fs_mount=fat_super_mount, \
	.fs_shutdown=fat_super_shutdown, \
	.fs_umount=fat_super_umount, \
	.fs_sync=fat_sync_cb, \
	.fs_fsync=fat_fsync_cb, \
	.fs_statfs=fat_statfs_cb, \
	.fs_open=fat_open_cb, \
	.fs_create=fat_create_cb, \
	.fs_close=fat_close_cb, \
	.fs_remove=fat_remove_cb, \
	.fs_move=fat_move_cb, \
	.fs_rename=fat_rename_cb, \
	.fs_rename_case=true, \
	.fs_read=fat_file_read, \
	.fs_write=fat_file_write, \
	.fs_readdir=fat_readdir_cb, \
	.fs_truncate=fat_file_truncate, \
	.fs_get_size=fat_file_get_size, \
	.fs_get_metadata=fat_file_get_metadata, \
	.fs_get_perm=fat_get_perm, \
	.fs_check_metadata=fat_file_check_metadata, \
	.fs_set_metadata=fat_file_set_metadata, \
	.fs_get_label=fat_get_label, \
	.fs_set_label=fat_set_label, \
}

fs_driver fat_driver=FAT_DRIVER("fat");
static fs_driver vfat_driver=FAT_DRIVER("vfat");
static fs_driver msdos_driver=FAT_DRIVER("msdos");
REGISTER_FILESYSTEM_DRIVER(fat_driver);
REGISTER_FILESYSTEM_DRIVER(vfat_driver);
REGISTER_FILESYSTEM_DRIVER(msdos_driver);
