/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"optical.h"
#include<kernel/mm/page.h>

#define OPTICAL_READ_CACHE_BYTES (64U*1024U)

int optical_cached_read(optical_node*node,uint64_t offset,void*data,size_t length,size_t*done){
	if(!node||!done||(!data&&length))return EINVAL;
	*done=0;
	int error=optical_check_media(node->super);
	if(error||offset>=node->size||!length)return error;
	if(node->inline_data||node->size<OPTICAL_READ_CACHE_BYTES||length>=OPTICAL_READ_CACHE_BYTES)
		return optical_node_read(node,offset,data,length,done);
	if((error=mutex_lock(&node->cache_lock)))return error;
	if(!node->read_cache)node->read_cache=mm_slab_alloc_flags(OPTICAL_READ_CACHE_BYTES,0);
	if(!node->read_cache){
		mutex_unlock(&node->cache_lock);
		return optical_node_read(node,offset,data,length,done);
	}
	length=(size_t)MIN((uint64_t)length,node->size-offset);
	while(*done<length){
		if((error=optical_check_media(node->super)))break;
		if(!node->cache_valid||offset<node->cache_offset||offset-node->cache_offset>=node->cache_valid){
			node->cache_offset=offset/OPTICAL_READ_CACHE_BYTES*OPTICAL_READ_CACHE_BYTES;
			node->cache_valid=0;
			size_t fetched=0;
			error=optical_node_read(node,node->cache_offset,node->read_cache,OPTICAL_READ_CACHE_BYTES,&fetched);
			if(error){
				/* A bad later sector must not fail an otherwise readable prefix. */
				size_t direct=0;
				error=optical_node_read(node,offset,(uint8_t*)data+*done,length-*done,&direct);
				*done+=direct;
				break;
			}
			node->cache_valid=fetched;
			if(!fetched){
				error=EIO;
				break;
			}
		}
		size_t inside=(size_t)(offset-node->cache_offset),part=MIN(length-*done,node->cache_valid-inside);
		memcpy((uint8_t*)data+*done,(uint8_t*)node->read_cache+inside,part);
		*done+=part;
		offset+=part;
	}
	if(!error)error=optical_check_media(node->super);
	mutex_unlock(&node->cache_lock);
	return error;
}
