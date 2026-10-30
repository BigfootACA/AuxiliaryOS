/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"fat.h"

#define FAT_READ_BATCH_BYTES (128U*1024U)

/* The mount lock serializes the immutable table window and inode cursors.
 * No cached entry can outlive a media incarnation or serve a writable mount. */
static int read_next(fat_super*sb,uint32_t cluster,uint32_t*next){
	uint64_t table_size=(uint64_t)sb->sectors_per_fat*sb->bytes_per_sector;
	uint64_t base=((uint64_t)sb->first_fat_sector+(uint64_t)sb->active_fat*sb->sectors_per_fat)*sb->bytes_per_sector;
	uint64_t offset=sb->kind==FAT_KIND_12?cluster+cluster/2:(uint64_t)cluster*(sb->kind==FAT_KIND_16?2:4);
	size_t length=sb->kind==FAT_KIND_32?4:2,done=0;
	uint8_t entry[4];
	int r=fat_check_media(sb);
	if(r)return r;
	if(!fat_cluster_valid(sb,cluster)||offset>table_size||length>table_size-offset)return EIO;
	while(done<length){
		if(!sb->read_table_valid||offset<sb->read_table_offset||offset-sb->read_table_offset>=sb->read_table_valid){
			sb->read_table_offset=offset/sizeof(sb->read_table)*sizeof(sb->read_table);
			sb->read_table_valid=0;
			size_t bytes=MIN(sizeof(sb->read_table),table_size-sb->read_table_offset);
			if((r=fat_raw_read(sb,base+sb->read_table_offset,sb->read_table,bytes)))return r;
			sb->read_table_valid=bytes;
		}
		size_t inside=offset-sb->read_table_offset,bytes=MIN(length-done,sb->read_table_valid-inside);
		memcpy(entry+done,sb->read_table+inside,bytes);
		offset+=bytes,done+=bytes;
	}
	if(sb->kind==FAT_KIND_12){
		uint32_t value=fat_get_le16(entry);
		*next=cluster&1?value>>4:value&0x0fff;
	}else if(sb->kind==FAT_KIND_16)*next=fat_get_le16(entry);
	else *next=fat_get_le32(entry)&0x0fffffff;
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
	mutex_lock(&sb->lock);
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
