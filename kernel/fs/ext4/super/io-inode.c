/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ext superblock, group descriptors, inode table and allocation bitmaps.
 */

#include"../ext4.h"

static int ext_io_failure(ext_super*sb,int r){
	if(sb&&r&&(r==EIO||r==EUCLEAN||r==ESTALE||r==ENOMEDIUM))sb->io_failed=true;
	return r;
}

int ext_check_media(ext_super*sb){
	if(!sb||!sb->disk)RET(EINVAL);
	if(!blk_disk_media_present(sb->disk))RET(ENOMEDIUM);
	if(sb->buffers.disk&&sb->buffers.diskseq!=blk_disk_sequence(sb->disk))RET(ESTALE);
	if(sb->media_generation&&sb->media_generation!=blk_disk_media_generation(sb->disk))RET(ESTALE);
	return 0;
}

int ext_flush_media(ext_super*sb){
	int r;
	if((r=ext_check_media(sb)))return ext_io_failure(sb,r);
	if((r=sync_mapping_buffers(&sb->buffers)))return ext_io_failure(sb,r);
	return ext_io_failure(sb,blk_flush(sb->disk));
}

static int ext_raw_transfer(ext_super*sb,sector_t sector,void*data,size_t bytes,bool write){
	int r;
	if((r=ext_check_media(sb)))return ext_io_failure(sb,r);
	if(write)r=blk_write_owner(sb->disk,sector,data,bytes,sb);
	else r=blk_read(sb->disk,sector,data,bytes);
	return ext_io_failure(sb,r);
}

static int ext_raw_io(ext_super*sb,uint64_t off,void*data,size_t len,bool write){
	uint64_t bytes,base;
	size_t done=0,inside,chunk;
	unsigned block;
	uint8_t*bounce;
	int r=0;
	if(unlikely(!sb||!sb->disk||(!data&&len)))RET(EINVAL);
	if(!len)return 0;
	if((r=ext_check_media(sb)))return r;
	if(unlikely(sb->disk->capacity>UINT64_MAX/BLOCK_SECTOR_SIZE))RET(EOVERFLOW);
	bytes=sb->disk->capacity*BLOCK_SECTOR_SIZE;
	if(unlikely(off>bytes||len>bytes-off))RET(EIO);
	block=sb->disk->logical_block_size?:BLOCK_SECTOR_SIZE;
	if(unlikely(block<BLOCK_SECTOR_SIZE||block%BLOCK_SECTOR_SIZE))RET(EINVAL);
	if(unlikely(!(bounce=malloc(block))))RET(ENOMEM);
	while(done<len){
		base=((off+done)/block)*block;
		inside=(size_t)(off+done-base);
		chunk=MIN(len-done,(size_t)block-inside);
		if(!inside&&chunk==block){
			chunk=(len-done)/block*block;
			r=ext_raw_transfer(sb,base/BLOCK_SECTOR_SIZE,(uint8_t*)data+done,chunk,write);
		}else if(write&&sb->buffers.disk&&bdev_has_buffers(sb->disk)){
			r=mbuf_write(sb->disk,sb->media_generation,off+done,(uint8_t*)data+done,chunk,sb,NULL,false,NULL);
			ext_io_failure(sb,r);
		}else{
			r=ext_raw_transfer(sb,base/BLOCK_SECTOR_SIZE,bounce,block,false);
			if(!r&&write){
				memcpy(bounce+inside,(uint8_t*)data+done,chunk);
				r=ext_raw_transfer(sb,base/BLOCK_SECTOR_SIZE,bounce,block,true);
			}else if(!r)memcpy((uint8_t*)data+done,bounce+inside,chunk);
		}
		if(unlikely(r))break;
		done+=chunk;
	}
	free(bounce);
	return r;
}

int ext_raw_read(ext_super*sb,uint64_t off,void*data,size_t len){
	return ext_raw_io(sb,off,data,len,false);
}

int ext_raw_write(ext_super*sb,uint64_t off,const void*data,size_t len){
	if(unlikely(sb&&sb->read_only))RET(EROFS);
	return ext_raw_io(sb,off,(void*)data,len,true);
}

int ext_super_error_marker(ext_super*sb,bool*retryable){
	uint8_t raw[sizeof(sb->raw_super)];
	uint16_t state;
	uint32_t ro_compat;
	int r;
	*retryable=true;
	if((r=ext_raw_read(sb,1024,raw,sizeof(raw))))return r;
	ro_compat=ext_get_le32(raw+100);
	if(ext_get_le16(raw+56)!=EXT_MAGIC||
		((ro_compat&EXT_RO_METADATA_CSUM)&&
		ext_get_le32(raw+EXT_SUPER_CSUM_OFF)!=
		ext_crc32c(~0U,raw,EXT_SUPER_CSUM_OFF))){
		/* An unverifiable superblock is never rewritten. */
		*retryable=false;
		return EIO;
	}
	state=ext_get_le16(raw+58)|EXT_ERROR_FS;
	state&=(uint16_t)~EXT_VALID_FS;
	ext_put_le16(raw+58,state);
	if(ro_compat&EXT_RO_METADATA_CSUM)
		ext_put_le32(raw+EXT_SUPER_CSUM_OFF,
			ext_crc32c(~0U,raw,EXT_SUPER_CSUM_OFF));
	return ext_raw_io(sb,1024,raw,sizeof(raw),true);
}

