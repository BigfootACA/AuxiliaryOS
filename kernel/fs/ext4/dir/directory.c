/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ext directory records and VFS integration.
 */

#include"../ext4.h"
#include<kernel/crypt/crypto.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>

static uint32_t dir_rec_decode(ext_super*sb,uint16_t raw){
	if(sb->block_size<65536)return raw;
	if(raw==0xffff||raw==0)return 65536;
	return (raw&0xfffcU)|((uint32_t)(raw&3U)<<16);
}

static uint16_t dir_rec_encode(ext_super*sb,uint32_t len){
	if(sb->block_size<65536)return (uint16_t)len;
	if(len==65536)return 0xffff;
	return (uint16_t)((len&0xfffcU)|((len>>16)&3U));
}

static int dir_block(ext_node*dir,uint32_t logical,uint8_t*raw,uint64_t*physical){
	bool unwritten;
	int r=ext_map_block(dir,logical,false,physical,&unwritten);
	if(r)return r;
	if(unlikely(!*physical||unwritten))RET(EIO);
	if((r=ext_block_read(dir->sb,*physical,raw))!=0)return r;
	return ext_dir_csum_verify(dir,raw);
}

static int dir_block_write(ext_node*dir,uint64_t physical,uint8_t*raw){
	ext_dir_csum_set(dir,raw);
	return ext_block_write(dir->sb,physical,raw);
}

static uint32_t dir_tail_size(ext_super*sb){
	return sb->ro_compat&EXT_RO_METADATA_CSUM?EXT_DIR_TAIL_SIZE:0;
}

static int dir_entry_parse(ext_node*dir,const uint8_t*raw,uint32_t logical,uint32_t offset,ext_dirloc*loc){
	ext_super*sb=dir->sb;
	uint32_t ino,rec,name_len;
	bool invalid;
	if(unlikely(offset>sb->block_size-8))RET(EIO);
	ino=ext_get_le32(raw+offset);
	rec=dir_rec_decode(sb,ext_get_le16(raw+offset+4));
	name_len=sb->has_filetype?raw[offset+6]:ext_get_le16(raw+offset+6);
	invalid=rec<8||(rec&3)||rec>sb->block_size-offset||name_len>255||ext_dir_min_rec(name_len)>rec||(ino&&ino>sb->inode_count);
	if(unlikely(invalid))RET(EIO);
	if(loc){
		memzero(loc,sizeof(*loc));
		loc->ino=ino,loc->logical=logical,loc->offset=offset;
		loc->rec_len=rec,loc->name_len=(uint8_t)name_len;
		loc->file_type=sb->has_filetype?raw[offset+7]:EXT_FT_UNKNOWN;
		if(name_len)memcpy(loc->name,raw+offset+8,name_len);
		loc->name[name_len]=0;
	}
	return 0;
}

