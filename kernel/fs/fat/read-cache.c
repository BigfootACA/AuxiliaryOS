/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"fat.h"

#define FAT_READ_BATCH_BYTES (128U*1024U)

static int read_next(fat_super*sb,uint32_t cluster,uint32_t*next){
	if(!fat_cluster_valid(sb,cluster))return EIO;
	int r=fat_entry_get(sb,cluster,next);
	if(r)return r;
	if(fat_value_eoc(sb,*next)||fat_value_bad(sb,*next)||fat_value_reserved(sb,*next)||!fat_cluster_valid(sb,*next))return EIO;
	return 0;
}

static int read_cluster(fat_node*node,uint32_t index,uint32_t*cluster){
	if(index>=node->sb->data_clusters)return ELOOP;
	if(node->read_start!=node->start||!node->read_cluster||index<node->read_index){
		node->read_start=node->start;
		node->read_cluster=node->start;
		node->read_index=0;
	}
	while(node->read_index<index){
		uint32_t next;
		int r=read_next(node->sb,node->read_cluster,&next);
		if(r)return r;
		node->read_cluster=next;
		node->read_index++;
	}
	*cluster=node->read_cluster;
	return fat_cluster_valid(node->sb,*cluster)?0:EIO;
}

int fat_file_read_cached(
	file*fo,void*buffer,size_t length,size_t*done,off_t*pos
){
	fat_node*node=fat_file_node(fo);
	fat_super*sb=fat_file_super(fo);
	off_t start=file_io_offset(fo,pos);
	if(!fo||!buffer||!done||!node||!sb||start<0)return EINVAL;
	if(node->directory)return EISDIR;
	size_t total=0,offset=(size_t)start;
	size_t bytes=(size_t)sb->bytes_per_sector*sb->sectors_per_cluster;
	uint32_t cluster,index=(uint32_t)(offset/bytes);
	int r=0;
	/* For a page fault too, as in fat_file_read(). */
	mutex_lock_uninterruptible(&sb->lock);
	if(!sb->read_only){
		mutex_unlock(&sb->lock);
		return fat_file_read(fo,buffer,length,done,pos);
	}
	if(offset>=node->size||!length)goto out;
	if((r=fat_check_media(sb)))goto out;
	length=MIN(length,(size_t)node->size-offset);
	if((r=read_cluster(node,index,&cluster)))goto out;
	while(total<length){
		size_t remaining=length-total,count=MIN(MIN(remaining,bytes-offset%bytes),(size_t)FAT_READ_BATCH_BYTES);
		uint32_t last=cluster,next=0,advanced=0;
		int pending=0;
		while(count<remaining&&count<FAT_READ_BATCH_BYTES&&(offset+count)%bytes==0){
			if(index+advanced+1>=sb->data_clusters){
				pending=ELOOP;
				break;
			}
			if((pending=read_next(sb,last,&next)))break;
			if(next!=last+1)break;
			last=next;
			next=0;
			advanced++;
			count+=MIN(MIN(remaining-count,bytes),(size_t)FAT_READ_BATCH_BYTES-count);
		}
		r=fat_raw_read(sb,fat_cluster_offset(sb,cluster)+offset%bytes,(uint8_t*)buffer+total,count);
		if(r)break;
		node->read_cluster=last;
		node->read_index=index+advanced;
		total+=count,offset+=count;
		if(pending){
			r=pending;
			break;
		}
		if(total==length)break;
		if(offset%bytes){
			index+=advanced;
			cluster=last;
			continue;
		}
		if(!next&&(r=read_next(sb,last,&next)))break;
		index+=advanced+1;
		cluster=next;
	}
out:
	file_io_advance(fo,pos,total);
	*done=total;
	mutex_unlock(&sb->lock);
	return r;
}
