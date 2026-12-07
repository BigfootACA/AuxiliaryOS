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
}fat_recover_ref;

static bool recover_bit(const uint8_t*bits,uint32_t bit){
	return bits[bit/8U]&(uint8_t)(1U<<(bit%8U));
}

static void recover_set(uint8_t*bits,uint32_t bit){
	bits[bit/8U]|=(uint8_t)(1U<<(bit%8U));
}

static int recover_chain(fat_super*sb,uint32_t start,uint8_t*used){
	uint32_t cluster=start,value,steps=0;
	while(fat_cluster_valid(sb,cluster)&&!recover_bit(used,cluster)){
		recover_set(used,cluster);
		if(++steps>sb->max_cluster)RET(EIO);
		if(fat_entry_get(sb,cluster,&value)!=0)RET(EIO);
		if(fat_value_eoc(sb,value))break;
		if(fat_value_bad(sb,value)||fat_value_reserved(sb,value)||
			!fat_cluster_valid(sb,value))RET(EIO);
		cluster=value;
	}
	return 0;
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
	(*count)++;
	return 0;
}

static void recover_parent(fat_node*parent,fat_super*sb,uint32_t cluster){
	memzero(parent,sizeof(*parent));
	parent->sb=sb,parent->directory=true,parent->start=cluster;
	parent->root=sb->kind!=FAT_KIND_32&&!cluster;
}

static int recover_scan(
	fat_node*dir,fat_recover_ref**refs,size_t*count,size_t*capacity,
	uint8_t*used,uint8_t*visited
){
	fat_dirent de;
	fat_node parent,sub;
	uint32_t i;
	int r;
	if(dir->start&&!(dir->root&&dir->sb->kind!=FAT_KIND_32)&&
		(recover_bit(visited,dir->start)))
		return 0;
	if(dir->start&&!(dir->root&&dir->sb->kind!=FAT_KIND_32))
		recover_set(visited,dir->start);
	for(i=0;;i++){
		r=fat_dir_nth(dir,i,&de);
		if(r==ENOENT)return 0;
		if(r)return r;
		if(!strcmp(de.name,".")||!strcmp(de.name,".."))continue;
		if(!de.start)continue;
		if(!(de.attr&FAT_ATTR_DIRECTORY)&&!de.size){
			/* A size-zero entry with a chain is an unpublished write. */
			recover_parent(&parent,dir->sb,de.parent_cluster);
			uint8_t raw[32];
			if((r=fat_dir_slot_read(dir->sb,&parent,de.index,raw))!=0)return r;
			fat_put_le16(raw+20,0),fat_put_le16(raw+26,0);
			fat_put_le32(raw+28,0);
			if((r=fat_dir_slot_write(dir->sb,&parent,de.index,raw))!=0)return r;
			continue;
		}
		if((r=recover_chain(dir->sb,de.start,used))!=0)return r;
		if((r=recover_add(refs,count,capacity,&de))!=0)return r;
		if(de.attr&FAT_ATTR_DIRECTORY){
			recover_parent(&sub,dir->sb,de.parent_cluster);
			fat_dirent child=de;
			fat_node*node=fat_node_get_locked(dir->sb,&child);
			if(!node)RET(ENOMEM);
			r=recover_scan(node,refs,count,capacity,used,visited);
			fat_node_unref_locked(node);
			if(r)return r;
		}
	}
}

static int recover_clear_marker(
	fat_super*sb,fat_recover_ref*ref
){
	fat_node parent;
	uint8_t raw[32];
	int r;
	recover_parent(&parent,sb,ref->parent);
	if((r=fat_dir_slot_read(sb,&parent,ref->index,raw))!=0)return r;
	raw[11]&=(uint8_t)~FAT_ATTR_TRANSACTION;
	return fat_dir_slot_write(sb,&parent,ref->index,raw);
}

static int recover_delete(
	fat_super*sb,const fat_recover_ref*ref
){
	fat_node parent;
	fat_dirent de={0};
	recover_parent(&parent,sb,ref->parent);
	de.index=ref->index,de.lfn_count=ref->lfn_count;
	de.parent_cluster=ref->parent;
	return fat_dir_delete(&parent,&de);
}