static int dir_scan(ext_node*dir,const char*find,size_t nth,ext_dirloc*out){
	ext_super*sb=dir?dir->sb:NULL;
	uint8_t*raw;
	uint8_t disk_name[255];
	char display[FILE_NAME_MAX];
	fscrypt_nokey_name search;
	fscrypt_inode_info*key=NULL;
	size_t find_len=find?strlen(find):0;
	uint64_t blocks,physical;
	uint32_t logical,offset;
	size_t visible=0;
	ext_dirloc loc;
	int r=ENOENT;
	bool encrypted,nokey=false;
	if(unlikely(!sb||!ext_node_is_dir(dir)||!out))RET(ENOTDIR);
	if(find_len>255)return ENAMETOOLONG;
	/* Casefolded names need Unicode hashing that is not implemented here. */
	if(unlikely(dir->flags&EXT_CASEFOLD_FL)){
		if(!find||(strcmp(find,".")&&strcmp(find,"..")))
			RET(EOPNOTSUPP);
	}
	encrypted=(dir->flags&EXT_ENCRYPT_FL)&&(!find||(strcmp(find,".")&&strcmp(find,"..")));
	if(encrypted){
		r=ext_crypt_prepare(dir,false,&key);
		if(r==ENOKEY)nokey=true;
		else if(r)return r;
		if(find&&key){
			r=fscrypt_fname_encrypt(key,find,find_len,disk_name,sizeof(disk_name),&find_len);
			if(r)goto release;
		}else if(find&&nokey){
			r=fscrypt_fname_from_nokey(find,find_len,&search);
			if(r)goto release;
		}
	}
	if(!(raw=malloc(sb->block_size))){r=ENOMEM;goto release;}
	blocks=(dir->size+sb->block_size-1)/sb->block_size;
	for(logical=0;logical<blocks;logical++){
		if(unlikely((r=dir_block(dir,logical,raw,&physical))!=0))goto done;
		for(offset=0;offset<sb->block_size;){
			if(unlikely((r=dir_entry_parse(dir,raw,logical,offset,&loc))!=0))goto done;
			offset+=loc.rec_len;
			if(!loc.ino)continue;
			/* A metadata-csum tail is not a visible directory entry. */
			if(loc.file_type==0xde&&loc.name_len==0)continue;
			bool dot=(loc.name_len==1&&loc.name[0]=='.')||
				(loc.name_len==2&&!memcmp(loc.name,"..",2));
			if(encrypted&&!dot&&loc.name_len<16){r=EUCLEAN;goto done;}
			if(find){
				bool match;
				if(encrypted&&dot)continue;
				if(nokey){
					r=fscrypt_fname_match_nokey(&search,loc.name,loc.name_len,&match);
					if(r)goto done;
				}else match=find_len==loc.name_len&&
					!memcmp(key?(const void*)disk_name:find,loc.name,find_len);
				if(match){
					*out=loc,r=0;goto done;
				}
				continue;
			}
			if(dot)continue;
			if(visible++==nth){
				if(key){
					size_t size;
					r=fscrypt_fname_decrypt(key,loc.name,loc.name_len,
						display,sizeof(display)-1,&size);
					if(r)goto done;
					display[size]=0;
					if(strchr(display,'/')||!strcmp(display,".")||!strcmp(display,"..")){
						r=EUCLEAN;goto done;
					}
					memcpy(loc.name,display,size+1);
				}else if(nokey){
					r=fscrypt_fname_to_nokey(loc.name,loc.name_len,0,0,loc.name,sizeof(loc.name));
					if(r)goto done;
				}
				*out=loc,r=0;
				goto done;
			}
		}
	}
	r=ENOENT;
done:
	free(raw);
release:
	fscrypt_inode_destroy(key);
	return r;
}

int ext_dir_find(ext_node*dir,const char*name,ext_dirloc*out){
	if(unlikely(!name||!name[0]))RET(EINVAL);
	return dir_scan(dir,name,0,out);
}

int ext_dir_nth(ext_node*dir,size_t index,ext_dirloc*out){
	return dir_scan(dir,NULL,index,out);
}

static void dir_entry_fill(ext_node*dir,uint8_t*at,uint32_t rec,const void*name,
	size_t len,uint32_t ino,uint8_t type){
	memzero(at,rec);
	ext_put_le32(at,ino),ext_put_le16(at+4,dir_rec_encode(dir->sb,rec));
	if(dir->sb->has_filetype)at[6]=(uint8_t)len,at[7]=type;
	else ext_put_le16(at+6,(uint16_t)len);
	memcpy(at+8,name,len);
}

/*
 * Htree leaves are ordinary ext directory blocks, so lookup can scan them
 * linearly. Before the first mutation, drop the index flag; the dx root then
 * remains harmless slack in the oversized ".." record until an insertion
 * splits that record. Linux will subsequently treat the directory as linear.
 */
static int dir_make_linear(ext_node*dir){
	uint32_t flags;
	int r;
	if(unlikely(!dir))RET(EINVAL);
	if(!(dir->flags&EXT_INDEX_FL))return 0;
	flags=dir->flags;
	dir->flags&=~EXT_INDEX_FL;
	if(unlikely((r=ext_inode_sync(dir))!=0))dir->flags=flags;
	return r;
}

