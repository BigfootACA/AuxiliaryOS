/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "exfat"
#include"exfat.h"
#include<kernel/core/log.h>

static uint16_t exfat_checksum16(const void*data,size_t length){
	const uint8_t*bytes=data;
	uint16_t sum=0;
	for(size_t i=0;i<length;i++,bytes++){
		if(i==2||i==3)continue;
		sum=(uint16_t)((sum<<15)|(sum>>1));
		sum=(uint16_t)(sum+*bytes);
	}
	return sum;
}

static uint16_t exfat_hash(const uint16_t*name,size_t units,exfat_volume*volume){
	uint16_t sum=0;
	for(size_t i=0;i<units;i++){
		uint16_t value=volume->upcase[name[i]];
		if(!value)value=name[i];
		sum=(uint16_t)((sum<<15)|(sum>>1));
		sum=(uint16_t)(sum+(value&0xff));
		sum=(uint16_t)((sum<<15)|(sum>>1));
		sum=(uint16_t)(sum+(value>>8));
	}
	return sum;
}

static int exfat_fat_next(optical_super*super,uint32_t cluster,uint32_t*next){
	exfat_volume*volume=exfat_volume_of(super);
	uint64_t offset=(uint64_t)volume->fat_offset*volume->sector_size+(uint64_t)cluster*4U;
	uint32_t value;
	int r;
	if((r=optical_read(super,offset,&value,sizeof(value))))return r;
	value=optical_le32(&value);
	if(value==EXFAT_BAD_CLUSTER)return EIO;
	if(value>=EXFAT_END_CLUSTER)value=0;
	else if(value<2||value>=volume->cluster_count+2U)return EIO;
	*next=value;
	return 0;
}

static int exfat_add_run(optical_node*node,uint32_t start,uint32_t clusters,uint64_t length){
	exfat_volume*volume=exfat_volume_of(node->super);
	uint64_t offset=(uint64_t)volume->cluster_offset*volume->sector_size+
		(uint64_t)(start-2U)*volume->cluster_size;
	if(!length)length=(uint64_t)clusters*volume->cluster_size;
	return optical_node_extent(node,offset,length,false);
}

static int exfat_map_chain(optical_node*node,uint32_t start,uint8_t flags,uint64_t bytes){
	exfat_volume*volume=exfat_volume_of(node->super);
	uint32_t count;
	uint32_t cluster=start,run_start=start,run=0,walked=0;
	uint32_t anchor=start,span=0,power=1;
	uint64_t mapped=0;
	int r;
	if(bytes>(uint64_t)volume->cluster_count*volume->cluster_size)return EIO;
	count=bytes?(uint32_t)((bytes-1U)/volume->cluster_size+1U):0;
	if(!bytes)node->size=0;
	if(!start||start<2||start>=volume->cluster_count+2U)return bytes?EIO:0;
	if(flags&~(EXFAT_ALLOC_POSSIBLE|EXFAT_ALLOC_NO_FAT))return EIO;
	if(flags&EXFAT_ALLOC_NO_FAT){
		if(!count)return 0;
		if(start-2U>volume->cluster_count-count)return EIO;
		if((r=exfat_add_run(node,start,count,bytes)))return r;
		node->allocated=(uint64_t)count*volume->cluster_size;
		return 0;
	}
	for(;;){
		uint32_t next;
		if(cluster<2||cluster>=volume->cluster_count+2U)return EIO;
		if(walked>=volume->cluster_count)return EIO;
		if(!count&&(uint64_t)(walked+1U)*volume->cluster_size>EXFAT_DIRECTORY_MAX)return EFBIG;
		if(!run){
			run_start=cluster;
			run=1;
		}else if(cluster==run_start+run)run++;
		else{
			uint64_t length=(uint64_t)run*volume->cluster_size;
			if((r=exfat_add_run(node,run_start,run,length)))return r;
			mapped+=length;
			run_start=cluster;
			run=1;
		}
		walked++;
		if(count&&walked>=count)break;
		if((r=exfat_fat_next(node->super,cluster,&next)))return r;
		if(!next){
			if(count)return EIO;
			break;
		}
		if(next==anchor)return EIO;
		if(++span==power){
			anchor=next;
			span=0;
			if(power<=UINT32_MAX/2U)power*=2U;
		}
		cluster=next;
	}
	if(count&&walked!=count)return EIO;
	if(count){
		uint64_t length=(uint64_t)run*volume->cluster_size;
		if(bytes-mapped<length)length=bytes-mapped;
		if((r=exfat_add_run(node,run_start,run,length)))return r;
	}else if((r=exfat_add_run(node,run_start,run,0)))return r;
	node->allocated=(uint64_t)walked*volume->cluster_size;
	return 0;
}