static int ext_buf_read(ext_super*sb,uint64_t off,void*data,size_t len){
	int r=ext_check_media(sb);
	if(r)return ext_io_failure(sb,r);
	if(!bdev_has_buffers(sb->disk))return ext_raw_read(sb,off,data,len);
	return ext_io_failure(sb,mbuf_read(sb->disk,sb->media_generation,off,data,len,NULL));
}

static int ext_buf_write(ext_super*sb,uint64_t off,const void*data,size_t len){
	if(sb->read_only)return EROFS;
	if(!sb->buffers.disk||!bdev_has_buffers(sb->disk))return ext_raw_write(sb,off,data,len);
	return ext_io_failure(sb,mbuf_write(sb->disk,sb->media_generation,off,data,len,sb,&sb->buffers,false,NULL));
}

int ext_block_read(ext_super*sb,uint64_t block,void*data){
	size_t i;
	if(unlikely(!sb||block>=sb->blocks_count))RET(EIO);
	if(unlikely(sb->txn_failed))RET(EIO);
	for(i=0;i<sb->tx_count;i++)if(sb->tx_blocks[i].block==block){
		memcpy(data,sb->tx_blocks[i].data,sb->block_size);
		return 0;
	}
	if(unlikely(block>UINT64_MAX/sb->block_size))RET(EOVERFLOW);
	return ext_buf_read(sb,block*sb->block_size,data,sb->block_size);
}

int ext_block_write_direct(ext_super*sb,uint64_t block,const void*data){
	if(unlikely(!sb||block>=sb->blocks_count))RET(EIO);
	if(unlikely(block>UINT64_MAX/sb->block_size))RET(EOVERFLOW);
	return ext_buf_write(sb,block*sb->block_size,data,sb->block_size);
}

int ext_block_write(ext_super*sb,uint64_t block,const void*data){
	ext_tx_block*tx;
	size_t i;
	if(unlikely(!sb||block>=sb->blocks_count))RET(EIO);
	if(!sb->journal_active||!sb->txn_depth)
		return ext_block_write_direct(sb,block,data);
	for(i=0;i<sb->tx_count;i++)if(sb->tx_blocks[i].block==block){
		memcpy(sb->tx_blocks[i].data,data,sb->block_size);
		return 0;
	}
	if(unlikely(sb->tx_count>=sb->tx_capacity)){
		if(unlikely(sb->tx_capacity>=EXT_TX_MAX_BLOCKS))RET(ENOSPC);
		size_t capacity=sb->tx_capacity?sb->tx_capacity*2U:32U;
		if(capacity>EXT_TX_MAX_BLOCKS)capacity=EXT_TX_MAX_BLOCKS;
		if(unlikely(!(tx=realloc(sb->tx_blocks,capacity*sizeof(*tx)))))
			RET(ENOMEM);
		sb->tx_blocks=tx,sb->tx_capacity=capacity;
	}
	tx=&sb->tx_blocks[sb->tx_count];
	if(unlikely(!(tx->data=malloc(sb->block_size))))RET(ENOMEM);
	tx->block=block;
	memcpy(tx->data,data,sb->block_size);
	sb->tx_count++;
	return 0;
}

int ext_meta_write(ext_super*sb,uint64_t off,const void*data,size_t len){
	const uint8_t*src=data;
	uint8_t*raw=NULL;
	uint64_t block;
	size_t done=0,inside,chunk;
	int r=0;
	if(unlikely(!sb||(!data&&len)))RET(EINVAL);
	if(!len)return 0;
	if(sb->read_only)return EROFS;
	if(!sb->journal_active||!sb->txn_depth)
		return ext_buf_write(sb,off,data,len);
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	while(done<len){
		block=off/sb->block_size;
		inside=(size_t)(off%sb->block_size);
		chunk=MIN(len-done,(size_t)sb->block_size-inside);
		if(unlikely(block>=sb->blocks_count)){r=EIO;break;}
		if(unlikely((r=ext_block_read(sb,block,raw))!=0))break;
		memcpy(raw+inside,src+done,chunk);
		if(unlikely((r=ext_block_write(sb,block,raw))!=0))break;
		done+=chunk,off+=chunk;
	}
	free(raw);
	return r;
}

int ext_meta_read(ext_super*sb,uint64_t off,void*data,size_t len){
	uint8_t*dst=data;
	uint8_t*raw=NULL;
	uint64_t block;
	size_t done=0,inside,chunk;
	int r=0;
	if(unlikely(!sb||(!data&&len)))RET(EINVAL);
	if(!len)return 0;
	if(!sb->journal_active||!sb->txn_depth)
		return ext_buf_read(sb,off,data,len);
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	while(done<len){
		block=off/sb->block_size;
		inside=(size_t)(off%sb->block_size);
		chunk=MIN(len-done,(size_t)sb->block_size-inside);
		if(unlikely(block>=sb->blocks_count)){r=EIO;break;}
		if(unlikely((r=ext_block_read(sb,block,raw))!=0))break;
		memcpy(dst+done,raw+inside,chunk);
		done+=chunk,off+=chunk;
	}
	free(raw);
	return r;
}

