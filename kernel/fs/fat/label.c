/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"fat.h"

typedef enum fat_label_offset{
	FAT_LABEL_EXT_SIGNATURE_16=38,
	FAT_LABEL_EXT_SIGNATURE_32=66,
	FAT_LABEL_BPB_16=43,
	FAT_LABEL_BPB_32=71,
	FAT_LABEL_BACKUP_BOOT=50,
}fat_label_offset;

static int find_label(fat_super*sb,uint32_t*index,uint32_t*vacant,uint8_t entry[32]){
	uint8_t raw[32];
	uint32_t slot;
	int r;
	*index=UINT32_MAX;
	*vacant=UINT32_MAX;
	for(slot=0;;slot++){
		r=fat_dir_slot_read(sb,sb->root,slot,raw);
		if(r==ENOENT)return 0;
		if(r)return r;
		if(!raw[0]||raw[0]==0xe5){
			if(*vacant==UINT32_MAX)*vacant=slot;
			if(!raw[0])return 0;
			continue;
		}
		if(raw[11]!=FAT_ATTR_LFN&&(raw[11]&FAT_ATTR_VOLUME)&&!(raw[11]&FAT_ATTR_DIRECTORY)){
			*index=slot;
			memcpy(entry,raw,32);
			return 0;
		}
	}
}

static int grow_label_slot(fat_super*sb,uint32_t*slot){
	uint32_t cluster=sb->root->start,next,count=1,per;
	int r;
	if(sb->kind!=FAT_KIND_32)RET(ENOSPC);
	for(;;){
		if(count>sb->data_clusters)RET(ELOOP);
		if((r=fat_entry_get(sb,cluster,&next)))return r;
		if(fat_value_eoc(sb,next))break;
		if(!fat_cluster_valid(sb,next)||fat_value_bad(sb,next)||fat_value_reserved(sb,next))RET(EIO);
		cluster=next;
		count++;
	}
	per=(uint32_t)sb->bytes_per_sector*sb->sectors_per_cluster/FAT_DIRENT_SIZE;
	if(count>UINT32_MAX/per)RET(EOVERFLOW);
	if((r=fat_chain_resize(sb->root,count+1)))return r;
	*slot=count*per;
	return 0;
}

int fat_get_label(filesystem*fs,char*label,size_t capacity){
	fat_super*sb=fs?fs->userdata:NULL;
	uint8_t entry[32],boot[512];
	uint32_t index,vacant;
	unsigned offset,signature;
	size_t length=11;
	int r;
	if(unlikely(!sb||!label||!capacity))RET(EINVAL);
	if(unlikely((r=mutex_lock(&sb->lock))!=0))return r;
	if((r=find_label(sb,&index,&vacant,entry)))goto out;
	if(index==UINT32_MAX){
		if((r=fat_raw_read(sb,0,boot,sizeof(boot))))goto out;
		offset=sb->kind==FAT_KIND_32?FAT_LABEL_BPB_32:FAT_LABEL_BPB_16;
		signature=sb->kind==FAT_KIND_32?FAT_LABEL_EXT_SIGNATURE_32:FAT_LABEL_EXT_SIGNATURE_16;
		if(boot[signature]==0x29)memcpy(entry,boot+offset,11);
		else memset(entry,' ',11);
		if(!memcmp(entry,"NO NAME    ",11))memset(entry,' ',11);
	}
	while(length&&entry[length-1]==' ')length--;
	if(length>=capacity){
		r=ENOSPC;
		goto out;
	}
	memcpy(label,entry,length);
	label[length]=0;
	r=0;
out:
	mutex_unlock(&sb->lock);
	return r;
}

