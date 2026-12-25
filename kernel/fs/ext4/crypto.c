/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"ext4.h"

#define EXT_XATTR_INDEX_ENCRYPTION 9U
#define EXT_XATTR_CONTEXT_NAME 'c'
#define EXT_XATTR_ENTRY_SIZE 16U
#define EXT_XATTR_HEADER_SIZE 32U
#define EXT_INODE_EXTRA_ISIZE 128U
#define EXT_SB_UUID 104U

typedef struct ext_nonce{
	avl_node tree;
	uint32_t ino;
	uint8_t key[FSCRYPT_KEY_IDENTIFIER_SIZE],nonce[FSCRYPT_FILE_NONCE_SIZE];
}ext_nonce;

static fscrypt_policy_geometry geometry(ext_super*sb,const fscrypt_policy_info*policy){
	uint8_t block_bits=__builtin_ctz(sb->block_size);
	uint8_t unit_bits=policy->log2_data_unit_size;
	return (fscrypt_policy_geometry){
		.block_bits=block_bits,.page_bits=__builtin_ctzl(PAGE_SIZE),
		.file_dun_bits=32+(unit_bits&&unit_bits<block_bits?block_bits-unit_bits:0),
		.stable_inodes=!!(sb->compat&EXT_COMPAT_STABLE_INODES),
		.inodes_32bit=true,.subblock_data_units=true,
	};
}

static int context_xattr(const uint8_t*base,size_t size,size_t off,
	const uint8_t**context){
	size_t values=size;
	while(off<=values&&values-off>=4){
		const uint8_t*entry=base+off;
		if(!ext_get_le32(entry))return 0;
		if(values-off<EXT_XATTR_ENTRY_SIZE)return EUCLEAN;
		size_t next=off+((EXT_XATTR_ENTRY_SIZE+entry[0]+3U)&~3U);
		if(next>values||values-next<4)return EUCLEAN;
		uint16_t value=ext_get_le16(entry+2);
		uint32_t inum=ext_get_le32(entry+4),len=ext_get_le32(entry+8);
		if(!inum&&len){
			if(value<next+4||value>size||len>size-value)return EUCLEAN;
			values=MIN(values,value);
		}
		if(entry[1]==EXT_XATTR_INDEX_ENCRYPTION&&entry[0]==1&&
			entry[EXT_XATTR_ENTRY_SIZE]==EXT_XATTR_CONTEXT_NAME){
			if(*context||inum||len!=FSCRYPT_CONTEXT_V2_SIZE)return EUCLEAN;
			*context=base+value;
		}
		off=next;
	}
	return EUCLEAN;
}

static int ibody_offset(ext_super*sb,const uint8_t*raw,size_t*offset){
	if(sb->inode_size<=EXT_INODE_EXTRA_ISIZE)return ENOSPC;
	size_t extra=ext_get_le16(raw+EXT_INODE_EXTRA_ISIZE);
	if(!extra)return ENOSPC;
	if(extra<4||(extra&3)||extra>sb->inode_size-EXT_INODE_EXTRA_ISIZE)return EUCLEAN;
	*offset=EXT_INODE_EXTRA_ISIZE+extra;
	return 0;
}

static ext_nonce*lookup_nonce(ext_super*sb,const fscrypt_context_info*context,
	avl_node***out_link,avl_node**out_parent){
	avl_node**link=&sb->crypt_nonces.node,*parent=NULL;
	while(*link){
		ext_nonce*entry=container_of(*link,ext_nonce,tree);
		int cmp=memcmp(context->policy.key_reference,entry->key,sizeof(entry->key));
		if(!cmp)cmp=memcmp(context->nonce,entry->nonce,sizeof(entry->nonce));
		if(!cmp)return entry;
		parent=*link;
		link=cmp<0?&parent->left:&parent->right;
	}
	if(out_link)*out_link=link;
	if(out_parent)*out_parent=parent;
	return NULL;
}

static int remember_nonce(ext_node*node,const fscrypt_context_info*context){
	avl_node**link,*parent;
	ext_nonce*entry=lookup_nonce(node->sb,context,&link,&parent);
	if(entry)return entry->ino==node->ino?0:EUCLEAN;
	if(!(entry=zalloc(sizeof(*entry))))return ENOMEM;
	entry->ino=node->ino;
	memcpy(entry->key,context->policy.key_reference,sizeof(entry->key));
	memcpy(entry->nonce,context->nonce,sizeof(entry->nonce));
	avl_insert(&node->sb->crypt_nonces,&entry->tree,parent,link);
	return 0;
}

static void forget_nonce(ext_node*node,const fscrypt_context_info*context){
	ext_nonce*entry=lookup_nonce(node->sb,context,NULL,NULL);
	if(entry&&entry->ino==node->ino){
		avl_erase(&node->sb->crypt_nonces,&entry->tree);
		free(entry);
	}
}