int ext_bitmap_store(ext_super*sb,uint64_t block,const void*data){
	uint64_t pos;
	if(unlikely(!sb||block>=sb->blocks_count))RET(EIO);
	if(sb->read_only)return EROFS;
	if(sb->journal_active&&sb->txn_depth)return ext_block_write(sb,block,data);
	pos=block*sb->block_size;
	if(!sb->buffers.disk||!bdev_has_buffers(sb->disk))return ext_raw_write(sb,pos,data,sb->block_size);
	return ext_io_failure(sb,mbuf_write(sb->disk,sb->media_generation,pos,data,sb->block_size,sb,NULL,false,NULL));
}

int ext_super_sync(ext_super*sb,bool clean){
	uint16_t state;
	int r;
	if(unlikely(!sb))RET(EINVAL);
	if(sb->read_only&&!sb->error_seen)return 0;
	if(!sb->read_only&&sb->journal_active){
		if(clean)sb->incompat&=(uint32_t)~EXT_INCOMPAT_RECOVER;
		else sb->incompat|=EXT_INCOMPAT_RECOVER;
		ext_put_le32(sb->raw_super+96,sb->incompat);
	}
	ext_put_le32(sb->raw_super+12,(uint32_t)sb->free_blocks);
	ext_put_le32(sb->raw_super+16,sb->free_inodes);
	if(sb->has_64bit)ext_put_le32(sb->raw_super+344,(uint32_t)(sb->free_blocks>>32));
	state=ext_get_le16(sb->raw_super+58);
	if(sb->error_seen){
		state|=EXT_ERROR_FS;
		state&=(uint16_t)~EXT_VALID_FS;
	}else if(clean&&!sb->mounted_dirty)state|=EXT_VALID_FS;
	else state&=(uint16_t)~EXT_VALID_FS;
	ext_put_le16(sb->raw_super+58,state);
	ext_super_csum_set(sb);
	/* A detected error is already read-only; write only its error marker. */
	r=sb->read_only?ext_raw_io(sb,1024,sb->raw_super,sizeof(sb->raw_super),true):
		ext_meta_write(sb,1024,sb->raw_super,sizeof(sb->raw_super));
	if(r&&!ext_txn_can_undo(sb,r))sb->read_only=true;
	return r;
}

int ext_inode_location(ext_super*sb,uint32_t ino,uint64_t*off,uint32_t*group_out,uint32_t*index_out){
	uint32_t group,index;
	uint64_t base,delta;
	if(unlikely(!sb||!ino||ino>sb->inode_count))RET(EINVAL);
	group=(ino-1)/sb->inodes_per_group;
	index=(ino-1)%sb->inodes_per_group;
	if(unlikely(group>=sb->group_count))RET(EIO);
	base=sb->groups[group].inode_table;
	if(unlikely(base>=sb->blocks_count))RET(EIO);
	delta=(uint64_t)index*sb->inode_size;
	if(unlikely(base>UINT64_MAX/sb->block_size||delta>UINT64_MAX-base*sb->block_size))RET(EOVERFLOW);
	*off=base*sb->block_size+delta;
	if(group_out)*group_out=group;
	if(index_out)*index_out=index;
	return 0;
}

int ext_inode_read(ext_super*sb,uint32_t ino,ext_node*node){
	uint8_t*raw;
	uint64_t off,blocks;
	unsigned i;
	int r;
	if(unlikely(!node))RET(EINVAL);
	if(unlikely((r=ext_inode_location(sb,ino,&off,NULL,NULL))!=0))RET(r);
	if(unlikely(!(raw=malloc(sb->inode_size))))RET(ENOMEM);
	r=ext_meta_read(sb,off,raw,sb->inode_size);
	if(r)goto out;
	memzero(node,sizeof(*node));
	node->sb=sb,node->ino=ino;
	node->csum_seed=ext_inode_csum_seed(sb,ino,ext_get_le32(raw+100));
	node->mode=ext_get_le16(raw);
	node->uid=ext_get_le16(raw+2);
	node->gid=ext_get_le16(raw+24);
	node->dtime=ext_get_le32(raw+20);
	node->size=ext_get_le32(raw+4);
	if(S_ISREG(node->mode)&&(sb->ro_compat&EXT_RO_LARGE_FILE))
		node->size|=(uint64_t)ext_get_le32(raw+108)<<32;
	node->map_blocks=(node->size+sb->block_size-1)/sb->block_size;
	node->links=ext_get_le16(raw+26);
	blocks=ext_get_le32(raw+28);
	if(sb->ro_compat&EXT_RO_HUGE_FILE)
		blocks|=(uint64_t)ext_get_le16(raw+116)<<32;
	node->flags=ext_get_le32(raw+32);
	if(sb->inode_size>=128){
		node->uid|=(uint32_t)ext_get_le16(raw+120)<<16;
		node->gid|=(uint32_t)ext_get_le16(raw+122)<<16;
	}
	if(unlikely((node->flags&EXT_HUGE_FILE_FL)&&!(sb->ro_compat&EXT_RO_HUGE_FILE))){
		r=EIO;
		goto out;
	}
	if(node->flags&EXT_HUGE_FILE_FL)blocks*=sb->block_size/512U;
	node->sectors=blocks;
	node->file_acl=ext_get_le32(raw+104);
	if(sb->has_64bit&&sb->inode_size>=128)
		node->file_acl|=(uint64_t)ext_get_le16(raw+118)<<32;
	for(i=0;i<EXT_N_BLOCKS;i++)node->block[i]=ext_get_le32(raw+40+i*4);
	node->quota_sectors=node->sectors;
	node->quota_counted=sb->has_quota;
	if(unlikely((r=ext_inode_csum_verify(node,raw))!=0)){
		log_error("inode %u checksum mismatch",ino);
		goto out;
	}
	if(unlikely((r=ext_inode_times_load(node,raw))!=0))goto out;
	if(unlikely(!node->mode||(!S_ISREG(node->mode)&&!S_ISDIR(node->mode)&&
		!S_ISLNK(node->mode))))r=ENOTSUP;
	if(unlikely(node->flags&EXT_INLINE_DATA_FL))r=ENOTSUP;
	if(!r)r=ext_crypt_read_context(node,raw);
out:
	free(raw);
	return r;
}

