/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Minimal ext4 user and group quota accounting.
 */

#include"ext4.h"

#define EXT_QUOTA_HEADER_SIZE 8U
#define EXT_QUOTA_INFO_OFF    8U
#define EXT_QUOTA_TREE_OFF    1024U
#define EXT_QUOTA_DB_HEADER   16U
#define EXT_QUOTA_ENTRY_SIZE  72U

enum ext_quota_type{
	EXT_QUOTA_USER=0,
	EXT_QUOTA_GROUP=1,
};

static int quota_node_io(ext_node*node,uint64_t off,void*data,size_t len,bool write){
	ext_super*sb=node->sb;
	uint8_t*raw;
	uint64_t physical;
	size_t done=0,inside,chunk;
	bool unwritten;
	int r=0;
	if(unlikely(!node||!data||!len||off>node->size||len>node->size-off))RET(EIO);
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	while(done<len){
		if(unlikely(off/sb->block_size>UINT32_MAX)){r=EFBIG;break;}
		r=ext_map_block(node,(uint32_t)(off/sb->block_size),false,&physical,
			&unwritten);
		if(r)break;
		if(unlikely(!physical||unwritten)){r=EIO;break;}
		inside=(size_t)(off%sb->block_size);
		chunk=MIN(len-done,(size_t)sb->block_size-inside);
		if(write)r=ext_meta_write(sb,physical*sb->block_size+inside,
			(uint8_t*)data+done,chunk);
		else r=ext_meta_read(sb,physical*sb->block_size+inside,
			(uint8_t*)data+done,chunk);
		if(r)break;
		done+=chunk,off+=chunk;
	}
	free(raw);
	return r;
}

static uint32_t quota_index(uint32_t id,unsigned depth){
	return (id>>((EXT_QUOTA_TREE_DEPTH-depth-1U)*8U))&0xffU;
}

static bool quota_entry_unused(const uint8_t*entry){
	for(size_t i=0;i<EXT_QUOTA_ENTRY_SIZE;i++)
		if(entry[i])return false;
	return true;
}

static int quota_entry(ext_node*node,uint32_t id,uint64_t*offset){
	uint8_t raw[EXT_QUOTA_BLOCK_SIZE];
	uint32_t block=EXT_QUOTA_TREE_ROOT,ref;
	uint16_t entries,slots=(EXT_QUOTA_BLOCK_SIZE-EXT_QUOTA_DB_HEADER)/
		EXT_QUOTA_ENTRY_SIZE;
	int r;
	for(unsigned depth=0;depth<EXT_QUOTA_TREE_DEPTH;depth++){
		if(unlikely((uint64_t)block*EXT_QUOTA_BLOCK_SIZE+4U>node->size))RET(EIO);
		if(unlikely((r=quota_node_io(node,(uint64_t)block*
			EXT_QUOTA_BLOCK_SIZE+quota_index(id,depth)*4U,
			&ref,sizeof(ref),false))!=0))RET(r);
		ref=ext_get_le32(&ref);
		if(!ref)RET(ENOENT);
		block=ref;
	}
	if(unlikely((uint64_t)block*EXT_QUOTA_BLOCK_SIZE+EXT_QUOTA_BLOCK_SIZE>
		node->size))RET(EIO);
	if(unlikely((r=quota_node_io(node,(uint64_t)block*EXT_QUOTA_BLOCK_SIZE,
		raw,sizeof(raw),false))!=0))RET(r);
	entries=ext_get_le16(raw+8);
	if(unlikely(entries>slots))RET(EIO);
	for(uint16_t i=0;i<slots;i++){
		const uint8_t*entry=raw+EXT_QUOTA_DB_HEADER+
			i*EXT_QUOTA_ENTRY_SIZE;
		if(quota_entry_unused(entry))continue;
		if(ext_get_le32(entry)==id){
			uint64_t at=(uint64_t)block*EXT_QUOTA_BLOCK_SIZE+
				EXT_QUOTA_DB_HEADER+i*EXT_QUOTA_ENTRY_SIZE;
			*offset=at;
			return 0;
		}
	}
	RET(EIO);
}

static int quota_update(ext_node*node,uint32_t id,int64_t inodes,int64_t bytes){
	uint8_t raw[EXT_QUOTA_ENTRY_SIZE];
	uint64_t offset,value;
	int r;
	if(unlikely((r=quota_entry(node,id,&offset))!=0))return r;
	if(unlikely((r=quota_node_io(node,offset,raw,sizeof(raw),false))!=0))
		return r;
	value=ext_get_le64(raw+24);
	if(inodes<0){
		uint64_t amount=(uint64_t)(-(inodes+1))+1U;
		if(value<amount)return EIO;
		value-=amount;
	}else if((uint64_t)inodes>UINT64_MAX-value)return EOVERFLOW;
	else value+=(uint64_t)inodes;
	ext_put_le64(raw+24,value);
	value=ext_get_le64(raw+48);
	if(bytes<0){
		uint64_t amount=(uint64_t)(-(bytes+1))+1U;
		if(value<amount)return EIO;
		value-=amount;
	}else if((uint64_t)bytes>UINT64_MAX-value)return EOVERFLOW;
	else value+=(uint64_t)bytes;
	ext_put_le64(raw+48,value);
	return quota_node_io(node,offset,raw,sizeof(raw),true);
}

static int quota_check_entry(ext_node*node,uint32_t id){
	uint64_t offset;
	int r;
	if(!node)return 0;
	if((r=quota_entry(node,id,&offset))==ENOENT)RET(EOPNOTSUPP);
	return r;
}

