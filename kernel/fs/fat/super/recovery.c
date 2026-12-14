// SPDX-License-Identifier: LGPL-3.0-or-later

#include"../fat.h"

#define FAT_ATTR_TRANSACTION 0x40U

typedef struct fat_recover_ref{
	uint32_t start;
	uint32_t parent;
	uint32_t index;
	uint8_t short_name[11];
	uint8_t lfn_count;
	uint8_t attr;
	bool deleted;
	char name[FILE_NAME_MAX];
}fat_recover_ref;

static uint32_t recover_eoc(fat_super*sb){
	switch(sb->kind){
		case FAT_KIND_12:return 0x0fffU;
		case FAT_KIND_16:return 0xffffU;
		default:return 0x0fffffffU;
	}
}

static bool recover_bit(const uint8_t*bits,uint32_t bit){
	return bits[bit/8U]&(uint8_t)(1U<<(bit%8U));
}

static uint64_t recover_entry_offset(fat_super*sb,uint32_t cluster){
	if(sb->kind==FAT_KIND_12)return cluster+cluster/2U;
	if(sb->kind==FAT_KIND_16)return (uint64_t)cluster*2U;
	return (uint64_t)cluster*4U;
}

static void recover_set(uint8_t*bits,uint32_t bit){
	bits[bit/8U]|=(uint8_t)(1U<<(bit%8U));
}

static int recover_add(
	fat_recover_ref**refs,size_t*count,size_t*capacity,
	const fat_dirent*de
){
	fat_recover_ref*next;
	if(*count==*capacity){
		size_t want=*capacity?*capacity*2U:64U;
		if(!(next=realloc(*refs,want*sizeof(*next))))RET(ENOMEM);
		*refs=next,*capacity=want;
	}
	(*refs)[*count]=(fat_recover_ref){
		.start=de->start,.parent=de->parent_cluster,.index=de->index,
		.lfn_count=de->lfn_count,.attr=de->attr,
	};
	memcpy((*refs)[*count].short_name,de->short_name,11);
	strlcpy((*refs)[*count].name,de->name,sizeof((*refs)[*count].name));
	(*count)++;
	return 0;
}

static void recover_parent(fat_node*parent,fat_super*sb,uint32_t cluster){
	memzero(parent,sizeof(*parent));
	parent->sb=sb,parent->directory=true,parent->start=cluster;
	parent->root=sb->kind!=FAT_KIND_32&&!cluster;
}

static void recover_dir(fat_node*dir,fat_super*sb,uint32_t cluster){
	memzero(dir,sizeof(*dir));
	dir->sb=sb,dir->directory=true,dir->start=cluster;
}

static int recover_chain(fat_super*sb,uint32_t start,uint8_t*used){
	uint32_t cluster=start,value,steps=0;
	int r;
	if(!fat_cluster_valid(sb,start))RET(EIO);
	for(;;){
		if(recover_bit(used,cluster))RET(EIO);
		recover_set(used,cluster);
		if(++steps>sb->max_cluster)RET(ELOOP);
		if((r=fat_entry_get(sb,cluster,&value))!=0)return r;
		if(fat_value_eoc(sb,value))return 0;
		if(fat_value_bad(sb,value)||fat_value_reserved(sb,value)||
			!fat_cluster_valid(sb,value)||value==cluster)RET(EIO);
		cluster=value;
	}
}

static int recover_file_chain(fat_super*sb,const fat_dirent*de,uint8_t*used){
	size_t bytes=(size_t)sb->bytes_per_sector*sb->sectors_per_cluster;
	uint32_t need,cluster=de->start;
	int r;
	if(!bytes)RET(EIO);
	need=(uint32_t)(((uint64_t)de->size+bytes-1U)/bytes);
	if(!need)return 0;
	if(!fat_cluster_valid(sb,de->start)||need>sb->data_clusters)RET(EIO);
	for(uint32_t i=0;i<need;i++){
		uint32_t next;
		if(recover_bit(used,cluster))RET(EIO);
		recover_set(used,cluster);
		if((r=fat_entry_get(sb,cluster,&next))!=0)return r;
		if(i+1==need){
			if(fat_value_eoc(sb,next))return 0;
			if(fat_value_bad(sb,next)||fat_value_reserved(sb,next))RET(EIO);
			if(next&&!fat_cluster_valid(sb,next))RET(EIO);
			return fat_entry_set(sb,cluster,recover_eoc(sb));
		}
		if(fat_value_eoc(sb,next)||fat_value_bad(sb,next)||
			fat_value_reserved(sb,next)||!fat_cluster_valid(sb,next)||
			next==cluster)RET(EIO);
		cluster=next;
	}
	return 0;
}