static int64_t exfat_time(uint16_t date,uint16_t time,uint8_t centiseconds,uint8_t zone,uint64_t*nsec){
	int timezone=0;
	if(zone&0x80){
		unsigned offset=zone&0x7f;
		timezone=offset<=0x3f?(int)offset*15:-(int)(0x80U-offset)*15;
	}
	int64_t seconds=optical_time(1980U+(date>>9),(date>>5)&15U,date&31U,
		time>>11,(time>>5)&63U,(time&31U)<<1,timezone);
	if(!seconds)return 0;
	*nsec=(uint64_t)(centiseconds%100U)*10000000U;
	return seconds+centiseconds/100U;
}

int exfat_entry_set(optical_node*directory,uint64_t location,exfat_entry*entry){
	exfat_volume*volume;
	const uint8_t*data;
	uint16_t name[EXFAT_NAME_MAX];
	uint16_t name_hash;
	uint8_t count,name_units,name_entries;
	size_t bytes;
	if(!entry)return EINVAL;
	memzero(entry,sizeof(*entry));
	if(!directory)return EINVAL;
	volume=exfat_volume_of(directory->super);
	data=directory->inline_data;
	if(!data||location>directory->inline_size||EXFAT_ENTRY_SIZE>directory->inline_size-location)return EIO;
	if(data[location]!=0x85)return EINVAL;
	count=data[location+1];
	if(count<2||count>18U)return EIO;
	bytes=((size_t)count+1U)*EXFAT_ENTRY_SIZE;
	if(bytes>directory->inline_size-location)return EIO;
	if(exfat_checksum16(data+location,bytes)!=optical_le16(data+location+2))return EIO;
	if(data[location+EXFAT_ENTRY_SIZE]!=0xc0)return EIO;
	name_units=data[location+EXFAT_ENTRY_SIZE+3];
	name_hash=optical_le16(data+location+EXFAT_ENTRY_SIZE+4);
	if(!name_units||name_units>EXFAT_NAME_MAX)return EIO;
	name_entries=(uint8_t)((name_units+EXFAT_NAME_UNITS-1U)/EXFAT_NAME_UNITS);
	if(name_entries+1U!=count)return EIO;
	for(uint8_t i=0;i<name_entries;i++){
		size_t base=location+((size_t)i+2U)*EXFAT_ENTRY_SIZE;
		if(data[base]!=0xc1)return EIO;
		for(uint8_t unit=0;unit<EXFAT_NAME_UNITS;unit++){
			size_t index=(size_t)i*EXFAT_NAME_UNITS+unit;
			if(index<name_units)name[index]=optical_le16(data+base+2U+unit*2U);
		}
	}
	if(volume->upcase&&exfat_hash(name,name_units,volume)!=name_hash)return EIO;
	entry->attributes=optical_le16(data+location+4);
	entry->type=(entry->attributes&EXFAT_ATTR_SUBDIR)?FILE_FOLDER:FILE_NORMAL;
	entry->flags=data[location+EXFAT_ENTRY_SIZE+1];
	entry->valid_size=optical_le64(data+location+EXFAT_ENTRY_SIZE+8);
	entry->start_cluster=optical_le32(data+location+EXFAT_ENTRY_SIZE+20);
	entry->size=optical_le64(data+location+EXFAT_ENTRY_SIZE+24);
	if(entry->valid_size>entry->size)return EIO;
	entry->times.access=exfat_time(optical_le16(data+location+18),optical_le16(data+location+16),0,data[location+24],&entry->times.access_nsec);
	entry->times.modify=exfat_time(optical_le16(data+location+14),optical_le16(data+location+12),data[location+21],data[location+23],&entry->times.modify_nsec);
	entry->birth=exfat_time(optical_le16(data+location+10),optical_le16(data+location+8),data[location+20],data[location+22],&entry->times.change_nsec);
	entry->times.change=entry->times.modify;
	entry->times.change_nsec=entry->times.modify_nsec;
	if(optical_utf16_to_utf8(name,name_units,entry->name,sizeof(entry->name),&bytes))return EILSEQ;
	if(memchr(entry->name,'/',bytes))return EIO;
	if(!strcmp(entry->name,".")||!strcmp(entry->name,".."))return EINVAL;
	return 0;
}

static int exfat_read_directory(optical_node*node){
	uint8_t*data;
	size_t size,done=0;
	int r;
	if(node->size>EXFAT_DIRECTORY_MAX)return EFBIG;
	size=(size_t)node->size;
	if(!(data=malloc(size?size:1U)))return ENOMEM;
	if((r=optical_node_read(node,0,data,size,&done))||done!=size){
		free(data);
		return r?:EIO;
	}
	node->inline_data=data;
	node->inline_size=size;
	return 0;
}