static int quota_open_one(ext_super*sb,uint32_t inum,uint32_t magic,
ext_node**out){
	ext_node*node;
	uint8_t raw[EXT_QUOTA_HEADER_SIZE];
	int r;
	if(!inum)return 0;
	if(unlikely((r=ext_node_get(sb,inum,0,NULL,&node))!=0))RET(r);
	if(unlikely(!S_ISREG(node->mode))){
		r=EINVAL;
		goto fail;
	}
	if(unlikely((r=quota_node_io(node,0,raw,sizeof(raw),false))!=0))goto fail;
	if(unlikely(ext_get_le32(raw)!=magic||
		ext_get_le32(raw+4)!=EXT_QUOTA_VERSION)){
		log_error("quota inode %u has an invalid v2 header",inum);
		r=EINVAL;
		goto fail;
	}
	*out=node;
	return 0;
fail:
	ext_node_unref_locked(node);
	return r;
}

int ext_quota_open(ext_super*sb){
	uint32_t usr,grp;
	int r;
	if(unlikely(!sb))RET(EINVAL);
	if(!(sb->ro_compat&EXT_RO_QUOTA))return 0;
	usr=ext_get_le32(sb->raw_super+576);
	grp=ext_get_le32(sb->raw_super+580);
	if(unlikely((r=quota_open_one(sb,usr,EXT_QUOTA_MAGIC_USR,
		&sb->quota_usr))!=0))return r;
	if(unlikely((r=quota_open_one(sb,grp,EXT_QUOTA_MAGIC_GRP,
		&sb->quota_grp))!=0))goto fail;
	sb->has_quota=true;
	return 0;
fail:
	ext_quota_release(sb);
	return r;
}

void ext_quota_release(ext_super*sb){
	if(!sb)return;
	if(sb->quota_usr)ext_node_unref_locked(sb->quota_usr);
	if(sb->quota_grp)ext_node_unref_locked(sb->quota_grp);
	sb->quota_usr=NULL;
	sb->quota_grp=NULL;
	sb->has_quota=false;
}

int ext_quota_check_ids(ext_super*sb,uid_t uid,gid_t gid,uint32_t projid){
	int r;
	if(unlikely(!sb))RET(EINVAL);
	if(!sb->has_quota)return 0;
	if(unlikely((sb->ro_compat&EXT_RO_PROJECT)||projid))RET(EOPNOTSUPP);
	if(sb->quota_usr&&unlikely((r=quota_check_entry(sb->quota_usr,uid))!=0))
		RET(r);
	if(sb->quota_grp&&unlikely((r=quota_check_entry(sb->quota_grp,gid))!=0))
		RET(r);
	return 0;
}

int ext_quota_account(ext_node*node,int64_t inodes,int64_t bytes){
	ext_super*sb=node?node->sb:NULL;
	int r;
	if(unlikely(!sb||!node))RET(EINVAL);
	if(!sb->has_quota||node==sb->quota_usr||node==sb->quota_grp)return 0;
	if(unlikely((r=ext_quota_check_ids(sb,node->uid,node->gid,node->projid))!=0))
		RET(r);
	if(sb->quota_usr&&unlikely((r=quota_update(sb->quota_usr,node->uid,
		inodes,bytes))!=0))return r;
	if(sb->quota_grp&&unlikely((r=quota_update(sb->quota_grp,node->gid,
		inodes,bytes))!=0)){
		if(sb->quota_usr&&quota_update(sb->quota_usr,node->uid,
			-inodes,-bytes)!=0)
			log_error("ext4: cannot roll back user quota update");
		return r;
	}
	return 0;
}

static int quota_transfer_one(ext_node*quota,uint32_t old_id,uint32_t new_id,
int64_t inodes,int64_t bytes){
	int r;
	if(!quota||old_id==new_id)return 0;
	if(unlikely((r=quota_update(quota,old_id,-inodes,-bytes))!=0))return r;
	if(unlikely((r=quota_update(quota,new_id,inodes,bytes))!=0)){
		if(quota_update(quota,old_id,inodes,bytes)!=0)
			log_error("ext4: cannot roll back quota transfer for id %u",old_id);
		return r;
	}
	return 0;
}

int ext_quota_transfer(ext_node*node,uid_t old_uid,gid_t old_gid){
	ext_super*sb=node?node->sb:NULL;
	int64_t bytes;
	bool user_changed;
	int r;
	if(unlikely(!sb||!node))RET(EINVAL);
	if(!sb->has_quota||!node->quota_counted)return 0;
	if(old_uid==node->uid&&old_gid==node->gid)return 0;
	if(unlikely(node->quota_sectors>INT64_MAX/512))RET(EOVERFLOW);
	bytes=(int64_t)(node->quota_sectors*512U);
	if(unlikely((r=ext_quota_check_ids(sb,old_uid,old_gid,node->projid))!=0))
		RET(r);
	if(unlikely((r=ext_quota_check_ids(sb,node->uid,node->gid,node->projid))!=0))
		RET(r);
	user_changed=sb->quota_usr&&old_uid!=node->uid;
	if(user_changed&&unlikely((r=quota_transfer_one(sb->quota_usr,old_uid,
		node->uid,1,bytes))!=0))RET(r);
	if(sb->quota_grp&&old_gid!=node->gid){
		if(unlikely((r=quota_transfer_one(sb->quota_grp,old_gid,
			node->gid,1,bytes))!=0)){
			if(user_changed&&quota_transfer_one(sb->quota_usr,node->uid,
				old_uid,1,bytes)!=0)
				log_error("ext4: cannot roll back user quota transfer");
			RET(r);
		}
	}
	return 0;
}