int ext_dir_add(ext_node*dir,const char*name,uint32_t ino,uint8_t type,ext_dirloc*out){
	ext_super*sb=dir?dir->sb:NULL;
	uint8_t*raw;
	uint64_t blocks,physical;
	uint32_t logical,offset,need,min,space;
	ext_dirloc loc,existing;
	uint8_t encrypted[255];
	const void*disk_name=name;
	size_t name_len;
	int r;
	if(unlikely(!sb||!ext_node_is_dir(dir)||!name||!name[0]||!ino))RET(EINVAL);
	if(unlikely(sb->read_only))RET(EROFS);
	if(unlikely(ext_node_deep_extent(dir)))RET(ENOTSUP);
	name_len=strlen(name);
	if(unlikely(name_len>255))RET(ENAMETOOLONG);
	if(dir->flags&EXT_ENCRYPT_FL){
		fscrypt_inode_info*key;
		r=ext_crypt_prepare(dir,false,&key);
		if(r)return r;
		r=fscrypt_fname_encrypt(key,name,name_len,encrypted,sizeof(encrypted),&name_len);
		fscrypt_inode_destroy(key);
		if(r)return r;
		disk_name=encrypted;
	}
	if(unlikely(strlen(name)>255))RET(ENAMETOOLONG);
	r=ext_dir_find(dir,name,&existing);
	if(!r)RET(EEXIST);
	if(unlikely(r!=ENOENT))return r;
	if(unlikely((r=dir_make_linear(dir))!=0))return r;
	need=ext_dir_min_rec((unsigned)name_len);
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	blocks=(dir->size+sb->block_size-1)/sb->block_size;
	for(logical=0;logical<blocks;logical++){
		if(unlikely((r=dir_block(dir,logical,raw,&physical))!=0))goto done;
		for(offset=0;offset<sb->block_size;offset+=loc.rec_len){
			if(unlikely((r=dir_entry_parse(dir,raw,logical,offset,&loc))!=0))goto done;
			if(!loc.ino&&loc.rec_len>=need){
				dir_entry_fill(dir,raw+offset,loc.rec_len,disk_name,name_len,ino,type);
				if(unlikely((r=dir_block_write(dir,physical,raw))!=0))goto done;
				goto found;
			}
			if(!loc.ino)continue;
			min=ext_dir_min_rec(loc.name_len);
			space=loc.rec_len-min;
			if(space<need)continue;
			ext_put_le16(raw+offset+4,dir_rec_encode(sb,min));
			offset+=min;
			dir_entry_fill(dir,raw+offset,space,disk_name,name_len,ino,type);
				if(unlikely((r=dir_block_write(dir,physical,raw))!=0))goto done;
			goto found;
		}
	}
	if(unlikely(blocks>UINT32_MAX)){
		r=EFBIG;
		goto done;
	}
	logical=(uint32_t)blocks;
	{
		bool unwritten;
		r=ext_map_block(dir,logical,true,&physical,&unwritten);
		if(r)goto done;
	}
	memzero(raw,sb->block_size);
	offset=0;
	dir_entry_fill(dir,raw,sb->block_size-dir_tail_size(sb),disk_name,name_len,ino,type);
	if(unlikely((r=dir_block_write(dir,physical,raw))!=0))goto done;
	dir->size=(uint64_t)(logical+1)*sb->block_size;
	if(unlikely((r=ext_inode_sync(dir))!=0))goto done;
found:
	if(out){
		memzero(out,sizeof(*out));
		out->ino=ino,out->logical=logical,out->offset=offset;
		out->rec_len=dir_rec_decode(sb,ext_get_le16(raw+offset+4));
		out->name_len=(uint8_t)strlen(name),out->file_type=type;
		strlcpy(out->name,name,sizeof(out->name));
	}
	r=0;
done:
	free(raw);
	return r;
}

int ext_dir_delete(ext_node*dir,const ext_dirloc*loc){
	ext_super*sb=dir?dir->sb:NULL;
	uint8_t*raw;
	uint64_t physical;
	uint32_t offset=0,prev=UINT32_MAX;
	ext_dirloc cur;
	int r;
	if(unlikely(!sb||!loc||!ext_node_is_dir(dir)))RET(EINVAL);
	if(unlikely(sb->read_only))RET(EROFS);
	if(unlikely(ext_node_deep_extent(dir)))RET(ENOTSUP);
	if(unlikely((r=dir_make_linear(dir))!=0))RET(r);
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	r=dir_block(dir,loc->logical,raw,&physical);
	if(r)goto done;
	while(offset<sb->block_size){
		if(unlikely((r=dir_entry_parse(dir,raw,loc->logical,offset,&cur))!=0))goto done;
		if(offset==loc->offset)break;
		prev=offset,offset+=cur.rec_len;
	}
	if(unlikely(offset!=loc->offset||cur.ino!=loc->ino)){
		r=ENOENT;
		goto done;
	}
	if(prev!=UINT32_MAX){
		uint32_t prev_rec=dir_rec_decode(sb,ext_get_le16(raw+prev+4));
		ext_put_le16(raw+prev+4,dir_rec_encode(sb,prev_rec+cur.rec_len));
	}else ext_put_le32(raw+offset,0);
	r=dir_block_write(dir,physical,raw);
done:
	free(raw);
	return r;
}

