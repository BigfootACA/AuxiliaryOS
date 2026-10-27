/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "ntfs"
#include"ntfs.h"
#include<kernel/core/log.h>

typedef struct ntfs_index_walk{
	optical_super*super;
	ntfs_volume*volume;
	uint64_t directory_record;
	uint32_t index_size;
	ntfs_directory*directory;
	ntfs_run*runs;
	size_t run_count;
	uint64_t*visited;
	size_t visited_count;
	size_t visited_capacity;
	uint64_t allocation_bytes;
	uint64_t index_bytes;
	size_t node_count;
}ntfs_index_walk;

static uint16_t ntfs_i30_name[]={'$','I','3','0'};

static uint64_t ntfs_dirent_hash(uint64_t record,const char*name){
	uint64_t hash=1469598103934665603ULL^(record*1099511628211ULL);
	while(*name){
		hash^=(uint8_t)*name++;
		hash*=1099511628211ULL;
	}
	return hash;
}

static int ntfs_dirent_rehash(ntfs_directory*directory,size_t capacity){
	uint32_t*slots=calloc(capacity,sizeof(*slots));
	if(!slots)return ENOMEM;
	for(size_t i=0;i<directory->count;i++){
		size_t at=ntfs_dirent_hash(directory->entries[i].record,directory->entries[i].name)&(capacity-1U);
		while(slots[at])at=(at+1U)&(capacity-1U);
		slots[at]=i+1U;
	}
	free(directory->hash);
	directory->hash=slots;
	directory->hash_capacity=capacity;
	return 0;
}

int ntfs_add_dirent(ntfs_directory*directory,uint64_t record,const char*name){
	size_t at;
	if(!directory||!name||!*name)return EINVAL;
	if(directory->count>=NTFS_DIRECTORY_ENTRIES_MAX)return EFBIG;
	if(!directory->hash_capacity||(directory->count+1U)*2U>directory->hash_capacity){
		size_t capacity=directory->hash_capacity?directory->hash_capacity*2U:64U;
		int r;
		if(capacity<directory->hash_capacity||capacity>SIZE_MAX/sizeof(*directory->hash))return EFBIG;
		if((r=ntfs_dirent_rehash(directory,capacity)))return r;
	}
	at=ntfs_dirent_hash(record,name)&(directory->hash_capacity-1U);
	while(directory->hash[at]){
		size_t index=directory->hash[at]-1U;
		if(directory->entries[index].record==record&&!strcmp(directory->entries[index].name,name))return 0;
		at=(at+1U)&(directory->hash_capacity-1U);
	}
	if(directory->count==directory->capacity){
		size_t capacity=directory->capacity?directory->capacity*2U:32U;
		if(capacity>NTFS_DIRECTORY_ENTRIES_MAX)capacity=NTFS_DIRECTORY_ENTRIES_MAX;
		if(capacity<=directory->capacity||capacity>SIZE_MAX/sizeof(*directory->entries))return EFBIG;
		ntfs_dirent*entries=realloc(directory->entries,capacity*sizeof(*entries));
		if(!entries)return ENOMEM;
		directory->entries=entries;
		directory->capacity=capacity;
	}
	strlcpy(directory->entries[directory->count].name,name,sizeof(directory->entries[0].name));
	directory->entries[directory->count].record=record;
	directory->hash[at]=++directory->count;
	return 0;
}

void ntfs_directory_release(optical_node*node){
	ntfs_directory*directory=node?node->private:NULL;
	if(!directory)return;
	free(directory->entries);
	free(directory->hash);
	free(directory);
	node->private=NULL;
}