int ext_inode_sync(ext_node*node){
	ext_super*sb=node?node->sb:NULL;
	uint8_t*raw;
	uint64_t off,blocks;
	unsigned i;
	bool large_file=false;
	int r;
	if(unlikely(!sb||!node->ino))RET(EINVAL);
	if(unlikely(sb->read_only))RET(EROFS);
	if(sb->inode_size<128&&(node->uid>UINT16_MAX||node->gid>UINT16_MAX))
		RET(EOVERFLOW);
	if(unlikely((r=ext_inode_location(sb,node->ino,&off,NULL,NULL))!=0))RET(r);
	if(unlikely(!(raw=malloc(sb->inode_size))))RET(ENOMEM);
	r=ext_meta_read(sb,off,raw,sb->inode_size);
	if(r)goto out;
	ext_put_le16(raw,node->mode);
	ext_put_le16(raw+2,(uint16_t)node->uid);
	ext_put_le16(raw+24,(uint16_t)node->gid);
	ext_put_le32(raw+20,node->dtime);
	ext_put_le32(raw+4,(uint32_t)node->size);
	ext_put_le16(raw+26,node->links);
	blocks=node->sectors;
	if(node->flags&EXT_HUGE_FILE_FL)blocks/=sb->block_size/512U;
	if(unlikely(!(sb->ro_compat&EXT_RO_HUGE_FILE)&&blocks>UINT32_MAX)){
		r=EFBIG;goto out;
	}
	ext_put_le32(raw+28,(uint32_t)blocks);
	ext_put_le32(raw+32,node->flags);
	for(i=0;i<EXT_N_BLOCKS;i++)ext_put_le32(raw+40+i*4,node->block[i]);
	ext_put_le32(raw+104,(uint32_t)node->file_acl);
	if(sb->inode_size>=128){
		ext_put_le16(raw+120,(uint16_t)(node->uid>>16));
		ext_put_le16(raw+122,(uint16_t)(node->gid>>16));
	}
	if(S_ISREG(node->mode)){
		if(node->size>INT32_MAX&&!(sb->ro_compat&EXT_RO_LARGE_FILE)){
			sb->ro_compat|=EXT_RO_LARGE_FILE;
			ext_put_le32(sb->raw_super+100,sb->ro_compat);
			large_file=true;
		}
		ext_put_le32(raw+108,(sb->ro_compat&EXT_RO_LARGE_FILE)?
			(uint32_t)(node->size>>32):0);
	}
	if(sb->ro_compat&EXT_RO_HUGE_FILE)
		ext_put_le16(raw+116,(uint16_t)(blocks>>32));
	if(sb->has_64bit)ext_put_le16(raw+118,(uint16_t)(node->file_acl>>32));
	ext_inode_times_store(node,raw);
	node->csum_seed=ext_inode_csum_seed(sb,node->ino,ext_get_le32(raw+100));
	ext_inode_csum_set(node,raw);
	r=ext_meta_write(sb,off,raw,sb->inode_size);
	if(!r&&large_file)r=ext_super_sync(sb,false);
	if(!r&&sb->has_quota&&node->quota_counted&&
		node->sectors!=node->quota_sectors){
		int64_t bytes=(int64_t)(node->sectors-node->quota_sectors)*512;
		r=ext_quota_account(node,0,bytes);
		if(!r)node->quota_sectors=node->sectors;
	}
out:
	free(raw);
	if(r&&(r==EIO||r==ESTALE||r==ENOMEDIUM))sb->read_only=true;
	return r;
}

/* Before the first change of orphan or quota_counted, which the media does not have. */
static void ext_node_txn_save(ext_node*node){
	if(node->txn_id==node->sb->txn_id)return;
	node->txn_id=node->sb->txn_id;
	node->txn_orphan=node->orphan;
	node->txn_quota_counted=node->quota_counted;
}

