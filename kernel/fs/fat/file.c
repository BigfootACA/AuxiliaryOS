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

static uint32_t file_eoc(fat_super*sb){
	return sb->kind==FAT_KIND_12?0x0fffU:
		sb->kind==FAT_KIND_16?0xffffU:0x0fffffffU;
}

static int file_cluster(fat_node*node,uint32_t ordinal,uint32_t*cluster){
	int r=fat_chain_nth(node->sb,node->start,ordinal,cluster);
	if(r==EIO||r==ELOOP)fat_io_error(node->sb,r);
	return r;
}

/* The cluster after current; a broken chain makes the volume read-only. */
static int next_cluster(fat_super*sb,uint32_t current,uint32_t*next){
	int r=fat_entry_get(sb,current,next);
	if(r)return r;
	if(unlikely(fat_value_eoc(sb,*next)||fat_value_bad(sb,*next)||fat_value_reserved(sb,*next)||!fat_cluster_valid(sb,*next))){
		fat_io_error(sb,EIO);
		RET(EIO);
	}
	return 0;
}

/* Each table entry is a disk read: continue from the node's cursor rather
 * than walking the chain from its start on every call. */
static int seek_cluster(fat_node*node,uint32_t ordinal){
	fat_super*sb=node->sb;
	if(node->read_start!=node->start||!node->read_cluster||ordinal<node->read_index||node->read_chains!=sb->chains){
		node->read_start=node->start;
		node->read_cluster=node->start;
		node->read_index=0;
		node->read_chains=sb->chains;
	}
	while(node->read_index<ordinal){
		uint32_t next;
		if(unlikely(node->read_index>=sb->data_clusters)){
			fat_io_error(sb,ELOOP);
			RET(ELOOP);
		}
		int r=next_cluster(sb,node->read_cluster,&next);
		if(r)return r;
		node->read_cluster=next;
		node->read_index++;
	}
	return 0;
}

#define FAT_WRITABLE_BATCH_BYTES (128U*1024U)