void ext_crypt_forget_nonce(ext_node*node){
	if(node->flags&EXT_ENCRYPT_FL)forget_nonce(node,&node->crypt);
}

void ext_crypt_clear_nonces(ext_super*sb){
	while(sb->crypt_nonces.node){
		ext_nonce*entry=container_of(sb->crypt_nonces.node,ext_nonce,tree);
		avl_erase(&sb->crypt_nonces,&entry->tree);
		free(entry);
	}
}

int ext_crypt_read_context(ext_node*node,const uint8_t*raw){
	ext_super*sb=node->sb;
	const uint8_t*context=NULL;
	uint8_t*block=NULL;
	size_t offset;
	int r;
	if(!(sb->incompat&EXT_INCOMPAT_ENCRYPT))
		return node->flags&EXT_ENCRYPT_FL?EUCLEAN:0;
	r=ibody_offset(sb,raw,&offset);
	if(r!=ENOSPC&&r)return r;
	if(!r&&sb->inode_size-offset>=4&&ext_get_le32(raw+offset)==EXT_XATTR_MAGIC){
		r=context_xattr(raw+offset+4,sb->inode_size-offset-4,0,&context);
		if(r)return r;
	}
	if(node->file_acl){
		if(!ext_data_block(sb,node->file_acl))return EUCLEAN;
		if(!(block=malloc(sb->block_size)))return ENOMEM;
		r=ext_block_read(sb,node->file_acl,block);
		if(r)goto out;
		r=ext_xattr_csum_verify(sb,node->file_acl,block);
		if(r)goto out;
		if(ext_get_le32(block)!=EXT_XATTR_MAGIC||!ext_get_le32(block+4)||
			ext_get_le32(block+8)!=1){
			r=EUCLEAN;
			goto out;
		}
		r=context_xattr(block,sb->block_size,EXT_XATTR_HEADER_SIZE,&context);
		if(r)goto out;
	}
	if(!!context!=!!(node->flags&EXT_ENCRYPT_FL))r=EUCLEAN;
	else if(!context)r=0;
	else{
		r=fscrypt_context_decode(context,FSCRYPT_CONTEXT_V2_SIZE,&node->crypt);
		if(!r){
			fscrypt_policy_geometry geo=geometry(sb,&node->crypt.policy);
			r=fscrypt_software_policy_supported(&node->crypt.policy,&geo);
		}
		if(!r)r=remember_nonce(node,&node->crypt);
	}
out:
	free(block);
	return r;
}

static void write_entry(uint8_t*entry,size_t value){
	entry[0]=1;
	entry[1]=EXT_XATTR_INDEX_ENCRYPTION;
	ext_put_le16(entry+2,value);
	ext_put_le32(entry+8,FSCRYPT_CONTEXT_V2_SIZE);
	entry[EXT_XATTR_ENTRY_SIZE]=EXT_XATTR_CONTEXT_NAME;
}

static int write_context(ext_node*node,const fscrypt_context_info*context){
	ext_super*sb=node->sb;
	uint8_t wire[FSCRYPT_CONTEXT_V2_SIZE],*raw,*block=NULL;
	uint64_t off,acl=0;
	size_t ibody,size;
	int r;
	if((r=fscrypt_context_encode(context,wire,sizeof(wire))))return r;
	if((r=ext_inode_location(sb,node->ino,&off,NULL,NULL)))return r;
	if(!(raw=malloc(sb->inode_size)))return ENOMEM;
	if((r=ext_meta_read(sb,off,raw,sb->inode_size)))goto out;
	r=ibody_offset(sb,raw,&ibody);
	if(r&&r!=ENOSPC)goto out;
	if(!r&&sb->inode_size-ibody>=4+20+4+sizeof(wire)&&!ext_get_le32(raw+ibody)){
		uint8_t*base=raw+ibody+4;
		size=sb->inode_size-ibody-4;
		size=MIN(size,(size_t)UINT16_MAX+1);
		ext_put_le32(raw+ibody,EXT_XATTR_MAGIC);
		memset(base,0,size);
		write_entry(base,size-sizeof(wire));
		memcpy(base+size-sizeof(wire),wire,sizeof(wire));
	}else{
		/* Keep any existing inline attributes. A separate block is safe
		 * when there is no pre-existing block to update or unshare. */
		if(node->file_acl){r=ENOSPC;goto out;}
		if(!(block=zalloc(sb->block_size))){r=ENOMEM;goto out;}
		size=sb->block_size-sizeof(wire);
		ext_put_le32(block,EXT_XATTR_MAGIC);
		ext_put_le32(block+4,1);
		ext_put_le32(block+8,1);
		write_entry(block+EXT_XATTR_HEADER_SIZE,size);
		memcpy(block+size,wire,sizeof(wire));
		uint32_t hash=EXT_XATTR_CONTEXT_NAME;
		for(size_t i=0;i<sizeof(wire);i+=4)
			hash=((hash<<16)|(hash>>16))^ext_get_le32(wire+i);
		ext_put_le32(block+EXT_XATTR_HEADER_SIZE+12,hash);
		ext_put_le32(block+12,hash);
		if((r=ext_block_alloc(sb,&acl)))goto out;
		ext_xattr_csum_set(sb,acl,block);
		if((r=ext_block_write(sb,acl,block)))goto rollback;
		uint64_t blocks=node->sectors+sb->block_size/512U;
		if(blocks>UINT32_MAX){r=EFBIG;goto rollback;}
		ext_put_le32(raw+28,blocks);
		ext_put_le32(raw+104,acl);
		if(sb->has_64bit)ext_put_le16(raw+118,acl>>32);
	}
	ext_put_le32(raw+32,node->flags|EXT_ENCRYPT_FL);
	ext_inode_csum_set(node,raw);
	r=ext_meta_write(sb,off,raw,sb->inode_size);
	if(r){
		if(!ext_txn_can_undo(sb,r))sb->read_only=true;
		goto out;
	}
	if(acl)node->file_acl=acl,node->sectors+=sb->block_size/512U;
	node->crypt=*context;
	node->flags|=EXT_ENCRYPT_FL;
	goto out;
rollback:
	if(ext_block_free(sb,acl)&&!ext_txn_can_undo(sb,r))sb->read_only=true;
out:
	free(block);
	free(raw);
	return r;
}