/* Of what is not on the media, references, names and the page cache outlive the transaction. */
int ext_nodes_reload(ext_super*sb){
	ext_node*saved=malloc(sizeof(*saved)),*n;
	int r=0;
	if(unlikely(!saved))RET(ENOMEM);
	for(n=fs_node_first(&sb->nodes);n;n=fs_node_next(&sb->nodes,&n->index)){
		/* Released already, and only kept by its last reference. */
		if(!n->links&&!n->unlinked)continue;
		if((r=ext_inode_read(sb,n->ino,saved)))break;
		n->mode=saved->mode,n->links=saved->links,n->flags=saved->flags;
		n->uid=saved->uid,n->gid=saved->gid;
		n->size=saved->size,n->sectors=saved->sectors,n->quota_sectors=saved->sectors;
		n->file_acl=saved->file_acl,n->dtime=saved->dtime,n->crypt=saved->crypt;
		memcpy(n->block,saved->block,sizeof(n->block));
		n->atime=saved->atime,n->atime_nsec=saved->atime_nsec;
		n->mtime=saved->mtime,n->mtime_nsec=saved->mtime_nsec;
		n->ctime=saved->ctime,n->ctime_nsec=saved->ctime_nsec;
		if(n->links)n->unlinked=false;
		if(n->txn_id==sb->txn_id)n->orphan=n->txn_orphan,n->quota_counted=n->txn_quota_counted;
		n->dir_version++;
	}
	free(saved);
	return r;
}

ext_node*ext_node_ref(ext_node*node){
	if(node)node->refs++;
	return node;
}

int ext_node_get(ext_super*sb,uint32_t ino,uint32_t parent,const char*name,ext_node**out){
	ext_node*n;
	int r;
	if(!sb||!out)return EINVAL;
	if((n=fs_node_find(&sb->nodes,ino))){
		ext_node_ref(n);
		if(parent)n->parent_ino=parent;
		if(name&&name[0])strlcpy(n->name,name,sizeof(n->name));
		*out=n;
		return 0;
	}
	if(!(n=zalloc(sizeof(*n))))return ENOMEM;
	if((r=ext_inode_read(sb,ino,n))){
		free(n);
		return r;
	}
	if(S_ISREG(n->mode)){
		filemap_init(&n->mapping,&ext_filemap_aops,n->size);
		n->mapping.private=n;
	}
	n->refs=1,n->parent_ino=parent;
	if(name)strlcpy(n->name,name,sizeof(n->name));
	if((r=fs_node_insert(&sb->nodes,&n->index,ino,n))){
		if(S_ISREG(n->mode))filemap_destroy(&n->mapping);
		free(n);
		return r;
	}
	*out=n;
	return 0;
}

void ext_attach(file*fo,ext_node*node){
	if(!fo||!node)return;
	fo->userdata=ext_node_ref(node);
	fo->type=ext_node_is_dir(node)?FILE_FOLDER:
		ext_node_is_symlink(node)?FILE_SYMLINK:FILE_NORMAL;
	fo->ino=node->ino;
	fo->mode=node->mode&07777;
	if(S_ISREG(node->mode))fo->f_mapping=&node->mapping;
}

static void ext_node_unlist(ext_node*node){
	if(!node||!node->sb)return;
	fs_node_erase(&node->sb->nodes,&node->index);
}

int ext_node_unref_locked(ext_node*node){
	int r=0;
	if(!node||!node->refs)return 0;
	if(--node->refs)return 0;
	if(node->unlinked){
		r=ext_inode_release(node);
		if(unlikely(r!=0))
			log_error("ext4: cannot release inode %u: %s",node->ino,strerror(r));
	}
	ext_node_unlist(node);
	ext_dir_cursor_destroy(node);
	if(S_ISREG(node->mode))filemap_destroy(&node->mapping);
	free(node);
	return r;
}

static int orphan_next_inode(ext_super*sb,uint32_t ino,uint32_t*next){
	uint8_t*raw;
	uint64_t off;
	int r;
	if((r=ext_inode_location(sb,ino,&off,NULL,NULL))!=0)return r;
	if(!(raw=malloc(sb->inode_size)))RET(ENOMEM);
	r=ext_meta_read(sb,off,raw,sb->inode_size);
	if(!r)*next=ext_get_le32(raw+20);
	free(raw);
	return r;
}

static int orphan_next_checked(ext_super*sb,uint32_t ino,uint32_t*next){
	if(!ino){
		*next=0;
		return 0;
	}
	if(unlikely(ino<sb->first_ino||ino>sb->inode_count||
		ino==EXT_RESIZE_INO))RET(EIO);
	return orphan_next_inode(sb,ino,next);
}

static int orphan_validate_chain(ext_super*sb,uint32_t head){
	uint32_t slow=head,fast=head;
	if(!head)return 0;
	while(fast){
		int r;
		if(unlikely((r=orphan_next_checked(sb,slow,&slow))!=0))
			return r;
		if(unlikely((r=orphan_next_checked(sb,fast,&fast))!=0))
			return r;
		if(!fast)break;
		if(unlikely((r=orphan_next_checked(sb,fast,&fast))!=0))
			return r;
		if(slow&&slow==fast)RET(EIO);
	}
	return 0;
}

int ext_orphan_add(ext_node*node){
	ext_super*sb=node?node->sb:NULL;
	uint32_t old_head;
	int r;
	if(unlikely(!sb||!node->ino))RET(EINVAL);
	if(unlikely(sb->read_only))RET(EROFS);
	if(node->orphan)return 0;
	if(unlikely(node->links))RET(EINVAL);
	ext_node_txn_save(node);
	old_head=ext_get_le32(sb->raw_super+232);
	node->dtime=old_head;
	node->orphan=true;
	ext_put_le32(sb->raw_super+232,node->ino);
	if((r=ext_inode_sync(node))!=0)goto rollback;
	if((r=ext_super_sync(sb,false))!=0)goto rollback;
	return 0;
rollback:
	ext_put_le32(sb->raw_super+232,old_head);
	node->dtime=0;
	node->orphan=false;
	return r;
}

