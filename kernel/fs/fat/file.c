/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * FAT regular-file I/O and truncation
 */

#include"fat.h"

static size_t cluster_bytes(fat_super*sb){
	return (size_t)sb->bytes_per_sector*sb->sectors_per_cluster;
}

static int file_cluster(fat_node*node,uint32_t ordinal,uint32_t*cluster){
	int r=fat_chain_nth(node->sb,node->start,ordinal,cluster);
	if(r==EIO||r==ELOOP)node->sb->read_only=true;
	return r;
}

int fat_file_read(file*fo,void*buff,size_t len,size_t*done){
	fat_node*node=fat_file_node(fo);
	fat_super*sb=fat_file_super(fo);
	size_t bytes,off,left,chunk,total=0;
	uint32_t cluster,next,walked=1;
	int r=0;
	if(unlikely(!fo||!buff||!done||!node||!sb||fo->pos<0))RET(EINVAL);
	*done=0;
	if(unlikely(node->directory))RET(EISDIR);
	if(sb->read_only)return fat_file_read_cached(fo,buff,len,done);
	mutex_lock(&sb->lock);
	off=(size_t)fo->pos;
	if(off>=node->size||!len)goto out;
	left=MIN(len,(size_t)node->size-off);
	bytes=cluster_bytes(sb);
	if(unlikely(!node->start)){
		r=EIO;
		sb->read_only=true;
		goto out;
	}
	if(unlikely((r=file_cluster(node,(uint32_t)(off/bytes),&cluster))!=0))goto out;
	while(left){
		chunk=MIN(left,bytes-(off%bytes));
		if(unlikely((r=fat_raw_read(sb,fat_cluster_offset(sb,cluster)+off%bytes,(uint8_t*)buff+total,chunk))!=0))break;
		off+=chunk,total+=chunk,left-=chunk;
		if(!left)break;
		if(unlikely(++walked>sb->data_clusters)){
			r=ELOOP;
			sb->read_only=true;
			break;
		}
		if(unlikely((r=fat_entry_get(sb,cluster,&next))!=0))break;
		if(unlikely(fat_value_eoc(sb,next)||fat_value_bad(sb,next)||fat_value_reserved(sb,next)||!fat_cluster_valid(sb,next))){
			r=EIO;
			sb->read_only=true;
			break;
		}
		cluster=next;
	}
	fo->pos+=(off_t)total;
	*done=total;
out:
	mutex_unlock(&sb->lock);
	return r;
}

static int write_allocated(fat_node*node,uint32_t off,const void*data,uint32_t len,uint32_t*written){
	fat_super*sb=node->sb;
	size_t bytes=cluster_bytes(sb),chunk;
	uint32_t cluster,total=0;
	int r=0;
	while(total<len){
		if(unlikely((r=file_cluster(node,off/(uint32_t)bytes,&cluster))!=0))break;
		chunk=MIN((size_t)(len-total),bytes-(off%bytes));
		if(data)r=fat_raw_write(sb,fat_cluster_offset(sb,cluster)+off%bytes,(const uint8_t*)data+total,chunk);
		else{
			uint8_t zero[256]={0};
			size_t left=chunk,part;
			uint64_t at=fat_cluster_offset(sb,cluster)+off%bytes;
			while(left){
				part=MIN(left,sizeof(zero));
				if((r=fat_raw_write(sb,at,zero,part))!=0)break;
				at+=part,left-=part;
			}
		}
		if(unlikely(r))break;
		off+=(uint32_t)chunk,total+=(uint32_t)chunk;
	}
	if(written)*written=total;
	return r;
}

static int ensure_bytes(fat_node*node,uint32_t size){
	size_t bytes=cluster_bytes(node->sb);
	uint32_t want=size?(uint32_t)(((uint64_t)size+bytes-1)/bytes):0;
	return fat_chain_resize(node,want);
}