int ext_dir_replace(ext_node*dir,const ext_dirloc*loc,uint32_t ino,uint8_t type){
	ext_super*sb=dir?dir->sb:NULL;
	uint8_t*raw;
	uint64_t physical;
	ext_dirloc cur;
	int r;
	if(unlikely(!sb||!loc||!ino||!ext_node_is_dir(dir)))RET(EINVAL);
	if(unlikely(sb->read_only))RET(EROFS);
	if(unlikely(ext_node_deep_extent(dir)))RET(ENOTSUP);
	if(unlikely((r=dir_make_linear(dir))!=0))RET(r);
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	r=dir_block(dir,loc->logical,raw,&physical);
	if(!r)r=dir_entry_parse(dir,raw,loc->logical,loc->offset,&cur);
	if(!r&&unlikely(cur.ino!=loc->ino))r=ENOENT;
	if(!r){
		ext_put_le32(raw+loc->offset,ino);
		if(sb->has_filetype)raw[loc->offset+7]=type;
		r=dir_block_write(dir,physical,raw);
	}
	free(raw);
	return r;
}

int ext_dir_empty(ext_node*dir){
	ext_super*sb=dir?dir->sb:NULL;
	uint8_t*raw;
	uint64_t blocks,physical;
	uint32_t logical,offset;
	ext_dirloc loc;
	int r=0;
	if(unlikely(!sb||!ext_node_is_dir(dir)))RET(ENOTDIR);
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	blocks=(dir->size+sb->block_size-1)/sb->block_size;
	for(logical=0;logical<blocks;logical++){
		if(unlikely((r=dir_block(dir,logical,raw,&physical))!=0))goto done;
		for(offset=0;offset<sb->block_size;offset+=loc.rec_len){
			if(unlikely((r=dir_entry_parse(dir,raw,logical,offset,&loc))!=0))goto done;
			if(!loc.ino||(loc.name_len==1&&loc.name[0]=='.')||
				(loc.name_len==2&&!memcmp(loc.name,"..",2))||
				(loc.file_type==0xde&&!loc.name_len))continue;
			r=ENOTEMPTY;goto done;
		}
	}
done:
	free(raw);
	return r;
}

int ext_dir_set_parent(ext_node*dir,uint32_t parent){
	ext_dirloc loc;
	int r=ext_dir_find(dir,"..",&loc);
	if(r)return r;
	return ext_dir_replace(dir,&loc,parent,EXT_FT_DIR);
}

uint8_t ext_node_file_type(ext_node*node){
	if(ext_node_is_dir(node))return EXT_FT_DIR;
	if(ext_node_is_symlink(node))return EXT_FT_SYMLINK;
	return EXT_FT_REG_FILE;
}

static file_type node_vfs_type(ext_node*node){
	if(ext_node_is_dir(node))return FILE_FOLDER;
	if(ext_node_is_symlink(node))return FILE_SYMLINK;
	return FILE_NORMAL;
}

int ext_open_cb(file*parent,file**out,const char*name,file_flag flag){
	ext_super*sb=ext_file_super(parent);
	ext_node*dir=ext_file_node(parent),*node=NULL;
	ext_dirloc loc;
	file*fo=NULL;
	int r;
	if(unlikely(!parent||!out||!name||!sb||!dir))RET(EINVAL);
	mutex_lock(&sb->lock);
	if((r=ext_crypt_check_dir_key(dir,name,flag)))goto done;
	if(unlikely((r=ext_dir_find(dir,name,&loc))!=0))goto done;
	if((r=ext_node_get(sb,loc.ino,dir->ino,name,&node)))goto done;
	if((r=ext_crypt_check_child(dir,node)))goto done;
	if(S_ISREG(node->mode)&&(flag&FILE_ACCESS)&&(node->flags&EXT_ENCRYPT_FL)&&
		!fscrypt_keyring_contains(&sb->keys,node->crypt.policy.key_reference)){
		r=ENOKEY;
		goto done;
	}
	if(unlikely(!(fo=file_new_child(parent,name,node_vfs_type(node))))){
		r=ENOMEM;
		goto done;
	}
	ext_attach(fo,node),*out=fo,r=0;
done:
	if(node)ext_node_unref_locked(node);
	mutex_unlock(&sb->lock);
	return r;
}