int ext_orphan_del(ext_node*node){
	ext_super*sb=node?node->sb:NULL;
	uint32_t head,prev=0,cur,next;
	uint8_t*raw=NULL;
	uint64_t off;
	ext_node tmp;
	int r;
	if(unlikely(!sb||!node->ino))RET(EINVAL);
	if(!node->orphan)return 0;
	ext_node_txn_save(node);
	head=ext_get_le32(sb->raw_super+232);
	if(unlikely((r=orphan_validate_chain(sb,head))!=0))return r;
	cur=head;
	while(cur&&cur!=node->ino){
		prev=cur;
		if((r=orphan_next_inode(sb,cur,&next))!=0)return r;
		cur=next;
	}
	if(cur!=node->ino){
		node->dtime=0;
		node->orphan=false;
		return 0;
	}
	if(!prev){
		ext_put_le32(sb->raw_super+232,node->dtime);
		if((r=ext_super_sync(sb,false))!=0)return r;
	}else{
		if((r=ext_inode_location(sb,prev,&off,NULL,NULL))!=0)return r;
		if(!(raw=malloc(sb->inode_size)))RET(ENOMEM);
		if((r=ext_meta_read(sb,off,raw,sb->inode_size))!=0)goto out;
		ext_put_le32(raw+20,node->dtime);
		memzero(&tmp,sizeof(tmp));
		tmp.sb=sb,tmp.ino=prev;
		tmp.csum_seed=ext_inode_csum_seed(sb,prev,ext_get_le32(raw+100));
		ext_inode_csum_set(&tmp,raw);
		if((r=ext_meta_write(sb,off,raw,sb->inode_size))!=0)goto out;
		ext_node*cached=fs_node_find(&sb->nodes,prev);
		if(cached)cached->dtime=node->dtime;
	}
	node->dtime=0;
	node->orphan=false;
	r=0;
out:
	free(raw);
	return r;
}

static int ext_inode_bitmap_check(ext_super*sb,uint32_t group,uint32_t bit){
	uint8_t*raw;
	int r;
	if(unlikely(!sb||group>=sb->group_count))RET(EINVAL);
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	r=ext_block_read(sb,sb->groups[group].inode_bitmap,raw);
	if(!r)r=ext_group_verify_bitmap(sb,group,false,raw);
	if(!r&&!(raw[bit>>3]&(1U<<(bit&7))))r=EIO;
	free(raw);
	return r;
}

int ext_orphan_cleanup(ext_super*sb){
	uint32_t *list=NULL,head,cur,next;
	size_t count=0,capacity=0;
	bool tx=false;
	int r=0;
	if(unlikely(!sb))RET(EINVAL);
	if(!(head=ext_get_le32(sb->raw_super+232))||sb->read_only)return 0;
	if(unlikely((r=orphan_validate_chain(sb,head))!=0))goto out;
	for(cur=head;cur;cur=next){
		if(count>=capacity){
			uint32_t*replacement;
			capacity=capacity?capacity*2U:16U;
			if(!(replacement=realloc(list,capacity*sizeof(*list)))){
				r=ENOMEM;
				goto out;
			}
			list=replacement;
		}
		list[count++]=cur;
		if((r=orphan_next_inode(sb,cur,&next))!=0)goto out;
	}
	for(size_t i=0;i<count;i++){
		ext_node*node=NULL;
		uint64_t off;
		uint32_t g,bit;
		if((r=ext_node_get(sb,list[i],0,NULL,&node))!=0)goto out;
		if(unlikely(node->refs!=1||node->links||node==sb->journal||
			node==sb->quota_usr||node==sb->quota_grp)){
			int ur=ext_node_unref_locked(node);
			r=EIO;
			(void)ur;
			goto out;
		}
		if(unlikely(ext_node_deep_extent(node))){
			int ur=ext_node_unref_locked(node);
			r=ENOTSUP;
			(void)ur;
			goto out;
		}
		if((r=ext_inode_location(sb,node->ino,&off,&g,&bit))!=0||
			(r=ext_inode_bitmap_check(sb,g,bit))!=0){
			int ur=ext_node_unref_locked(node);
			(void)ur;
			goto out;
		}
		if(unlikely((r=ext_quota_check_ids(sb,node->uid,node->gid,
			node->projid))!=0)){
			int ur=ext_node_unref_locked(node);
			(void)ur;
			goto out;
		}
		if(unlikely((r=ext_node_unref_locked(node))!=0))goto out;
	}
	/*
	 * Persist the dirty marker before the first cleanup transaction.  A
	 * clean home superblock would let a later mount skip replay after a
	 * crash in the cleanup transaction and reuse stale orphan metadata.
	 */
	if(unlikely((r=ext_super_sync(sb,false))!=0))goto out;
	if(unlikely((r=ext_flush_media(sb))!=0))goto out;
	if((r=ext_txn_begin(sb))!=0)goto out;
	tx=true;
	ext_put_le32(sb->raw_super+232,0);
	if((r=ext_super_sync(sb,false))!=0)goto out;
	for(size_t i=0;i<count;i++){
		ext_node*node=NULL;
		if((r=ext_node_get(sb,list[i],0,NULL,&node))!=0)goto out;
		if(unlikely(node->refs!=1||node->links)){
			int ur=ext_node_unref_locked(node);
			r=EIO;
			(void)ur;
			goto out;
		}
		node->unlinked=true,node->orphan=false,node->dtime=0;
		if(unlikely((r=ext_node_unref_locked(node))!=0))goto out;
	}
out:
	if(tx){
		if(!r)r=ext_txn_commit(sb);
		else ext_txn_abort(sb,r);
	}
	free(list);
	return r;
}