static int recover_dotdot(fat_super*sb,uint32_t cluster,uint32_t parent){
	uint8_t raw[32];
	uint64_t off=fat_cluster_offset(sb,cluster)+32;
	int r;
	if((r=fat_raw_read(sb,off,raw,sizeof(raw)))!=0)RET(r);
	if(!fat_dotdot_valid(raw))RET(EIO);
	if(
		fat_get_le16(raw+20)==(uint16_t)(parent>>16)&&
		fat_get_le16(raw+26)==(uint16_t)parent
	)return 0;
	fat_put_le16(raw+20,(uint16_t)(parent>>16));
	fat_put_le16(raw+26,(uint16_t)parent);
	return fat_raw_write(sb,off,raw,sizeof(raw));
}

static int recover_delete(fat_super*sb,const fat_recover_ref*ref){
	fat_node parent;
	fat_dirent de={0};
	recover_parent(&parent,sb,ref->parent);
	de.index=ref->index,de.lfn_count=ref->lfn_count;
	de.parent_cluster=ref->parent;
	return fat_dir_delete(&parent,&de);
}

static int recover_clear_marker(fat_super*sb,const fat_recover_ref*ref){
	fat_node parent;
	uint8_t raw[32];
	int r;
	recover_parent(&parent,sb,ref->parent);
	if((r=fat_dir_slot_read(sb,&parent,ref->index,raw))!=0)return r;
	if(!(raw[11]&FAT_ATTR_TRANSACTION))return 0;
	raw[11]&=(uint8_t)~FAT_ATTR_TRANSACTION;
	return fat_dir_slot_write(sb,&parent,ref->index,raw);
}

static bool recover_name_equal(const char*a,const char*b){
	uint8_t x,y;
	while(*a&&*b){
		x=(uint8_t)*a++,y=(uint8_t)*b++;
		if(x<0x80)x=(uint8_t)tolower(x);
		if(y<0x80)y=(uint8_t)tolower(y);
		if(x!=y)return false;
	}
	return !*a&&!*b;
}

static int recover_collect(
	fat_super*sb,fat_node*dir,fat_recover_ref**refs,
	size_t*count,size_t*capacity,uint8_t*visited
){
	fat_dirent de;
	uint32_t i;
	int r;
	if(!dir->root){
		if(!fat_cluster_valid(sb,dir->start))RET(EIO);
		if(recover_bit(visited,dir->start))return 0;
		recover_set(visited,dir->start);
	}
	for(i=0;;i++){
		r=fat_dir_nth(dir,i,&de);
		if(r==ENOENT)return 0;
		if(r)return r;
		if(!strcmp(de.name,".")||!strcmp(de.name,".."))continue;
		if(!(de.attr&FAT_ATTR_DIRECTORY)&&!de.size&&de.start){
			fat_node parent;
			uint8_t raw[32];
			recover_parent(&parent,sb,de.parent_cluster);
			if((r=fat_dir_slot_read(sb,&parent,de.index,raw)))return r;
			fat_put_le16(raw+20,0),fat_put_le16(raw+26,0);
			fat_put_le32(raw+28,0);
			if((r=fat_dir_slot_write(sb,&parent,de.index,raw)))return r;
			continue;
		}
		if(!de.start){
			if(de.attr&FAT_ATTR_DIRECTORY||de.size)RET(EIO);
			if(!(de.attr&FAT_ATTR_TRANSACTION))continue;
		}
		if((r=recover_add(refs,count,capacity,&de)))return r;
		if(de.attr&FAT_ATTR_DIRECTORY){
			fat_node child;
			if(!fat_cluster_valid(sb,de.start))RET(EIO);
			recover_dir(&child,sb,de.start);
			if((r=recover_collect(sb,&child,refs,count,capacity,visited)))return r;
		}
	}
}