static int ntfs_index_read_block(ntfs_index_walk*walk,uint64_t vbn,uint8_t**output){
	uint64_t unit=walk->index_size<walk->volume->cluster_size?512U:walk->volume->cluster_size;
	uint64_t offset;
	uint8_t*block;
	size_t done=0;
	int r;
	*output=NULL;
	if(vbn>UINT64_MAX/unit)return EOVERFLOW;
	offset=vbn*unit;
	if(offset>walk->allocation_bytes||walk->index_size>walk->allocation_bytes-offset)return EIO;
	if(walk->index_bytes>NTFS_INDEX_BYTES_MAX||
		walk->index_size>NTFS_INDEX_BYTES_MAX-walk->index_bytes)return EFBIG;
	walk->index_bytes+=walk->index_size;
	if(!(block=malloc(walk->index_size)))return ENOMEM;
	if((r=ntfs_runs_read(walk->super,walk->runs,walk->run_count,offset,block,walk->index_size,&done)))goto fail;
	if(done!=walk->index_size){
		r=EIO;
		goto fail;
	}
	if(memcmp(block,"INDX",4)){
		r=EIO;
		goto fail;
	}
	if((r=ntfs_fixup(block,walk->index_size,walk->volume->bytes_per_sector)))goto fail;
	if(ntfs_le64(block+16)!=vbn){
		r=EIO;
		goto fail;
	}
	*output=block;
	return 0;
fail:
	free(block);
	return r;
}

static int ntfs_index_walker(ntfs_index_walk*walk,const uint8_t*base,size_t bytes,size_t header_offset,unsigned depth);

static int ntfs_index_child(ntfs_index_walk*walk,uint64_t vbn,unsigned depth){
	uint8_t*block=NULL;
	int r;
	if(walk->node_count++>=NTFS_INDEX_NODES_MAX)return EFBIG;
	for(size_t i=0;i<walk->visited_count;i++)if(walk->visited[i]==vbn)return EIO;
	if(walk->visited_count==walk->visited_capacity){
		size_t capacity=walk->visited_capacity?walk->visited_capacity*2U:64U;
		uint64_t*visited=realloc(walk->visited,capacity*sizeof(*visited));
		if(!visited)return ENOMEM;
		walk->visited=visited;
		walk->visited_capacity=capacity;
	}
	walk->visited[walk->visited_count++]=vbn;
	if((r=ntfs_index_read_block(walk,vbn,&block)))return r;
	r=ntfs_index_walker(walk,block,walk->index_size,24U,depth+1U);
	free(block);
	return r;
}

static int ntfs_index_entry(ntfs_index_walk*walk,const uint8_t*base,size_t bytes,size_t offset,unsigned depth){
	const uint8_t*entry=base+offset;
	uint16_t size=ntfs_le16(entry+8),key_size=ntfs_le16(entry+10),flags=ntfs_le16(entry+12);
	if(size<16U||size>bytes-offset||key_size>size-16U)return EIO;
	if(flags&2U){
		if(flags&1U&&size>=24U){
			uint64_t child=ntfs_le64(entry+size-8U);
			if(child!=UINT64_MAX)return ntfs_index_child(walk,child,depth);
		}
		return 0;
	}
	if(key_size>=0x42U){
		const uint8_t*key=entry+16;
		uint8_t name_length=key[0x40],namespace=key[0x41];
		uint64_t home=ntfs_ref_record(key);
		uint64_t record=ntfs_ref_record(entry);
		if(name_length&&namespace!=2U&&home==walk->directory_record){
			uint16_t name[NTFS_NAME_MAX];
			size_t units=name_length,used=0;
			char text[FILE_NAME_MAX];
			if(units>NTFS_NAME_MAX||0x42U+units*2U>key_size)return EIO;
			for(size_t i=0;i<units;i++)name[i]=ntfs_le16(key+0x42U+i*2U);
			int r=optical_utf16_to_utf8(name,units,text,sizeof(text),&used);
			if(r)return r;
			if(memchr(text,'/',used))return EIO;
			if((r=ntfs_add_dirent(walk->directory,record,text)))return r;
		}
	}
	if(flags&1U&&size>=24U){
		uint64_t child=ntfs_le64(entry+size-8U);
		if(child!=UINT64_MAX)return ntfs_index_child(walk,child,depth);
	}
	return 0;
}