static int ext_bitmap_write_bit(ext_super*sb,uint32_t group,uint32_t bit,bool set){
	uint8_t*raw;
	int r;
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	r=ext_block_read(sb,sb->groups[group].inode_bitmap,raw);
	if(!r){
		if(unlikely((r=ext_group_verify_bitmap(sb,group,false,raw))!=0))goto out;
		bool allocated=!!(raw[bit>>3]&(1U<<(bit&7)));
		if(unlikely(allocated==set)){
			r=EIO;
			sb->read_only=true;
			goto out;
		}
		if(set)raw[bit>>3]|=(uint8_t)(1U<<(bit&7));
		else raw[bit>>3]&=(uint8_t)~(1U<<(bit&7));
		r=ext_block_write(sb,sb->groups[group].inode_bitmap,raw);
		if(!r)sb->groups[group].inode_bitmap_dirty=true;
	}
out:
	free(raw);
	return r;
}

int ext_inode_alloc(ext_super*sb,uint16_t mode,uint32_t parent,const char*name,ext_node**out){
	uint8_t*bitmap,*zero;
	uint32_t g,bit,valid,ino,old_unused=0;
	uint64_t off;
	uid_t uid=0;
	gid_t gid=0;
	ext_node*n=NULL;
	int r=ENOSPC;
	if(unlikely(!sb||!out||sb->read_only))RET(sb&&sb->read_only?EROFS:EINVAL);
	*out=NULL;
	if(task_current())uid=(uid_t)task_current()->euid,gid=(gid_t)task_current()->egid;
	if(unlikely((r=ext_quota_check_ids(sb,uid,gid,0))!=0))RET(r);
	if(unlikely(!(bitmap=malloc(sb->block_size))))RET(ENOMEM);
	for(g=0;g<sb->group_count;g++){
		if(!sb->groups[g].free_inodes)continue;
		if(sb->groups[g].flags&EXT_BG_INODE_UNINIT){
			if(unlikely((r=ext_group_init_inode_bitmap(sb,g))!=0))goto done;
		}
		if(unlikely((r=ext_block_read(sb,sb->groups[g].inode_bitmap,bitmap))!=0))goto done;
		if(unlikely((r=ext_group_verify_bitmap(sb,g,false,bitmap))!=0))goto done;
		valid=MIN(sb->inodes_per_group,sb->inode_count-g*sb->inodes_per_group);
		for(bit=0;bit<valid;bit++){
			ino=g*sb->inodes_per_group+bit+1;
			if(ino<sb->first_ino)continue;
			if((sb->compat&EXT_COMPAT_RESIZE_INODE)&&ino==EXT_RESIZE_INO)continue;
			if(bitmap[bit>>3]&(1U<<(bit&7)))continue;
			bitmap[bit>>3]|=(uint8_t)(1U<<(bit&7));
			r=ext_bitmap_store(sb,sb->groups[g].inode_bitmap,bitmap);
			if(r)goto done;
			sb->groups[g].inode_bitmap_dirty=true;
			if(unlikely(!(zero=zalloc(sb->inode_size)))){
				r=ENOMEM;
				goto rollback_bit;
			}
			ext_inode_initialize_times(sb,zero);
			if(unlikely(!(n=zalloc(sizeof(*n))))){
				free(zero);
				r=ENOMEM;
				goto rollback_bit;
			}
			n->sb=sb,n->ino=ino,n->refs=1,n->mode=mode;
			if(S_ISREG(mode)){
				filemap_init(&n->mapping,&ext_filemap_aops,0);
				n->mapping.private=n;
			}
			n->uid=uid,n->gid=gid;
			r=ext_inode_times_load(n,zero);
			if(!r)r=ext_inode_location(sb,ino,&off,NULL,NULL);
			if(!r)r=ext_meta_write(sb,off,zero,sb->inode_size);
			free(zero);
			if(r){
				if(S_ISREG(n->mode))filemap_destroy(&n->mapping);
				free(n);
				n=NULL;
				goto rollback_bit;
			}
			n->links=S_ISDIR(mode)?2:1,n->parent_ino=parent;
			if(name)strlcpy(n->name,name,sizeof(n->name));
			if(sb->has_extents){
				n->flags|=EXT_EXTENTS_FL;
				n->block[0]=EXT_EXT_MAGIC;
				n->block[1]=4;
			}
			if(unlikely((r=ext_inode_sync(n))!=0)){
				if(S_ISREG(n->mode))filemap_destroy(&n->mapping);
				free(n);
				n=NULL;
				goto rollback_bit;
			}
			if(sb->has_quota){
				if(unlikely((r=ext_quota_account(n,1,0))!=0)){
					if(S_ISREG(n->mode))filemap_destroy(&n->mapping);
					free(n);
					n=NULL;
					goto rollback_bit;
				}
				n->quota_counted=true;
				n->quota_sectors=n->sectors;
			}
			sb->groups[g].free_inodes--,sb->free_inodes--;
			if(S_ISDIR(mode))sb->groups[g].used_dirs++;
			if(sb->ro_compat&(EXT_RO_GDT_CSUM|EXT_RO_METADATA_CSUM)){
				uint32_t last=bit+1;
				uint32_t unused=valid-last;
				old_unused=sb->groups[g].itable_unused;
				if(sb->groups[g].itable_unused>unused)
					sb->groups[g].itable_unused=unused;
			}
			if(unlikely((r=ext_group_sync(sb,g))!=0)||unlikely((r=ext_super_sync(sb,false))!=0))goto rollback_node;
			if((r=fs_node_insert(&sb->nodes,&n->index,ino,n)))goto rollback_node;
			*out=n;
			r=0;
			goto done;
rollback_node:
			sb->groups[g].free_inodes++,sb->free_inodes++;
			sb->groups[g].itable_unused=old_unused;
			if(S_ISDIR(mode)&&sb->groups[g].used_dirs)sb->groups[g].used_dirs--;
			if(sb->has_quota&&n->quota_counted&&
				ext_quota_account(n,-1,0)!=0)
				log_error("ext4: cannot roll back quota for inode %u",
					n->ino);
			free(n);n=NULL;
rollback_bit:
			ext_bitmap_write_bit(sb,g,bit,false);
			goto done;
		}
		r=EIO,sb->read_only=true;
		goto done;
	}
done:
	free(bitmap);
	return r;
}