int fat_file_read(file*fo,void*buff,size_t len,size_t*done,off_t*pos){
	fat_node*node=fat_file_node(fo);
	fat_super*sb=fat_file_super(fo);
	size_t bytes,off,left,total=0;
	uint32_t cluster,ordinal;
	off_t start=file_io_offset(fo,pos);
	int r=0;
	if(unlikely(!fo||!buff||!done||!node||!sb||start<0))RET(EINVAL);
	*done=0;
	if(unlikely(node->directory))RET(EISDIR);
	if(sb->read_only)return fat_file_read_cached(fo,buff,len,done,pos);
	/* A page fault reads as well, and cannot be told to come back after a signal. */
	mutex_lock_uninterruptible(&sb->lock);
	off=(size_t)start;
	if(off>=node->size||!len)goto out;
	left=MIN(len,(size_t)node->size-off);
	bytes=cluster_bytes(sb);
	if(unlikely(!node->start)){
		r=EIO;
		fat_io_error(sb,r);
		goto out;
	}
	ordinal=(uint32_t)(off/bytes);
	if(unlikely((r=seek_cluster(node,ordinal))!=0))goto out;
	cluster=node->read_cluster;
	while(left){
		/* One disk read spans physically contiguous clusters. */
		size_t count=MIN(left,bytes-(off%bytes));
		uint32_t last=cluster,next=0;
		while(count<left&&count<FAT_WRITABLE_BATCH_BYTES){
			if(unlikely(ordinal>=sb->data_clusters)){
				fat_io_error(sb,ELOOP);
				r=ELOOP;
				break;
			}
			if((r=next_cluster(sb,last,&next)))break;
			if(next!=last+1)break;
			last=next,next=0,ordinal++;
			node->read_cluster=last,node->read_index=ordinal;
			count+=MIN(left-count,bytes);
		}
		if(r)break;
		if(unlikely((r=fat_raw_read(sb,fat_cluster_offset(sb,cluster)+off%bytes,(uint8_t*)buff+total,count))!=0))break;
		off+=count,total+=count,left-=count;
		if(!left)break;
		if(!next&&(r=next_cluster(sb,last,&next)))break;
		cluster=next,ordinal++;
		node->read_cluster=cluster,node->read_index=ordinal;
	}
	file_io_advance(fo,pos,total);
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

static int restore_extent(fat_node*node,uint32_t old_start,uint32_t old_size){
	fat_super*sb=node->sb;
	size_t bytes=cluster_bytes(sb);
	uint32_t want=old_size?(uint32_t)(((uint64_t)old_size+bytes-1)/bytes):0;
	int r=0;
	sb->recovery_depth++;
	if(!old_size){
		if(node->start&&node->start!=old_start)
			r=fat_chain_free(sb,node->start);
		node->start=old_start;
	}else{
		node->start=old_start;
		r=fat_chain_resize(node,want);
	}
	node->size=old_size;
	if(r){
		sb->recovery_depth--;
		return r;
	}
	r=fat_dir_update(node);
	sb->recovery_depth--;
	return r;
}

static int find_free_clusters(
	fat_super*sb,uint32_t want,uint32_t**list,uint32_t*count
){
	uint32_t*clusters=NULL,cur,start,value,found=0;
	int r=0;
	if(!want){*list=NULL,*count=0;return 0;}
	if(!(clusters=malloc((size_t)want*sizeof(*clusters))))RET(ENOMEM);
	start=fat_cluster_valid(sb,sb->free_hint)?sb->free_hint:2,cur=start;
	do{
		if((r=fat_entry_get(sb,cur,&value))!=0)break;
		if(!value)clusters[found++]=cur;
		if(found==want)break;
		cur=cur==sb->max_cluster?2:cur+1;
	}while(cur!=start);
	if(!r&&found!=want)r=ENOSPC;
	if(r){free(clusters);return r;}
	*list=clusters,*count=found;
	return 0;
}

static int zero_cluster(fat_super*sb,uint32_t cluster){
	static const uint8_t zero[256]={0};
	uint64_t at=fat_cluster_offset(sb,cluster);
	size_t left=cluster_bytes(sb),part;
	int r;
	while(left){
		part=MIN(left,sizeof(zero));
		if((r=fat_raw_write(sb,at,zero,part))!=0)return r;
		at+=part,left-=part;
	}
	return 0;
}

static int write_prepared_range(
	fat_node*node,uint32_t off,const void*data,uint32_t len,
	uint32_t old_clusters,const uint32_t*new_clusters,uint32_t new_count,
	uint32_t*written
){
	fat_super*sb=node->sb;
	size_t bytes=cluster_bytes(sb);
	uint8_t zero[256]={0};
	uint32_t total=0,cluster;
	int r=0;
	while(total<len){
		uint32_t ordinal=(off+total)/(uint32_t)bytes;
		size_t inside=(off+total)%bytes;
		size_t chunk=MIN((size_t)(len-total),bytes-inside);
		if(ordinal<old_clusters){
			if((r=fat_chain_nth(sb,node->start,ordinal,&cluster))!=0)break;
		}else if(ordinal-old_clusters<new_count)
			cluster=new_clusters[ordinal-old_clusters];
		else{r=EIO;break;}
		if(data)r=fat_raw_write(sb,fat_cluster_offset(sb,cluster)+inside,
			(const uint8_t*)data+total,chunk);
		else{
			size_t left=chunk,part;
			uint64_t at=fat_cluster_offset(sb,cluster)+inside;
			while(left){
				part=MIN(left,sizeof(zero));
				if((r=fat_raw_write(sb,at,zero,part))!=0)break;
				at+=part,left-=part;
			}
		}
		if(r)break;
		total+=chunk;
	}
	if(written)*written=total;
	return r;
}

static int write_growth(
	fat_node*node,uint32_t off,const void*data,uint32_t len,
	uint32_t new_size,uint32_t*done
){
	fat_super*sb=node->sb;
	size_t bytes=cluster_bytes(sb);
	uint32_t old_size=node->size,old_clusters,new_clusters_count=0;
	uint32_t*want=NULL,total=0,gap=0;
	uint32_t old_tail;
	int r;
	old_clusters=old_size?(uint32_t)(((uint64_t)old_size+bytes-1)/bytes):0;
	/* Drop clusters left behind by a crash before extending the chain again. */
	if((r=fat_chain_resize(node,old_clusters))!=0)return r;
	if((r=find_free_clusters(
		sb,(uint32_t)(((uint64_t)new_size+bytes-1)/bytes)-old_clusters,
		&want,&new_clusters_count
	))!=0)return r;
	/* Clear every unpublished cluster before it can become file data. */
	for(uint32_t i=0;i<new_clusters_count;i++)
		if((r=zero_cluster(sb,want[i]))!=0)goto fail;
	if(off>old_size){
		gap=off-old_size;
		if((r=write_prepared_range(
			node,old_size,NULL,gap,old_clusters,want,new_clusters_count,&total
		))!=0||total!=gap)goto fail;
	}
	total=0;
	if(len){
		if((r=write_prepared_range(
			node,off,data,len,old_clusters,want,new_clusters_count,&total
		))!=0||total!=len)goto fail;
	}
	if(new_clusters_count){
		for(uint32_t i=0;i<new_clusters_count;i++){
			uint32_t next=i+1<new_clusters_count?want[i+1]:file_eoc(sb);
			if((r=fat_entry_set(sb,want[i],next))!=0)goto fail;
		}
		if(old_clusters){
			if((r=fat_chain_nth(sb,node->start,old_clusters-1,&old_tail))!=0)goto fail;
			if((r=fat_entry_set(sb,old_tail,want[0]))!=0)goto fail;
		}else node->start=want[0];
	}
	if(unlikely(sb->write_crash_stage==1)){
		(void)fat_flush_media(sb);
		fat_mark_crashed(sb);
		r=ECANCELED;
		goto fail;
	}
	node->size=new_size;
	if((r=fat_dir_update(node))!=0){
		if(!(r==ECANCELED&&sb->test_crash))node->size=old_size;
		goto fail;
	}
	if(new_clusters_count){
		sb->free_hint=want[new_clusters_count-1]==sb->max_cluster?
			2:want[new_clusters_count-1]+1;
		if(sb->free_count_valid&&sb->free_clusters>=new_clusters_count)
			sb->free_clusters-=new_clusters_count;
	}
	free(want);
	if(done)*done=len;
	return 0;
fail:
	fat_io_error(sb,r);
	free(want);
	return r?:EIO;
}

int fat_file_write(
	file*fo,const void*buff,size_t len,size_t*done,off_t*pos
){
	fat_node*node=fat_file_node(fo);
	fat_super*sb=fat_file_super(fo);
	uint64_t end64;
	uint32_t off,end,gap=0,zeroed=0,written=0,old_size,old_start;
	off_t start=file_io_offset(fo,pos);
	bool changed=false;
	int r=0,meta;
	if(unlikely(!fo||!buff||!done||!node||!sb||start<0))RET(EINVAL);
	*done=0;
	if(unlikely(node->directory))RET(EISDIR);
	if(!len)return 0;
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
	/* Serialize EOF selection across independent O_APPEND handles. */
	if(!pos&&has_bit(fo->flags,FILE_APPEND))start=node->size;
	end64=(uint64_t)start+len;
	if(unlikely(end64>UINT32_MAX)){
		r=EFBIG;
		goto out;
	}
	off=(uint32_t)start,end=(uint32_t)end64;
	old_size=node->size,old_start=node->start;
	if(end>old_size){
		r=write_growth(node,off,buff,len,end,&written);
		if(!r){
			*done=written;
			file_io_advance(fo,pos,written);
		}else written=0;
		goto out;
	}
	if(unlikely((r=ensure_bytes(node,MAX(old_size,end)))!=0))goto out;
	changed=true;
	/* Publish a newly allocated first cluster before any size can expose it. */
	if(!old_size&&node->start&&unlikely((r=fat_dir_update(node))!=0)){
		goto rollback;
	}
	if(off>old_size){
		gap=off-old_size;
		if(unlikely((r=write_allocated(node,old_size,NULL,gap,&zeroed))!=0)||zeroed!=gap)
			goto rollback;
	}
	r=write_allocated(node,off,buff,(uint32_t)len,&written);
	if(r)goto rollback;
	if(written&&off+written>node->size){
		node->size=off+written;
		meta=fat_dir_update(node);
		if(unlikely(meta)){
			r=meta;
			goto rollback;
		}
	}
	file_io_advance(fo,pos,written);
	*done=written;
	goto out;
rollback:
	if(changed){
		int restore=restore_extent(node,old_start,old_size);
		if(restore)fat_io_error(sb,restore);
	}
	written=0;
out:
	mutex_unlock(&sb->lock);
	return r;
}

int fat_file_truncate(file*fo,uint64_t requested){
	fat_node*node=fat_file_node(fo);
	fat_super*sb=fat_file_super(fo);
	uint32_t size,old_size,old_start,written=0;
	size_t bytes;
	int r=0;
	if(unlikely(!fo||!node||!sb))RET(EINVAL);
	if(unlikely(node->directory))RET(EISDIR);
	if(unlikely(requested>UINT32_MAX))RET(EFBIG);
	size=(uint32_t)requested;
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
	old_size=node->size,old_start=node->start;
	if(size==old_size)goto out;
	bytes=cluster_bytes(sb);
	if(size>old_size){
		r=write_growth(node,old_size,NULL,size-old_size,size,&written);
		goto out;
	}
	/* Persist the shorter logical file before releasing any of its clusters. */
	node->size=size;
	if(!size)node->start=0;
	r=fat_dir_update(node);
	if(!r)r=fat_flush_media(sb);
	if(unlikely(r)){
		if(sb->crashed)goto out;
		/* Either size may be on the media, and the chain still covers both. */
		node->size=old_size,node->start=old_start;
		if(r!=EIO||fat_dir_update(node))fat_io_error(sb,r);
		goto out;
	}
	/* Tail bytes are beyond EOF now, and a crash after this point still
	 * leaves the committed prefix intact and recovery trims the chain. */
	if(size&&size%bytes){
		uint32_t clear=(uint32_t)(bytes-size%bytes);
		if(unlikely((r=write_allocated(node,size,NULL,clear,&written))!=0)||written!=clear){
			if(!r)r=EIO;
			fat_io_error(sb,r);
			goto out;
		}
	}
	if(!size)r=fat_chain_free(sb,old_start);
	else r=fat_chain_resize(node,(uint32_t)(((uint64_t)size+bytes-1)/bytes));
	if(unlikely(r))fat_io_error(sb,r);
	goto out;
out:
	mutex_unlock(&sb->lock);
	return r;
}

int fat_file_get_size(file*fo,size_t*size){
	fat_node*node=fat_file_node(fo);
	fat_super*sb=fat_file_super(fo);
	int r;
	if(unlikely(!fo||!size||!node||!sb))RET(EINVAL);
	if(unlikely((r=mutex_lock(&sb->lock))!=0))return r;
	*size=node->directory?0:node->size;
	mutex_unlock(&sb->lock);
	return 0;
}