static int ext_symlink_store(ext_node*node,const void*target,size_t len){
	ext_super*sb=node->sb;
	uint8_t raw[sizeof(node->block)];
	size_t done=0,chunk;
	uint32_t logical=0;
	unsigned i;
	int r;
	if(len<sizeof(node->block)){
		memzero(raw,sizeof(raw));
		memcpy(raw,target,len+1);
		node->flags&=~EXT_EXTENTS_FL;
		for(i=0;i<EXT_N_BLOCKS;i++)node->block[i]=ext_get_le32(raw+i*4U);
		node->size=len,node->map_blocks=0;
		return ext_inode_sync(node);
	}
	while(done<len){
		chunk=MIN(len-done,(size_t)sb->block_size);
		if((r=ext_write_mapped(node,logical++,0,target+done,chunk)))return r;
		done+=chunk;
	}
	node->size=len;
	return ext_inode_sync(node);
}

static int ext_symlink_encrypt(ext_node*node,const char*target){
	fscrypt_inode_info*key;
	size_t capacity=node->sb->block_size,length;
	uint8_t*disk;
	int r=ext_crypt_prepare(node,false,&key);
	if(r)return r;
	if(!(disk=malloc(capacity))){r=ENOMEM;goto out;}
	r=fscrypt_fname_encrypt(key,target,strlen(target),disk+2,capacity-3,&length);
	if(!r){
		ext_put_le16(disk,length);
		disk[length+2]=0;
		r=ext_symlink_store(node,disk,length+2);
	}
	free(disk);
out:
	fscrypt_inode_destroy(key);
	return r;
}

static int ext_create_owner(ext_node*node,const file_perm*perm){
	ext_super*sb=node->sb;
	uint8_t*raw;
	uint64_t offset;
	int r;
	if(perm->acl)return EOPNOTSUPP;
	if(ext_get_le32(sb->raw_super+72)&&(perm->uid>UINT16_MAX||perm->gid>UINT16_MAX))return EOVERFLOW;
	raw=malloc(sb->inode_size);
	if(!raw)return ENOMEM;
	r=ext_inode_location(sb,node->ino,&offset,NULL,NULL);
	if(!r)r=ext_raw_read(sb,offset,raw,sb->inode_size);
	if(!r){
		ext_put_le16(raw+2,(uint16_t)perm->uid);
		ext_put_le16(raw+24,(uint16_t)perm->gid);
		if(!ext_get_le32(sb->raw_super+72)){
			ext_put_le16(raw+120,(uint16_t)(perm->uid>>16));
			ext_put_le16(raw+122,(uint16_t)(perm->gid>>16));
		}
		r=ext_raw_write(sb,offset,raw,sb->inode_size);
		if(r)sb->read_only=true;
	}
	free(raw);
	return r;
}