static int ext_xattr_release(ext_node*node){
	ext_super*sb=node->sb;
	uint8_t*raw;
	uint64_t block=node->file_acl,saved_sectors=node->sectors;
	uint32_t refs;
	int r;
	if(!block)return 0;
	if(unlikely(block<sb->first_data_block||block>=sb->blocks_count))RET(EIO);
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	r=ext_block_read(sb,block,raw);
	if(!r&&unlikely(ext_get_le32(raw)!=EXT_XATTR_MAGIC||ext_get_le32(raw+8)!=1||!(refs=ext_get_le32(raw+4))))r=EIO;
	if(!r)r=ext_xattr_csum_verify(sb,block,raw);
	if(r){
		free(raw);
		return r;
	}
	node->file_acl=0;
	if(node->sectors>=sb->block_size/512U)node->sectors-=sb->block_size/512U;
	else node->sectors=0;
	if(unlikely((r=ext_inode_sync(node))!=0)){
		node->file_acl=block,node->sectors=saved_sectors;
		free(raw);
		return r;
	}
	if(refs>1){
		ext_put_le32(raw+4,refs-1);
		ext_xattr_csum_set(sb,block,raw);
		r=ext_block_write(sb,block,raw);
	}else r=ext_block_free(sb,block);
	free(raw);
	return r;
}

#ifdef CONFIG_SELFTEST
ext_release_point ext_test_release_fault;
#endif

/* Memory that runs out once, at the point a test asks for. */
static int ext_release_fault(ext_release_point point){
#ifdef CONFIG_SELFTEST
	if(unlikely(ext_test_release_fault==point)){
		ext_test_release_fault=EXT_FAULT_NONE;
		RET(ENOMEM);
	}
#endif
	(void)point;
	return 0;
}

int ext_inode_release(ext_node*node){
	ext_super*sb=node?node->sb:NULL;
	uint8_t*zero;
	uint64_t off;
	uint32_t g,bit;
	int r;
	if(unlikely(!sb||node->ino<sb->first_ino||
		((sb->compat&EXT_COMPAT_RESIZE_INODE)&&node->ino==EXT_RESIZE_INO)))RET(EINVAL);
	if(unlikely(sb->read_only))RET(EROFS);
	if(unlikely((r=ext_inode_location(sb,node->ino,&off,&g,&bit))!=0))RET(r);
	if(unlikely((r=ext_inode_bitmap_check(sb,g,bit))!=0)){
		if(r==EIO)sb->read_only=true;
		RET(r);
	}
	if(node->orphan&&unlikely((r=ext_orphan_del(node))!=0))RET(r);
	if(unlikely((r=ext_release_fault(EXT_FAULT_ORPHAN))!=0))RET(r);
	if(unlikely((r=ext_drop_blocks(node,0,true))!=0))RET(r);
	if(unlikely((r=ext_xattr_release(node))!=0))RET(r);
	if(sb->has_quota&&node->quota_counted){
		ext_node_txn_save(node);
		if(unlikely((r=ext_quota_account(node,-1,0))!=0))RET(r);
		node->quota_counted=false;
	}
	if(unlikely((r=ext_release_fault(EXT_FAULT_QUOTA))!=0))RET(r);
	if(unlikely(!(zero=zalloc(sb->inode_size))))RET(ENOMEM);
	r=ext_meta_write(sb,off,zero,sb->inode_size);
	free(zero);
	if(r)RET(r);
	ext_crypt_forget_nonce(node);
	if((r=ext_flush_media(sb)))return r;
	if(unlikely((r=ext_bitmap_write_bit(sb,g,bit,false))!=0))RET(r);
	sb->groups[g].free_inodes++,sb->free_inodes++;
	if(ext_node_is_dir(node)&&sb->groups[g].used_dirs)sb->groups[g].used_dirs--;
	if(unlikely((r=ext_group_sync(sb,g))!=0))RET(r);
	return ext_super_sync(sb,false);
}