static int recover_dotdot(
	fat_super*sb,const fat_recover_ref*ref
){
	uint8_t raw[32];
	uint32_t parent;
	uint64_t off;
	int r;
	if(!(ref->attr&FAT_ATTR_DIRECTORY)||!ref->start)return 0;
	parent=ref->parent==sb->root_cluster?0:ref->parent;
	off=fat_cluster_offset(sb,ref->start)+32;
	if((r=fat_raw_read(sb,off,raw,sizeof(raw)))!=0)return r;
	fat_put_le16(raw+20,(uint16_t)(parent>>16));
	fat_put_le16(raw+26,(uint16_t)parent);
	return fat_raw_write(sb,off,raw,sizeof(raw));
}

static int recover_free_orphans(fat_super*sb,const uint8_t*used){
	uint32_t cluster,value;
	uint64_t table_start,table_size,end,entry;
	uint8_t*buffer=NULL;
	size_t buffer_size,want,at;
	int r=0;
	if(sb->kind!=FAT_KIND_32){
		for(cluster=2;cluster<=sb->max_cluster;cluster++){
			if(recover_bit(used,cluster))continue;
			if((r=fat_entry_get(sb,cluster,&value))!=0)return r;
			if(value&&(r=fat_entry_set(sb,cluster,0))!=0)return r;
		}
		return 0;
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
			value=fat_get_le32(buffer+at)&0x0fffffffU;
			if(!recover_bit(used,cluster)&&value){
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
	size_t count=0,capacity=0,i,j;
	int r=0;
	if(unlikely(!sb))RET(EINVAL);
	if(sb->read_only)return 0;
	used=(uint8_t*)calloc((sb->max_cluster+8U)/8U,1);
	visited=(uint8_t*)calloc((sb->max_cluster+8U)/8U,1);
	if(!used||!visited){r=ENOMEM;goto out;}
	recover_parent(&root,sb,sb->root_cluster);
	if(sb->kind==FAT_KIND_32&&sb->root_cluster&&
		(r=recover_chain(sb,sb->root_cluster,used))!=0)goto out;
	if((r=recover_scan(&root,&refs,&count,&capacity,used,visited))!=0)goto out;
	for(i=0;i<count;i++){
		if(refs[i].deleted||!(refs[i].attr&FAT_ATTR_TRANSACTION))continue;
		for(j=0;j<count;j++)
			if(i!=j&&!refs[j].deleted&&refs[j].parent==refs[i].parent&&
				!(refs[j].attr&FAT_ATTR_TRANSACTION)&&
				!memcmp(refs[j].short_name,refs[i].short_name,11)){
				refs[i].deleted=true;
				if((r=recover_delete(sb,&refs[i]))!=0)goto out;
				break;
			}
	}
	for(i=0;i<count;i++){
		if(refs[i].deleted)continue;
		for(j=i+1;j<count;j++){
			if(refs[j].deleted||refs[j].start!=refs[i].start)continue;
			if((refs[i].attr&FAT_ATTR_TRANSACTION)||
				!(refs[j].attr&FAT_ATTR_TRANSACTION)){
				refs[j].deleted=true;
				if((r=recover_delete(sb,&refs[j]))!=0)goto out;
			}else{
				refs[i].deleted=true;
				if((r=recover_delete(sb,&refs[i]))!=0)goto out;
				break;
			}
		}
	}
	for(i=0;i<count;i++)if(
		!refs[i].deleted&&(refs[i].attr&FAT_ATTR_TRANSACTION)
	)if((r=recover_clear_marker(sb,&refs[i]))!=0)goto out;
	for(i=0;i<count;i++)if(!refs[i].deleted)
		if((r=recover_dotdot(sb,&refs[i]))!=0)goto out;
	if((r=recover_free_orphans(sb,used))!=0)goto out;
	{
		uint32_t free_count;
		if((r=fat_recount_free(sb,&free_count))!=0)goto out;
		sb->free_clusters=free_count;
		sb->free_count_valid=true;
		sb->free_count_recounted=true;
		if(sb->kind==FAT_KIND_32&&(r=fat_fsinfo_sync(sb))!=0)goto out;
	}
out:
	free(refs);
	free(used);
	free(visited);
	return r;
}