int ext_crypt_set_policy(ext_node*node,const fscrypt_policy_info*policy,const uint8_t*parent_nonce){
	ext_super*sb=node->sb;
	fscrypt_policy_geometry geo=geometry(sb,policy);
	fscrypt_context_info context;
	int r;
	if(sb->read_only)return EROFS;
	if(!(sb->incompat&EXT_INCOMPAT_ENCRYPT))return ENOTSUP;
	if(node->ino==EXT_ROOT_INO)return EPERM;
	if(node->flags&EXT_ENCRYPT_FL)return EEXIST;
	if((r=fscrypt_software_policy_supported(policy,&geo)))return r;
	r=fscrypt_prepare_new_inode(&sb->keys,policy,parent_nonce,&context);
	if(r)return r;
	if((r=remember_nonce(node,&context)))return r;
	if((r=write_context(node,&context)))forget_nonce(node,&context);
	return r;
}

int ext_crypt_inherit(ext_node*dir,ext_node*node){
	if(!(dir->flags&EXT_ENCRYPT_FL))return 0;
	return ext_crypt_set_policy(node,&dir->crypt.policy,dir->crypt.nonce);
}

int ext_crypt_check_dir_key(ext_node*dir,const char*name,file_flag flags){
	if(!dir||!(dir->flags&EXT_ENCRYPT_FL)||!(flags&FILE_ACCESS))return 0;
	if(name&&(!strcmp(name,".")||!strcmp(name,"..")))return 0;
	return fscrypt_keyring_contains(&dir->sb->keys,dir->crypt.policy.key_reference)?
		0:ENOKEY;
}

int ext_crypt_prepare(ext_node*node,bool contents,fscrypt_inode_info**info){
	*info=NULL;
	if(!(node->flags&EXT_ENCRYPT_FL))return 0;
	fscrypt_policy_geometry geo=geometry(node->sb,&node->crypt.policy);
	return fscrypt_inode_setup(&node->sb->keys,&node->crypt,node->ino,
		node->sb->raw_super+EXT_SB_UUID,&geo,contents,info);
}

int ext_crypt_check_child(ext_node*dir,ext_node*node){
	if(!(dir->flags&EXT_ENCRYPT_FL))return 0;
	if(!(node->flags&EXT_ENCRYPT_FL)||
		!fscrypt_policies_equal(&dir->crypt.policy,&node->crypt.policy))return EXDEV;
	return 0;
}

size_t ext_crypt_unit_size(const ext_node*node){
	uint8_t bits=node->crypt.policy.log2_data_unit_size;
	return bits?(size_t)1<<bits:node->sb->block_size;
}

int ext_crypt_block(ext_node*node,fscrypt_inode_info*key,uint32_t logical,void*data,bool encrypt){
	size_t unit=ext_crypt_unit_size(node);
	uint64_t index=(uint64_t)logical*(node->sb->block_size/unit);
	for(size_t off=0;off<node->sb->block_size;off+=unit){
		int r=fscrypt_crypt_data_unit(key,index++,(uint8_t*)data+off,unit,encrypt);
		if(r)return r;
	}
	return 0;
}