static int recover_walk(
	fat_super*sb,fat_node*dir,bool is_root,uint8_t*used,uint8_t*visited
){
	fat_dirent de;
	uint32_t up=is_root?0:dir->start;
	uint32_t i;
	int r;
	if((r=fat_dir_clean_orphans(dir)))return r;
	for(i=0;;i++){
		r=fat_dir_nth(dir,i,&de);
		if(r==ENOENT)return 0;
		if(r)return r;
		if(!strcmp(de.name,".")||!strcmp(de.name,".."))continue;
		if(de.attr&FAT_ATTR_DIRECTORY){
			fat_node child;
			if(!fat_cluster_valid(sb,de.start))RET(EIO);
			if((r=recover_chain(sb,de.start,used)))return r;
			if((r=recover_dotdot(sb,de.start,up)))return r;
			if(recover_bit(visited,de.start))RET(ELOOP);
			recover_set(visited,de.start);
			recover_dir(&child,sb,de.start);
			if((r=recover_walk(sb,&child,false,used,visited)))return r;
		}else if(de.size){
			if(!de.start)RET(EIO);
			if((r=recover_file_chain(sb,&de,used)))return r;
		}else if(de.start){
			fat_node parent;
			uint8_t raw[32];
			recover_parent(&parent,sb,de.parent_cluster);
			if((r=fat_dir_slot_read(sb,&parent,de.index,raw)))return r;
			fat_put_le16(raw+20,0),fat_put_le16(raw+26,0);
			fat_put_le32(raw+28,0);
			if((r=fat_dir_slot_write(sb,&parent,de.index,raw)))return r;
		}
	}
}

static int recover_free_orphans(fat_super*sb,const uint8_t*used){
	uint32_t cluster,value;
	uint64_t table_start,table_size,end,entry;
	uint8_t*buffer=NULL;
	size_t buffer_size,want,at;
	int r=0;
	if(sb->kind!=FAT_KIND_32){
		uint8_t*cache=malloc(16384);
		uint64_t table_start=((uint64_t)sb->first_fat_sector+
			(uint64_t)sb->active_fat*sb->sectors_per_fat)*sb->bytes_per_sector;
		uint64_t table_size=(uint64_t)sb->sectors_per_fat*sb->bytes_per_sector;
		uint64_t cache_base=0;
		size_t cache_len=0;
		bool cache_valid=false;
		if(!cache)RET(ENOMEM);
		for(cluster=2;cluster<=sb->max_cluster;cluster++){
			if(recover_bit(used,cluster))continue;
			uint64_t rel=recover_entry_offset(sb,cluster);
			uint8_t raw[2];
			if(unlikely(rel+2U>table_size)){r=EIO;break;}
			if(!cache_valid||rel<cache_base||rel+2U>cache_base+cache_len){
				cache_base=(rel/16384U)*16384U;
				cache_len=MIN((uint64_t)16384U,table_size-cache_base);
				if((r=fat_raw_read(sb,table_start+cache_base,cache,cache_len)))break;
				cache_valid=true;
			}
			if(rel+2U<=cache_base+cache_len){
				memcpy(raw,cache+rel-cache_base,2);
				if(sb->kind==FAT_KIND_16)value=fat_get_le16(raw);
				else{
					uint32_t packed=fat_get_le16(raw);
					value=(cluster&1)?packed>>4:packed&0x0fff;
				}
			}else if((r=fat_entry_get(sb,cluster,&value))!=0)break;
			if(value&&!fat_value_bad(sb,value)&&(r=fat_entry_set(sb,cluster,0))!=0)
				break;
		}
		free(cache);
		if(r)return r;
		return fat_mirror_repair(sb);
	}
	table_start=((uint64_t)sb->first_fat_sector+
		(uint64_t)sb->active_fat*sb->sectors_per_fat)*sb->bytes_per_sector;
	table_size=(uint64_t)sb->sectors_per_fat*sb->bytes_per_sector;
	end=MIN((uint64_t)(sb->max_cluster+1U)*4U,table_size);
	buffer_size=MIN((uint64_t)16384U,table_size-8U);
	if(buffer_size<4U)RET(EIO);
	if(!(buffer=malloc(buffer_size)))RET(ENOMEM);
	for(entry=8;entry+4U<=end;entry+=(uint64_t)buffer_size){
		bool changed=false;
		want=MIN((uint64_t)buffer_size,end-entry)&~(size_t)3U;
		if(!want)break;
		if((r=fat_raw_read(sb,table_start+entry,buffer,want))!=0)break;
		for(at=0;at<want;at+=4U){
			cluster=(uint32_t)((entry+at)/4U);
			value=fat_get_le32(buffer+at);
			if(!recover_bit(used,cluster)&&value&&!fat_value_bad(sb,value)){
				fat_put_le32(buffer+at,0);
				changed=true;
			}
		}
		if(changed&&(r=fat_raw_write(sb,table_start+entry,buffer,want))!=0)
			break;
	}
	free(buffer);
	if(r)return r;
	sb->chains++;
	return fat_mirror_repair(sb);
}

