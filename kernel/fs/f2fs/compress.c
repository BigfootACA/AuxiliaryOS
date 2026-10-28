/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "f2fs"
#include"f2fs.h"
#include<kernel/core/log.h>

static int f2fs_cluster_read(f2fs_inode*inode,uint32_t cluster,uint8_t*output){
	uint32_t count=1U<<inode->log_cluster_size;
	size_t cluster_bytes=(size_t)count*F2FS_BLOCK_SIZE;
	uint8_t*compressed=NULL,*plain=NULL;
	uint32_t first;
	size_t pages=0,clen,produced=0;
	int r;
	if((r=f2fs_map_block(inode,cluster*count,&first)))return r;
	if(!(compressed=malloc((size_t)(count-1U)*F2FS_BLOCK_SIZE)))return ENOMEM;
	if(!(plain=malloc(cluster_bytes))){
		f2fs_free(compressed,(size_t)(count-1U)*F2FS_BLOCK_SIZE);
		return ENOMEM;
	}
	for(uint32_t i=1;i<count;i++){
		uint32_t block;
		if((r=f2fs_map_block(inode,cluster*count+i,&block)))goto out;
		if(!block||block==F2FS_NEW_ADDR||block==F2FS_COMPRESS_ADDR)break;
		if((r=f2fs_valid_block(inode->super,block)))goto out;
		if((r=optical_read(inode->super,(uint64_t)block*F2FS_BLOCK_SIZE,compressed+pages*F2FS_BLOCK_SIZE,F2FS_BLOCK_SIZE)))goto out;
		pages++;
	}
	if(!pages||pages*F2FS_BLOCK_SIZE<F2FS_COMPRESS_HEADER){
		r=EIO;
		goto out;
	}
	clen=optical_le32(compressed);
	if(!clen||clen>pages*F2FS_BLOCK_SIZE-F2FS_COMPRESS_HEADER){
		r=EIO;
		goto out;
	}
	if((inode->compress_flag&1U)&&optical_le32(compressed+4)!=
		f2fs_crc32(F2FS_MAGIC,compressed+F2FS_COMPRESS_HEADER,clen)){
		r=EIO;
		goto out;
	}
	if(inode->compress_algorithm==F2FS_COMPRESS_LZ4)
		r=optical_lz4_decompress(compressed+F2FS_COMPRESS_HEADER,clen,plain,cluster_bytes,&produced);
	else if(inode->compress_algorithm==F2FS_COMPRESS_ZSTD)r=EOPNOTSUPP;
	else r=EOPNOTSUPP;
	if(!r&&produced!=cluster_bytes)r=EIO;
	if(!r)memcpy(output,plain,cluster_bytes);
out:
	f2fs_free(compressed,(size_t)(count-1U)*F2FS_BLOCK_SIZE);
	f2fs_free(plain,cluster_bytes);
	return r;
}

int f2fs_compressed_read(optical_node*node,uint64_t offset,void*data,size_t length){
	f2fs_inode*inode=node?node->private:NULL;
	uint8_t*cluster=NULL;
	uint32_t count;
	size_t cluster_bytes;
	int r=0;
	if(!inode||!inode->compressed||!inode->log_cluster_size)return EINVAL;
	count=1U<<inode->log_cluster_size;
	cluster_bytes=(size_t)count*F2FS_BLOCK_SIZE;
	if(!(cluster=malloc(cluster_bytes)))return ENOMEM;
	while(length){
		uint64_t index=offset/cluster_bytes,inside=(size_t)(offset%cluster_bytes);
		uint32_t first;
		size_t part=MIN(length,cluster_bytes-inside);
		if(index>UINT32_MAX/count||(r=f2fs_map_block(inode,(uint32_t)index*count,&first)))break;
		if(first!=F2FS_COMPRESS_ADDR){
			r=f2fs_plain_read(inode,offset,data,part);
			if(r)break;
		}else{
			if((r=f2fs_cluster_read(inode,index,cluster)))break;
			memcpy(data,cluster+inside,part);
		}
		data=(uint8_t*)data+part;
		offset+=part;
		length-=part;
	}
	f2fs_free(cluster,cluster_bytes);
	return r;
}
