/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"fs.h"
#include"node-index.h"
#include<kernel/mm/page.h>

static uint64_t node_hash(uint64_t key){
	key^=key>>33;key*=UINT64_C(0xff51afd7ed558ccd);key^=key>>33;
	return key;
}

void*fs_node_find(fs_node_index*index,uint64_t key){
	for(list*l=hashmap_bucket(&index->table,node_hash(key));l;l=list_next(l)){
		index->comparisons++;
		container_val(entry,l,fs_node_entry,hash);
		if(entry->key==key)return entry->value;
	}
	return NULL;
}

void*fs_node_first(fs_node_index*index){
	for(size_t i=0;i<index->table.nbuckets;i++){
		list*l=index->table.buckets[i];
		if(l){container_val(entry,l,fs_node_entry,hash);return entry->value;}
	}
	return NULL;
}

void*fs_node_next(fs_node_index*index,fs_node_entry*entry){
	list*l=list_next(&entry->hash);
	if(l){container_val(next,l,fs_node_entry,hash);return next->value;}
	if(!index->table.nbuckets)return NULL;
	for(size_t i=(node_hash(entry->key)&(index->table.nbuckets-1))+1;i<index->table.nbuckets;i++){
		l=index->table.buckets[i];
		if(l){container_val(next,l,fs_node_entry,hash);return next->value;}
	}
	return NULL;
}

int fs_node_insert(fs_node_index*index,fs_node_entry*entry,uint64_t key,void*value){
	if(!index->table.buckets){
		index->table.buckets=mm_slab_alloc_flags(16*sizeof(list*),0);
		if(!index->table.buckets)return ENOMEM;
		memzero(index->table.buckets,16*sizeof(list*));
		index->table.nbuckets=16;
	}
	entry->key=key;entry->value=value;entry->indexed=true;
	hashmap_add(&index->table,&entry->hash,node_hash(key));
	if(hashmap_should_grow(&index->table)){
		size_t count=index->table.nbuckets;
		list**buckets=count<=SIZE_MAX/2/sizeof(list*)?
			mm_slab_alloc_flags(2*count*sizeof(list*),0):NULL;
		if(buckets){
			memzero(buckets,2*count*sizeof(list*));
			list**old=index->table.buckets;
			index->table=(hashmap){.buckets=buckets,.nbuckets=2*count};
			for(size_t i=0;i<count;i++)for(list*l=old[i],*next;l;l=next){
				next=list_next(l);
				container_val(current,l,fs_node_entry,hash);
				l->prev=l->next=NULL;
				hashmap_add(&index->table,l,node_hash(current->key));
			}
			free(old);
		}
	}
	return 0;
}

void fs_node_erase(fs_node_index*index,fs_node_entry*entry){
	if(!entry->indexed)return;
	hashmap_del(&index->table,&entry->hash,node_hash(entry->key));
	entry->indexed=false;
}

void fs_node_index_destroy(fs_node_index*index){
	hashmap_free(&index->table);
}