uint64_t exfat_ino_for_entry(optical_node*directory,uint64_t location){
	/*
	 * ExFAT directories are limited to 64 MiB, so the entry index and
	 * the directory start cluster form a collision-free 64-bit key.
	 */
	return ((uint64_t)directory->location<<32)|(location/EXFAT_ENTRY_SIZE);
}

int exfat_load_entry(optical_node*directory,uint64_t location,optical_node**output){
	exfat_entry entry;
	optical_node*node;
	int r;
	if(!directory||!output||!directory->inline_data)return EINVAL;
	*output=NULL;
	if((r=exfat_entry_set(directory,location,&entry)))return r;
	if(!(node=optical_node_new(directory->super,entry.start_cluster)))return ENOMEM;
	node->ino=exfat_ino_for_entry(directory,location);
	node->type=entry.type;
	node->mode=entry.type==FILE_FOLDER?S_IFDIR|0555:S_IFREG|0444;
	if(entry.attributes&EXFAT_ATTR_READONLY)node->mode&=~0222;
	node->times=entry.times;
	node->birth=entry.birth;
	if(entry.size){
		uint64_t valid=entry.type==FILE_FOLDER?entry.size:entry.valid_size;
		if((r=exfat_map_chain(node,entry.start_cluster,entry.flags,entry.size)))goto fail;
		if(valid<entry.size){
			uint64_t mapped=0;
			for(size_t i=0;i<node->extent_count;i++){
				optical_extent*extent=&node->extents[i];
				if(mapped==valid){
					node->extent_count=i;
					break;
				}
				extent->length=MIN(extent->length,valid-mapped);
				mapped+=extent->length;
			}
			node->size=valid;
			if((r=optical_node_extent(node,0,entry.size-valid,true)))goto fail;
		}
	}
	if(entry.type==FILE_FOLDER&&(r=exfat_read_directory(node)))goto fail;
	*output=node;
	return 0;
fail:
	optical_node_put(node);
	return r;
}

int exfat_next(optical_node*directory,uint64_t*cursor,optical_entry*entry){
	if(!directory||!cursor||!entry||!directory->inline_data)return EINVAL;
	while(*cursor<directory->inline_size){
		uint64_t location=*cursor;
		uint8_t type=directory->inline_data[location];
		if(!type)return ENOENT;
		*cursor+=EXFAT_ENTRY_SIZE;
		if(type==0x85){
			exfat_entry parsed;
			int r=exfat_entry_set(directory,location,&parsed);
			if(r){
				if(r==ENOMEM)return r;
				if(location+1<directory->inline_size){
					uint64_t span=((uint64_t)directory->inline_data[location+1]+1U)*EXFAT_ENTRY_SIZE;
					*cursor=MIN(location+span,directory->inline_size);
				}
				continue;
			}
			strlcpy(entry->name,parsed.name,sizeof(entry->name));
			entry->location=location;
			entry->ino=exfat_ino_for_entry(directory,location);
			entry->type=file_type_to_dtype(parsed.type);
			return 0;
		}
	}
	return ENOENT;
}

static int exfat_load_stream(optical_super*super,uint32_t cluster,uint8_t flags,uint64_t size,uint8_t**data){
	optical_node*node;
	size_t done=0;
	int r;
	if(size>EXFAT_DIRECTORY_MAX)return EFBIG;
	if(!(node=optical_node_new(super,cluster)))return ENOMEM;
	node->size=0;
	if((r=exfat_map_chain(node,cluster,flags,size)))goto out;
	if(node->size<size){
		r=EIO;
		goto out;
	}
	if(!(*data=malloc(size?size:1U))){
		r=ENOMEM;
		goto out;
	}
	if((r=optical_node_read(node,0,*data,size,&done))||done!=size){
		free(*data);
		*data=NULL;
		r=r?:EIO;
	}
out:
	optical_node_put(node);
	return r;
}