int fat_file_write(file*fo,const void*buff,size_t len,size_t*done){
	fat_node*node=fat_file_node(fo);
	fat_super*sb=fat_file_super(fo);
	uint64_t end64;
	uint32_t off,end,gap=0,zeroed=0,written=0,old_size;
	int r=0,meta;
	if(unlikely(!fo||!buff||!done||!node||!sb||fo->pos<0))RET(EINVAL);
	*done=0;
	if(unlikely(node->directory))RET(EISDIR);
	if(!len)return 0;
	mutex_lock(&sb->lock);
	if(unlikely(sb->read_only)){
		r=EROFS;
		goto out;
	}
	/* Serialize EOF selection across independent O_APPEND handles. */
	if(has_bit(fo->flags,FILE_APPEND))fo->pos=node->size;
	end64=(uint64_t)fo->pos+len;
	if(unlikely(end64>UINT32_MAX)){
		r=EFBIG;
		goto out;
	}
	off=(uint32_t)fo->pos,end=(uint32_t)end64;
	old_size=node->size;
	if(unlikely((r=ensure_bytes(node,MAX(old_size,end)))!=0))goto out;
	/* Publish a newly allocated first cluster before any size can expose it. */
	if(!old_size&&node->start&&unlikely((r=fat_dir_update(node))!=0)){
		sb->read_only=true;
		goto out;
	}
	if(off>old_size){
		gap=off-old_size;
		if(unlikely((r=write_allocated(node,old_size,NULL,gap,&zeroed))!=0)||zeroed!=gap)
			goto out;
	}
	r=write_allocated(node,off,buff,(uint32_t)len,&written);
	if(written&&off+written>node->size){
		node->size=off+written;
		meta=fat_dir_update(node);
		if(unlikely(meta)){
			node->size=old_size;
			sb->read_only=true;
			if(!r)r=meta;
		}
	}
	fo->pos+=(off_t)written;
	*done=written;
out:
	mutex_unlock(&sb->lock);
	return r;
}

int fat_file_truncate(file*fo,size_t requested){
	fat_node*node=fat_file_node(fo);
	fat_super*sb=fat_file_super(fo);
	uint32_t size,old_size,old_start,written=0;
	size_t bytes;
	int r=0;
	if(unlikely(!fo||!node||!sb))RET(EINVAL);
	if(unlikely(node->directory))RET(EISDIR);
	if(unlikely(requested>UINT32_MAX))RET(EFBIG);
	size=(uint32_t)requested;
	mutex_lock(&sb->lock);
	if(unlikely(sb->read_only)){
		r=EROFS;
		goto out;
	}
	old_size=node->size,old_start=node->start;
	if(size==old_size)goto out;
	bytes=cluster_bytes(sb);
	if(size>old_size){
		if(unlikely((r=ensure_bytes(node,size))!=0))goto out;
		if(!old_size&&node->start&&unlikely((r=fat_dir_update(node))!=0)){
			sb->read_only=true;
			goto out;
		}
		if(unlikely((r=write_allocated(node,old_size,NULL,size-old_size,&written))!=0)||written!=size-old_size)goto out;
		node->size=size;
		if(unlikely((r=fat_dir_update(node))!=0)){
			node->size=old_size,sb->read_only=true;
			goto out;
		}
		goto out;
	}
	/* Do not expose stale tail bytes if this file is grown again later. */
	if(size&&size%bytes){
		uint32_t clear=(uint32_t)(bytes-size%bytes);
		if(unlikely((r=write_allocated(node,size,NULL,clear,&written))!=0)||written!=clear)
			goto out;
	}
	/* Persist the shorter logical file before releasing any of its clusters. */
	node->size=size;
	if(!size)node->start=0;
	if(unlikely((r=fat_dir_update(node))!=0)){
		node->size=old_size,node->start=old_start,sb->read_only=true;
		goto out;
	}
	if(!size)r=fat_chain_free(sb,old_start);
	else r=fat_chain_resize(node,(uint32_t)(((uint64_t)size+bytes-1)/bytes));
	if(unlikely(r))sb->read_only=true;
out:
	mutex_unlock(&sb->lock);
	return r;
}

int fat_file_get_size(file*fo,size_t*size){
	fat_node*node=fat_file_node(fo);
	fat_super*sb=fat_file_super(fo);
	if(unlikely(!fo||!size||!node||!sb))RET(EINVAL);
	mutex_lock(&sb->lock);
	*size=node->directory?0:node->size;
	mutex_unlock(&sb->lock);
	return 0;
}