int ext_symlink_cb(file*parent,file**out,const char*name,const char*target,const file_perm*perm){
	ext_super*sb=ext_file_super(parent);
	ext_node*dir=ext_file_node(parent),*node=NULL;
	ext_dirloc found;
	file*fo=NULL;
	bool invalid;
	bool tx=false;
	int r;
	invalid=!parent||!out||!name||!name[0]||!target||!target[0]||!sb||!dir||!perm;
	if(unlikely(invalid))RET(EINVAL);
	*out=NULL;
	mutex_lock(&sb->lock);
	if(unlikely(sb->read_only)){
		r=EROFS;
		goto done;
	}
	if(unlikely(ext_node_deep_extent(dir))){
		r=ENOTSUP;
		goto done;
	}
	if((dir->flags&EXT_ENCRYPT_FL)&&!fscrypt_keyring_contains(&sb->keys,dir->crypt.policy.key_reference)){
		r=ENOKEY;
		goto done;
	}
	if(unlikely(sb->free_inodes<1||sb->free_blocks==0)){
		r=ENOSPC;
		goto done;
	}
	if(unlikely((r=ext_txn_begin(sb))!=0))goto done;
	tx=true;
	r=ext_dir_find(dir,name,&found);
	if(!r){
		r=EEXIST;
		goto done;
	}
	if(unlikely(r!=ENOENT))goto done;
	if(unlikely(!(fo=file_new_child(parent,name,FILE_SYMLINK)))){
		r=ENOMEM;
		goto done;
	}
	if(unlikely((r=ext_inode_alloc(sb,S_IFLNK|0777,dir->ino,name,&node))!=0))goto done;
	if((r=ext_crypt_inherit(dir,node)))goto rollback;
	r=ext_create_owner(node,perm);
	if(unlikely(r!=0))goto rollback;
	r=node->flags&EXT_ENCRYPT_FL?ext_symlink_encrypt(node,target):
		ext_symlink_store(node,target,strlen(target));
	if(unlikely(r!=0))goto rollback;
	if(unlikely((r=ext_dir_add(dir,name,node->ino,EXT_FT_SYMLINK,NULL))!=0))goto rollback;
	ext_attach(fo,node),*out=fo,fo=NULL,r=0;
	goto done;
rollback:
	node->links=0,node->unlinked=true;
done:
	if(fo)file_unref(fo);
	if(node)ext_node_unref_locked(node);
	if(tx){
		if(!r)r=ext_txn_commit(sb);
		else ext_txn_abort(sb,r);
	}
	mutex_unlock(&sb->lock);
	return r;
}

static int ext_symlink_decrypt(ext_node*node,char*target,size_t len,size_t*used){
	ext_super*sb=node->sb;
	fscrypt_inode_info*key=NULL;
	uint8_t*disk;
	uint64_t physical;
	size_t length,capacity;
	bool unwritten;
	int r;
	if(node->size<18||node->size>=sb->block_size)return EUCLEAN;
	capacity=MAX((size_t)node->size+1,(size_t)253);
	if(!(disk=malloc(capacity)))return ENOMEM;
	if(ext_node_fast_symlink(node)){
		for(size_t i=0;i<node->size;i++)disk[i]=(uint8_t)(node->block[i/4]>>(8*(i%4)));
	}else{
		r=ext_map_block(node,0,false,&physical,&unwritten);
		if(r)goto out;
		if(!physical||unwritten){r=EUCLEAN;goto out;}
		r=ext_raw_read(sb,physical*sb->block_size,disk,node->size);
		if(r)goto out;
	}
	length=ext_get_le16(disk);
	if(length<16||length!=node->size-2){r=EUCLEAN;goto out;}
	r=ext_crypt_prepare(node,false,&key);
	if(r==ENOKEY){
		r=fscrypt_fname_to_nokey(disk+2,length,0,0,(char*)disk,capacity);
		if(!r)length=strlen((const char*)disk);
	}else if(!r)r=fscrypt_fname_decrypt(key,disk+2,length,disk,capacity,&length);
	if(!r){
		length=MIN(length,len);
		memcpy(target,disk,length);
		*used=length;
	}
out:
	fscrypt_inode_destroy(key);
	crypto_memzero(disk,capacity);
	free(disk);
	return r;
}

int ext_readlink_cb(file*fo,char*target,size_t len,size_t*used){
	ext_super*sb=ext_file_super(fo);
	ext_node*node=ext_file_node(fo);
	uint8_t raw[sizeof(node->block)];
	uint64_t physical;
	size_t total=0,copy,inside;
	unsigned i;
	bool unwritten;
	int r=0;
	if(unlikely(!fo||!target||!len||!sb||!node))RET(EINVAL);
	if(used)*used=0;
	mutex_lock(&sb->lock);
	if(unlikely(!ext_node_is_symlink(node))){
		r=EINVAL;
		goto out;
	}
	if(node->flags&EXT_ENCRYPT_FL){
		r=ext_symlink_decrypt(node,target,len,&total);
		goto out;
	}
	copy=MIN(len,(size_t)MIN(node->size,(uint64_t)SIZE_MAX));
	if(ext_node_fast_symlink(node)){
		for(i=0;i<EXT_N_BLOCKS;i++)ext_put_le32(raw+i*4U,node->block[i]);
		memcpy(target,raw,copy),total=copy;
		goto out;
	}
	while(total<copy){
		if(unlikely(total/sb->block_size>UINT32_MAX)){
			r=EFBIG;
			break;
		}
		r=ext_map_block(node,(uint32_t)(total/sb->block_size),false,&physical,&unwritten);
		if(r)break;
		if(unlikely(!physical||unwritten)){
			r=EIO;
			break;
		}
		inside=total%sb->block_size;
		i=MIN(copy-total,(size_t)sb->block_size-inside);
		r=ext_raw_read(sb,physical*sb->block_size+inside,target+total,i);
		if(r)break;
		total+=i;
	}
out:
	if(used)*used=total;
	mutex_unlock(&sb->lock);
	return r;
}