static int ntfs_index_walker(ntfs_index_walk*walk,const uint8_t*base,size_t bytes,size_t header_offset,unsigned depth){
	const uint8_t*header=base+header_offset;
	uint32_t entry_offset,used,total;
	size_t offset;
	if(depth>8U||header_offset+16U>bytes)return EIO;
	entry_offset=ntfs_le32(header);
	used=ntfs_le32(header+4);
	total=ntfs_le32(header+8);
	if(entry_offset<16U||used<entry_offset||used>total||used>bytes-header_offset)return EIO;
	offset=header_offset+entry_offset;
	while(offset+16U<=header_offset+used){
		uint16_t size=ntfs_le16(base+offset+8);
		int r;
		if(size<16U||size>header_offset+used-offset)return EIO;
		if((r=ntfs_index_entry(walk,base,header_offset+used,offset,depth)))return r;
		offset+=size;
	}
	return 0;
}

int ntfs_load_directory(optical_super*super,uint64_t record,optical_node*node){
	ntfs_volume*volume=ntfs_volume_of(super);
	ntfs_attr*root_attrs=NULL,*allocation=NULL;
	size_t root_count=0,allocation_count=0;
	uint8_t*raw=NULL;
	ntfs_directory*directory;
	ntfs_index_walk walk;
	int r;
	if((r=ntfs_record_read(volume,super,record,&raw)))return r;
	if((r=ntfs_attr_segments(volume,super,record,raw,NTFS_ATTR_ROOT,ntfs_i30_name,ARRAYLEN(ntfs_i30_name),&root_attrs,&root_count)))goto out;
	if(!root_count||!root_attrs[0].resident||root_attrs[0].resident_size<0x20U){
		r=EIO;
		goto out;
	}
	if((r=ntfs_attr_segments(volume,super,record,raw,NTFS_ATTR_ALLOC,ntfs_i30_name,ARRAYLEN(ntfs_i30_name),&allocation,&allocation_count)))goto out;
	if(!(directory=zalloc(sizeof(*directory)))){
		r=ENOMEM;
		goto out;
	}
	memzero(&walk,sizeof(walk));
	walk.super=super;
	walk.volume=volume;
	walk.directory_record=record;
	walk.directory=directory;
	walk.index_size=ntfs_le32(root_attrs[0].resident+8);
	if(!walk.index_size)walk.index_size=volume->index_size;
	if(walk.index_size<512U||walk.index_size>1024U*1024U||(walk.index_size&(walk.index_size-1U))){
		r=EIO;
		goto directory_fail;
	}
	for(size_t i=0;i<allocation_count;i++)walk.run_count+=allocation[i].run_count;
	if(walk.run_count&&!(walk.runs=calloc(walk.run_count,sizeof(*walk.runs)))){
		r=ENOMEM;
		goto directory_fail;
	}
	{
		size_t at=0;
		uint64_t end=0;
		for(size_t i=0;i<allocation_count;i++)for(size_t run=0;run<allocation[i].run_count;run++)
			walk.runs[at++]=allocation[i].runs[run];
		for(size_t i=0;i<allocation_count;i++){
			if(!allocation[i].vcn)walk.allocation_bytes=MIN(allocation[i].size,super->bytes);
			end=MAX(end,allocation[i].last_vcn+1U);
		}
		walk.allocation_bytes=MIN(walk.allocation_bytes,end*volume->cluster_size);
	}
	r=ntfs_index_walker(&walk,root_attrs[0].resident,root_attrs[0].resident_size,0x10U,0U);
	free(walk.runs);
	free(walk.visited);
	if(r)goto directory_fail;
	node->private=directory;
	node->release=ntfs_directory_release;
	free(raw);
	ntfs_attrs_free(root_attrs,root_count);
	ntfs_attrs_free(allocation,allocation_count);
	return 0;
directory_fail:
	free(directory->entries);
	free(directory->hash);
	free(directory);
out:
	free(raw);
	ntfs_attrs_free(root_attrs,root_count);
	ntfs_attrs_free(allocation,allocation_count);
	return r;
}

int ntfs_next(optical_node*directory,uint64_t*cursor,optical_entry*entry){
	ntfs_directory*entries=directory?directory->private:NULL;
	if(!entries||!cursor||!entry)return EINVAL;
	if(*cursor>=entries->count)return ENOENT;
	strlcpy(entry->name,entries->entries[*cursor].name,sizeof(entry->name));
	entry->location=entries->entries[*cursor].record;
	(*cursor)++;
	return 0;
}