int fat_recover_dirty(fat_super*sb){
	fat_recover_ref*refs=NULL;
	fat_node root;
	uint8_t*used=NULL,*visited=NULL;
	size_t count=0,capacity=0,i,j,bitmap;
	uint32_t free_count;
	int r=0;
	if(unlikely(!sb))RET(EINVAL);
	if(sb->read_only)return 0;
	bitmap=(sb->max_cluster+8U)/8U;
	used=(uint8_t*)calloc(bitmap,1);
	visited=(uint8_t*)calloc(bitmap,1);
	if(!used||!visited){r=ENOMEM;goto out;}
	recover_parent(&root,sb,sb->root_cluster);
	if((r=recover_collect(sb,&root,&refs,&count,&capacity,visited)))goto out;
	for(i=0;i<count;i++){
		if(refs[i].deleted||!(refs[i].attr&FAT_ATTR_TRANSACTION))continue;
		for(j=0;j<count;j++){
			if(i==j||refs[j].deleted||(refs[j].attr&FAT_ATTR_TRANSACTION))continue;
			if(refs[j].parent!=refs[i].parent||
				memcmp(refs[j].short_name,refs[i].short_name,11))continue;
			if((r=recover_delete(sb,&refs[i]))!=0)goto out;
			refs[i].deleted=true;
			break;
		}
	}
	for(i=0;i<count;i++){
		if(refs[i].deleted||!refs[i].start)continue;
		for(j=i+1;j<count;j++){
			if(refs[j].deleted||refs[j].start!=refs[i].start)continue;
			if((refs[i].attr&FAT_ATTR_TRANSACTION)||
				!(refs[j].attr&FAT_ATTR_TRANSACTION)){
				if((r=recover_delete(sb,&refs[j]))!=0)goto out;
				refs[j].deleted=true;
			}else{
				if((r=recover_delete(sb,&refs[i]))!=0)goto out;
				refs[i].deleted=true;
				break;
			}
		}
	}
	for(i=0;i<count;i++){
		if(refs[i].deleted||!(refs[i].attr&FAT_ATTR_TRANSACTION))continue;
		for(j=0;j<count;j++){
			if(i==j||refs[j].deleted||refs[j].parent!=refs[i].parent||
				(refs[j].attr&FAT_ATTR_TRANSACTION))continue;
			if(!recover_name_equal(refs[i].name,refs[j].name))continue;
			if((r=recover_delete(sb,&refs[j]))!=0)goto out;
			refs[j].deleted=true;
		}
	}
	for(i=0;i<count;i++)if(
		!refs[i].deleted&&(refs[i].attr&FAT_ATTR_TRANSACTION)
	)if((r=recover_clear_marker(sb,&refs[i]))!=0)goto out;
	memzero(used,bitmap);
	memzero(visited,bitmap);
	recover_parent(&root,sb,sb->root_cluster);
	if(sb->kind==FAT_KIND_32){
		if(!fat_cluster_valid(sb,sb->root_cluster)){r=EIO;goto out;}
		if((r=recover_chain(sb,sb->root_cluster,used)))goto out;
		recover_set(visited,sb->root_cluster);
	}
	if((r=recover_walk(sb,&root,true,used,visited)))goto out;
	if((r=recover_free_orphans(sb,used)))goto out;
	if((r=fat_recount_free(sb,&free_count)))goto out;
	sb->free_clusters=free_count;
	sb->free_count_valid=true;
	sb->free_count_recounted=true;
	if(sb->kind==FAT_KIND_32&&(r=fat_fsinfo_sync(sb)))goto out;
out:
	free(refs);
	free(used);
	free(visited);
	return r;
}