static int exfat_load_upcase(optical_super*super,uint32_t cluster,uint8_t flags,uint64_t size,uint32_t expected){
	exfat_volume*volume=exfat_volume_of(super);
	uint8_t*raw=NULL;
	uint32_t checksum=0;
	unsigned index=0;
	bool skip=false;
	int r;
	if(!size||size>128U*1024U||(size&1U))return EINVAL;
	if((r=exfat_load_stream(super,cluster,flags,size,&raw)))return r;
	for(size_t i=0;i<size;i++)checksum=(checksum<<31)|(checksum>>1),checksum+=raw[i];
	if(!(volume->upcase=calloc(65536,sizeof(uint16_t)))){
		free(raw);
		return ENOMEM;
	}
	for(size_t offset=0;offset<size&&index<=0xffffU;offset+=2){
		uint16_t value=optical_le16(raw+offset);
		if(skip){
			if(value>0x10000U-index){
				r=EINVAL;
				goto out;
			}
			index+=value;
			skip=false;
		}else if(value==index)index++;
		else if(value==0xffff)skip=true;
		else{
			volume->upcase[index]=value;
			index++;
		}
	}
	if(index<0xffffU||checksum!=expected)r=EINVAL;
out:
	free(raw);
	if(r){
		free(volume->upcase);
		volume->upcase=NULL;
	}
	return r;
}

static int exfat_load_bitmap(optical_super*super,uint32_t cluster,uint8_t flags,uint64_t size){
	exfat_volume*volume=exfat_volume_of(super);
	uint8_t*bitmap=NULL;
	uint64_t needed=(volume->cluster_count+7U)/8U;
	uint32_t used=0;
	int r;
	if(size<needed)return EINVAL;
	if((r=exfat_load_stream(super,cluster,flags,size,&bitmap)))return r;
	for(uint32_t index=0;index<volume->cluster_count;index++)
		if(bitmap[index/8U]&(1U<<(index&7U)))used++;
	free(bitmap);
	volume->used_clusters=used;
	super->free_blocks=volume->cluster_count-used;
	return 0;
}

int exfat_load_root(optical_super*super){
	exfat_volume*volume=exfat_volume_of(super);
	optical_node*root;
	const uint8_t*data;
	bool have_upcase=false,have_bitmap=false;
	uint32_t bitmap_cluster=0,upcase_cluster=0,upcase_checksum=0;
	uint64_t bitmap_size=0,upcase_size=0;
	uint8_t bitmap_flags=0,upcase_flags=0;
	int r;
	if(!(root=optical_node_new(super,volume->root_cluster)))return ENOMEM;
	root->type=FILE_FOLDER;
	root->mode=S_IFDIR|0555;
	root->ino=EXFAT_ROOT_INO;
	if((r=exfat_map_chain(root,volume->root_cluster,0,0)))goto fail;
	if((r=exfat_read_directory(root)))goto fail;
	data=root->inline_data;
	for(uint64_t offset=0;offset<root->inline_size;offset+=EXFAT_ENTRY_SIZE){
		uint8_t type=data[offset];
		if(!type)break;
		if(offset+EXFAT_ENTRY_SIZE>root->inline_size)break;
		if(type==0x81){
			if((data[offset+1]&1U)!=(volume->volume_flags&1U))continue;
			bitmap_flags=0;
			bitmap_cluster=optical_le32(data+offset+20);
			bitmap_size=optical_le64(data+offset+24);
			have_bitmap=true;
		}else if(type==0x82){
			upcase_flags=0;
			upcase_checksum=optical_le32(data+offset+4);
			upcase_cluster=optical_le32(data+offset+20);
			upcase_size=optical_le64(data+offset+24);
			have_upcase=true;
		}else if(type==0x83){
			uint8_t count=data[offset+1];
			if(count>11U)count=11U;
			if(count){
				size_t units;
				if(optical_utf16_to_utf8((const uint16_t*)(data+offset+2),count,super->label,sizeof(super->label),&units))memset(super->label,0,sizeof(super->label));
			}
		}
	}
	if(!have_upcase||!upcase_size||!upcase_cluster||!have_bitmap||!bitmap_size){
		r=EINVAL;
		goto fail;
	}
	if((r=exfat_load_upcase(super,upcase_cluster,upcase_flags,upcase_size,upcase_checksum)))goto fail;
	if((r=exfat_load_bitmap(super,bitmap_cluster,bitmap_flags,bitmap_size)))goto fail;
	super->root=root;
	return 0;
fail:
	optical_node_put(root);
	return r;
}

bool exfat_name_equal(optical_super*super,const char*left,const char*right){
	exfat_volume*volume=exfat_volume_of(super);
	uint16_t a[EXFAT_NAME_MAX+1],b[EXFAT_NAME_MAX+1];
	size_t al=0,bl=0;
	if(!volume||!volume->upcase)return false;
	if(optical_utf8_to_utf16(left,a,ARRAYLEN(a),&al)||optical_utf8_to_utf16(right,b,ARRAYLEN(b),&bl))return false;
	if(al!=bl)return false;
	for(size_t i=0;i<al;i++){
		uint16_t av=volume->upcase[a[i]]?:a[i],bv=volume->upcase[b[i]]?:b[i];
		if(av!=bv)return false;
	}
	return true;
}