static int init_new_directory(ext_node*node,uint32_t parent){
	ext_super*sb=node->sb;
	uint8_t*raw;
	uint64_t physical;
	bool unwritten;
	int r;
	if(unlikely((r=ext_map_block(node,0,true,&physical,&unwritten))!=0))RET(r);
	if(unlikely(!(raw=zalloc(sb->block_size))))RET(ENOMEM);
	dir_entry_fill(node,raw,ext_dir_min_rec(1),".",1,node->ino,EXT_FT_DIR);
	dir_entry_fill(
		node,raw+ext_dir_min_rec(1),
		sb->block_size-dir_tail_size(sb)-ext_dir_min_rec(1),
		"..",2,parent,EXT_FT_DIR
	);
	r=dir_block_write(node,physical,raw);
	free(raw);
	if(r)return r;
	node->size=sb->block_size,node->map_blocks=1;
	return ext_inode_sync(node);
}

int ext_create_cb(file*parent,file**out,const char*name,file_flag flag,const file_perm*perm){
	ext_super*sb=ext_file_super(parent);
	ext_node*dir=ext_file_node(parent),*node=NULL;
	ext_dirloc found;
	file*fo=NULL;
	bool directory=has_bit(flag,FILE_DIR);
	uint16_t disk_mode;
	bool tx=false;
	int r;
	if(unlikely(!parent||!out||!name||!name[0]||!sb||!dir||!perm))RET(EINVAL);
	disk_mode=(uint16_t)((perm->mode&07777)|(directory?S_IFDIR:S_IFREG));
	*out=NULL;
	mutex_lock(&sb->lock);
	if(unlikely(sb->read_only)){
		r=EROFS;
		goto done;
	}
	if(unlikely(ext_node_deep_extent(dir))){
		r=ENOTSUP;
		goto done;
	}
	if((dir->flags&EXT_ENCRYPT_FL)&&!fscrypt_keyring_contains(&sb->keys,dir->crypt.policy.key_reference)){
		r=ENOKEY;
		goto done;
	}
	if(unlikely(sb->free_inodes<1||sb->free_blocks==0)){
		r=ENOSPC;
		goto done;
	}
	if(unlikely((r=ext_txn_begin(sb))!=0))goto done;
	tx=true;
	r=ext_dir_find(dir,name,&found);
	if(!r){
		r=EEXIST;
		goto done;
	}
	if(unlikely(r!=ENOENT))goto done;
	if(unlikely(directory&&dir->links==UINT16_MAX)){
		r=EMLINK;
		goto done;
	}
	if(unlikely(!(fo=file_new_child(parent,name,directory?FILE_FOLDER:FILE_NORMAL)))){
		r=ENOMEM;goto done;
	}
	if(unlikely((r=ext_inode_alloc(sb,disk_mode,dir->ino,name,&node))!=0))goto done;
	if((r=ext_crypt_inherit(dir,node)))goto rollback;
	r=ext_create_owner(node,perm);
	if(unlikely(r!=0))goto rollback;
	if(directory&&unlikely((r=init_new_directory(node,dir->ino))!=0))goto rollback;
	if(unlikely((r=ext_dir_add(dir,name,node->ino,ext_node_file_type(node),NULL))!=0))goto rollback;
	if(directory){
		dir->links++;
		if(unlikely((r=ext_inode_sync(dir))!=0)){
			sb->read_only=true;
			goto done;
		}
	}
	ext_attach(fo,node),*out=fo,fo=NULL,r=0;
	goto done;
rollback:
	node->links=0,node->unlinked=true;
done:
	if(fo)file_unref(fo);
	if(node)ext_node_unref_locked(node);
	if(tx){
		if(!r)r=ext_txn_commit(sb);
		else ext_txn_abort(sb,r);
	}
	mutex_unlock(&sb->lock);
	return r;
}