int fat_set_label(filesystem*fs,const char*label){
	fat_super*sb=fs?fs->userdata:NULL;
	uint8_t raw[32],saved[32],boot[512],backup[512],old_boot[512],old_backup[512],encoded[11];
	uint32_t index,vacant;
	uint16_t backup_sector=0;
	unsigned offset,signature;
	size_t length,i;
	bool primary=false,secondary=false,have_label;
	int r;
	if(unlikely(!sb||!label))RET(EINVAL);
	if((length=strlen(label))>sizeof(encoded))RET(ENAMETOOLONG);
	memset(encoded,' ',sizeof(encoded));
	for(i=0;i<length;i++){
		uint8_t ch=(uint8_t)label[i];
		if(ch>=0x80)RET(ENOTSUP);
		if(ch<0x20||strchr("\"*+,./:;<=>?[\\]|",ch))RET(EINVAL);
		encoded[i]=ch;
	}
	if(length&&label[length-1]==' ')RET(EINVAL);
	if(unlikely((r=mutex_lock(&sb->lock))!=0))return r;
	if(sb->crashed){
		r=ECANCELED;
		goto out;
	}
	if(sb->failed){
		r=EIO;
		goto out;
	}
	if(sb->read_only){
		r=EROFS;
		goto out;
	}
	if((r=find_label(sb,&index,&vacant,saved)))goto out;
	have_label=index!=UINT32_MAX;
	if(!have_label&&length){
		index=vacant;
		if(index==UINT32_MAX&&(r=grow_label_slot(sb,&index)))goto out;
		if((r=fat_dir_slot_read(sb,sb->root,index,saved)))goto out;
	}
	if((r=fat_raw_read(sb,0,boot,sizeof(boot))))goto out;
	memcpy(old_boot,boot,sizeof(boot));
	offset=sb->kind==FAT_KIND_32?FAT_LABEL_BPB_32:FAT_LABEL_BPB_16;
	signature=sb->kind==FAT_KIND_32?FAT_LABEL_EXT_SIGNATURE_32:FAT_LABEL_EXT_SIGNATURE_16;
	if(boot[signature]==0x29){
		memcpy(boot+offset,length?encoded:(const uint8_t*)"NO NAME    ",11);
		primary=true;
	}
	if(sb->kind==FAT_KIND_32){
		backup_sector=fat_get_le16(boot+FAT_LABEL_BACKUP_BOOT);
		if(backup_sector&&backup_sector!=UINT16_MAX){
			if(backup_sector>=sb->reserved_sectors){
				r=EIO;
				goto out;
			}
			if((r=fat_raw_read(sb,(uint64_t)backup_sector*sb->bytes_per_sector,backup,sizeof(backup))))goto out;
			memcpy(old_backup,backup,sizeof(backup));
			if(backup[signature]==0x29){
				memcpy(backup+offset,length?encoded:(const uint8_t*)"NO NAME    ",11);
				secondary=true;
			}
		}
	}
	if(have_label||length){
		memzero(raw,sizeof(raw));
		if(length)memcpy(raw,encoded,11),raw[11]=FAT_ATTR_VOLUME;
		else raw[0]=0xe5;
		if((r=fat_dir_slot_write(sb,sb->root,index,raw)))goto rollback;
	}
	if(primary&&(r=fat_raw_write(sb,0,boot,sizeof(boot))))goto rollback;
	if(secondary&&(r=fat_raw_write(sb,(uint64_t)backup_sector*sb->bytes_per_sector,backup,sizeof(backup))))goto rollback;
	if((r=fat_flush_media(sb)))goto rollback;
	r=0;
	goto out;
rollback:
	sb->recovery_depth++;
	if(have_label||length)fat_dir_slot_write_recovery(sb,sb->root,index,saved);
	if(primary)fat_raw_write_recovery(sb,0,old_boot,sizeof(old_boot));
	if(secondary)fat_raw_write_recovery(sb,(uint64_t)backup_sector*sb->bytes_per_sector,old_backup,sizeof(old_backup));
	sb->recovery_depth--;
	sb->read_only=true,sb->failed=true;
out:
	mutex_unlock(&sb->lock);
	return r;
}
