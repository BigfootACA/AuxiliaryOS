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

#define EXT_DX_ENTRY_SIZE 8U
#define EXT_DIR_LINEARIZE_MAX_BYTES (64U*1024U*1024U)
#define EXT_DIR_CURSOR_CACHE_BYTES (16U*1024U*1024U)

struct ext_dir_cursor{
	uint32_t*leaves;
	size_t leaf_count,leaf_index,next_index;
	uint32_t logical,offset,flags;
	uint64_t blocks,size,version;
	uint8_t*raw,*leaf_raw;
	ext_dirloc*entry_cache;
	size_t entry_count;
	bool indexed,loaded,initialized;
};

static int dir_block_read(ext_node*dir,uint32_t logical,uint8_t*raw,uint64_t*physical){
	bool unwritten;
	uint64_t mapped;
	int r=ext_map_block(dir,logical,false,&mapped,&unwritten);
	if(r)return r;
	if(unlikely(!mapped||unwritten))RET(EIO);
	if((r=ext_block_read(dir->sb,mapped,raw))!=0)return r;
	if(physical)*physical=mapped;
	return 0;
}

static int dir_block(ext_node*dir,uint32_t logical,uint8_t*raw,uint64_t*physical){
	int r=dir_block_read(dir,logical,raw,physical);
	return r?r:ext_dir_csum_verify(dir,raw);
}

static int dir_index_block(ext_node*dir,uint32_t logical,uint8_t*raw,uint64_t*physical){
	int r=dir_block_read(dir,logical,raw,physical);
	return r?r:ext_dir_dx_csum_verify(dir,raw);
}

static int dir_block_write(ext_node*dir,uint64_t physical,uint8_t*raw){
	ext_dir_csum_set(dir,raw);
	return ext_block_write(dir->sb,physical,raw);
}

static uint32_t dir_tail_size(ext_super*sb){
	return sb->ro_compat&EXT_RO_METADATA_CSUM?EXT_DIR_TAIL_SIZE:0;
}

static uint32_t dir_dx_limit(ext_super*sb,bool root){
	uint32_t base=root?32U:8U;
	uint32_t tail=sb->ro_compat&EXT_RO_METADATA_CSUM?8U:0;
	return (sb->block_size-base-tail)/EXT_DX_ENTRY_SIZE;
}

static int dir_dx_header(ext_node*dir,const uint8_t*raw,bool root,uint32_t*count){
	ext_super*sb=dir->sb;
	uint32_t offset,limit,entries;
	if(root){
		if(unlikely(ext_get_le32(raw+24)||raw[29]!=8||raw[30]>1||
			dir_rec_decode(sb,ext_get_le16(raw+4))!=12||
			dir_rec_decode(sb,ext_get_le16(raw+16))!=sb->block_size-12))RET(EIO);
		offset=32;
	}else{
		if(unlikely(ext_get_le32(raw)||raw[6]||raw[7]||
			dir_rec_decode(sb,ext_get_le16(raw+4))!=sb->block_size))RET(EIO);
		offset=8;
	}
	limit=ext_get_le16(raw+offset);
	entries=ext_get_le16(raw+offset+2);
	if(unlikely(!limit||limit!=dir_dx_limit(sb,root)||!entries||entries>limit))RET(EIO);
	*count=entries;
	return 0;
}

static int dir_dx_append(uint32_t**leaves,size_t*count,size_t*capacity,
	uint32_t block,uint64_t blocks){
	if(unlikely(!block||block>=blocks))RET(EIO);
	if(*count>=*capacity){
		size_t target=*capacity?*capacity*2U:16U;
		uint32_t*replacement;
		if(unlikely(!(replacement=realloc(*leaves,target*sizeof(*replacement)))))
			RET(ENOMEM);
		*leaves=replacement,*capacity=target;
	}
	(*leaves)[(*count)++]=block;
	return 0;
}

static int dir_dx_collect(ext_node*dir,uint32_t**out,size_t*out_count){
	ext_super*sb=dir->sb;
	uint64_t blocks=(dir->size+sb->block_size-1)/sb->block_size;
	uint8_t*root=NULL,*node=NULL;
	uint32_t*leaves=NULL,entries,sub,i,j;
	size_t count=0,capacity=0;
	int r=0;
	*out=NULL,*out_count=0;
	if(unlikely(!blocks||blocks>UINT32_MAX||blocks>sb->blocks_count))RET(EIO);
	if(unlikely(!(root=malloc(sb->block_size))))RET(ENOMEM);
	if((r=dir_index_block(dir,0,root,NULL))!=0)goto done;
	if((r=dir_dx_header(dir,root,true,&entries))!=0)goto done;
	if(root[30]){
		if(unlikely(!(node=malloc(sb->block_size)))){r=ENOMEM;goto done;}
		for(i=0;i<entries;i++){
			uint32_t child=ext_get_le32(root+32+i*EXT_DX_ENTRY_SIZE+4)&0x0fffffffU;
			if(unlikely(!child||child>=blocks)){r=EIO;goto done;}
			if((r=dir_index_block(dir,child,node,NULL))!=0)goto done;
			if((r=dir_dx_header(dir,node,false,&sub))!=0)goto done;
			for(j=0;j<sub;j++){
				uint32_t leaf=ext_get_le32(node+8+j*EXT_DX_ENTRY_SIZE+4)&0x0fffffffU;
				if((r=dir_dx_append(&leaves,&count,&capacity,leaf,blocks))!=0)
					goto done;
			}
		}
	}else for(i=0;i<entries;i++){
		uint32_t leaf=ext_get_le32(root+32+i*EXT_DX_ENTRY_SIZE+4)&0x0fffffffU;
		if((r=dir_dx_append(&leaves,&count,&capacity,leaf,blocks))!=0)goto done;
	}
	*out=leaves,*out_count=count;
	leaves=NULL;
done:
	free(leaves);
	free(node);
	free(root);
	return r;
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

typedef struct dir_scan_filter{
	const char*find;
	const uint8_t*disk_name;
	fscrypt_inode_info*key;
	fscrypt_nokey_name*search;
	size_t find_len,nth,visible;
	bool encrypted,nokey;
}dir_scan_filter;

/* -1 once out has the entry, 0 when the block does not, or an errno. */
static int dir_scan_block(ext_node*dir,const uint8_t*raw,uint32_t logical,
	uint32_t limit,dir_scan_filter*filter,ext_dirloc*out){
	uint32_t offset=0;
	ext_dirloc loc;
	char display[FILE_NAME_MAX];
	int r;
	while(offset<limit){
		if(unlikely((r=dir_entry_parse(dir,raw,logical,offset,&loc))!=0))return r;
		offset+=loc.rec_len;
		if(!loc.ino)continue;
		if(loc.file_type==EXT_DIR_TAIL_TYPE&&!loc.name_len)continue;
		bool dot=(loc.name_len==1&&loc.name[0]=='.')||
			(loc.name_len==2&&!memcmp(loc.name,"..",2));
		if(filter->encrypted&&!dot&&loc.name_len<16)RET(EUCLEAN);
		if(filter->find){
			bool match;
			if(filter->encrypted&&dot)continue;
			if(filter->nokey){
				r=fscrypt_fname_match_nokey(filter->search,loc.name,loc.name_len,&match);
				if(r)return r;
			}else match=filter->find_len==loc.name_len&&!memcmp(
				filter->key?(const void*)filter->disk_name:filter->find,
				loc.name,filter->find_len);
			if(match){
				*out=loc;
				return -1;
			}
			continue;
		}
		if(dot)continue;
		if(filter->visible++==filter->nth){
			if(filter->key){
				size_t size;
				r=fscrypt_fname_decrypt(filter->key,loc.name,loc.name_len,
					display,sizeof(display)-1,&size);
				if(r)return r;
				display[size]=0;
				if(strchr(display,'/')||!strcmp(display,".")||!strcmp(display,".."))
					RET(EUCLEAN);
				memcpy(loc.name,display,size+1);
			}else if(filter->nokey){
				r=fscrypt_fname_to_nokey(loc.name,loc.name_len,0,0,
					loc.name,sizeof(loc.name));
				if(r)return r;
			}
			*out=loc;
			return -1;
		}
	}
	return 0;
}

static int dir_scan(ext_node*dir,const char*find,size_t nth,ext_dirloc*out){
	ext_super*sb=dir?dir->sb:NULL;
	uint8_t*raw;
	uint8_t disk_name[255];
	fscrypt_nokey_name search;
	fscrypt_inode_info*key=NULL;
	dir_scan_filter filter;
	size_t find_len=find?strlen(find):0;
	uint64_t blocks;
	uint32_t logical,entries,*leaves=NULL;
	size_t leaf_count=0;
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
	filter=(dir_scan_filter){
		.find=find,.disk_name=disk_name,.key=key,.search=&search,
		.find_len=find_len,.nth=nth,.encrypted=encrypted,.nokey=nokey,
	};
	if(dir->flags&EXT_INDEX_FL){
		if((r=dir_index_block(dir,0,raw,NULL))!=0)goto done;
		if((r=dir_dx_header(dir,raw,true,&entries))!=0)goto done;
		r=dir_scan_block(dir,raw,0,sb->block_size,&filter,out);
		if(r<0){r=0;goto done;}
		if(r)goto done;
		if(find&&(!strcmp(find,".")||!strcmp(find,".."))){r=ENOENT;goto done;}
		if((r=dir_dx_collect(dir,&leaves,&leaf_count))!=0)goto done;
		for(size_t i=0;i<leaf_count;i++){
			if((r=dir_block(dir,leaves[i],raw,NULL))!=0)break;
			r=dir_scan_block(dir,raw,leaves[i],
				sb->block_size-dir_tail_size(sb),&filter,out);
			if(r)break;
		}
		if(r<0)r=0;
		else if(!r)r=ENOENT;
	}else{
		blocks=(dir->size+sb->block_size-1)/sb->block_size;
		for(logical=0;logical<blocks;logical++){
			if(unlikely((r=dir_block(dir,logical,raw,NULL))!=0))goto done;
			r=dir_scan_block(dir,raw,logical,
				sb->block_size-dir_tail_size(sb),&filter,out);
			if(r)break;
		}
		if(r<0)r=0;
		else if(!r)r=ENOENT;
	}
done:
	free(leaves);
	free(raw);
release:
	fscrypt_inode_destroy(key);
	return r;
}

int ext_dir_find(ext_node*dir,const char*name,ext_dirloc*out){
	if(unlikely(!name||!name[0]))RET(EINVAL);
	return dir_scan(dir,name,0,out);
}

static void dir_cursor_reset(ext_dir_cursor*cursor){
	if(!cursor)return;
	free(cursor->leaves);
	cursor->leaves=NULL,cursor->leaf_count=0;
	free(cursor->leaf_raw);
	cursor->leaf_raw=NULL;
	free(cursor->entry_cache);
	cursor->entry_cache=NULL,cursor->entry_count=0;
	cursor->leaf_index=0,cursor->next_index=0;
	cursor->logical=0,cursor->offset=0;
	cursor->blocks=0,cursor->size=0,cursor->version=0;
	cursor->flags=0;
	cursor->indexed=false,cursor->loaded=false,cursor->initialized=false;
}

static void dir_cursor_build_entries(ext_node*dir,ext_dir_cursor*cursor);

static int dir_cursor_prefetch(ext_node*dir,ext_dir_cursor*cursor){
	ext_super*sb=dir->sb;
	uint64_t bytes,physical;
	uint64_t*physical_blocks=NULL;
	uint8_t*cache=NULL;
	size_t i;
	int r=0;
	if(!cursor->indexed||!cursor->leaf_count||
		cursor->leaf_count>UINT64_MAX/sb->block_size)
		return 0;
	bytes=(uint64_t)cursor->leaf_count*sb->block_size;
	if(bytes>EXT_DIR_CURSOR_CACHE_BYTES||bytes>SIZE_MAX)return 0;
	if(!(physical_blocks=malloc(cursor->leaf_count*sizeof(*physical_blocks)))||
		!(cache=malloc((size_t)bytes))){
		free(physical_blocks),free(cache);
		return 0;
	}
	for(i=0;i<cursor->leaf_count;i++){
		bool unwritten;
		if((r=ext_map_block(dir,cursor->leaves[i],false,&physical,
			&unwritten))!=0||!physical||unwritten){
			r=0;
			goto fallback;
		}
		physical_blocks[i]=physical;
	}
	for(i=0;i<cursor->leaf_count;){
		size_t start=i,end=i+1;
		while(end<cursor->leaf_count&&
			physical_blocks[end]==physical_blocks[end-1]+1)end++;
		if(physical_blocks[start]>UINT64_MAX/sb->block_size){
			r=0;
			goto fallback;
		}
		/* Without a journal a changed leaf may only be in the buffer cache. */
		if(!sb->journal_active&&!sb->read_only){
			for(size_t block=start;block<end;block++)
				if((r=ext_block_read(sb,physical_blocks[block],cache+block*sb->block_size)))goto done;
		}else if((r=ext_raw_read(sb,physical_blocks[start]*sb->block_size,
			cache+start*sb->block_size,
			(end-start)*sb->block_size))!=0)goto done;
		for(size_t block=start;block<end;block++){
			if((r=ext_dir_csum_verify(dir,cache+block*sb->block_size))!=0)
				goto done;
		}
		i=end;
	}
	cursor->leaf_raw=cache;
	cache=NULL;
	dir_cursor_build_entries(dir,cursor);
	done:
	free(physical_blocks),free(cache);
	return r;
fallback:
	free(physical_blocks),free(cache);
	return 0;
}

static void dir_cursor_build_entries(ext_node*dir,ext_dir_cursor*cursor){
	ext_super*sb=dir->sb;
	ext_dirloc*entries=NULL;
	size_t count=0,capacity=0;
	uint32_t usable=sb->block_size-dir_tail_size(sb);
	const size_t max_entries=EXT_DIR_CURSOR_CACHE_BYTES/sizeof(*entries);
	if(!cursor->leaf_raw||!cursor->leaf_count||!max_entries)return;
	for(size_t i=0;i<cursor->leaf_count;i++){
		uint8_t*raw=cursor->leaf_raw+i*sb->block_size;
		uint32_t offset=0;
		while(offset<usable){
			ext_dirloc loc;
			if(dir_entry_parse(dir,raw,cursor->leaves[i],offset,&loc)!=0)
				goto fail;
			offset+=loc.rec_len;
			if(!loc.ino||(loc.file_type==EXT_DIR_TAIL_TYPE&&!loc.name_len))
				continue;
			if((loc.name_len==1&&loc.name[0]=='.')||
				(loc.name_len==2&&!memcmp(loc.name,"..",2)))continue;
			if(count>=max_entries)goto fail;
			if(count>=capacity){
				size_t target=capacity?capacity*2U:1024U;
				if(target>max_entries)target=max_entries;
				ext_dirloc*replacement=realloc(entries,
					target*sizeof(*replacement));
				if(!replacement)goto fail;
				entries=replacement,capacity=target;
			}
			entries[count++]=loc;
		}
	}
	cursor->entry_cache=entries,cursor->entry_count=count;
	return;
fail:
	free(entries);
}


void ext_dir_cursor_destroy(ext_node*node){
	ext_dir_cursor*cursor=node?node->dir_cursor:NULL;
	if(!cursor)return;
	dir_cursor_reset(cursor);
	free(cursor->raw);
	free(cursor);
	node->dir_cursor=NULL;
}

static int dir_cursor_init(ext_node*dir,ext_dir_cursor*cursor){
	ext_super*sb=dir->sb;
	ext_dirloc loc;
	uint32_t entries,offset=0;
	int r;
	cursor->size=dir->size,cursor->flags=dir->flags;
	cursor->version=dir->dir_version;
	cursor->indexed=(dir->flags&EXT_INDEX_FL)!=0;
	if(cursor->indexed){
		if(dir->links==1)RET(ENOTSUP);
		if((r=dir_index_block(dir,0,cursor->raw,NULL))!=0)return r;
		if((r=dir_dx_header(dir,cursor->raw,true,&entries))!=0)return r;
		for(unsigned i=0;i<2;i++){
			if(unlikely(offset>=sb->block_size))RET(EIO);
			if((r=dir_entry_parse(dir,cursor->raw,0,offset,&loc))!=0)return r;
			bool dot=(i==0&&loc.name_len==1&&loc.name[0]=='.')||
				(i==1&&loc.name_len==2&&!memcmp(loc.name,"..",2));
			if(unlikely(!loc.ino||!dot))RET(EIO);
			offset+=loc.rec_len;
		}
		if((r=dir_dx_collect(dir,&cursor->leaves,&cursor->leaf_count))!=0)
			return r;
		if((r=dir_cursor_prefetch(dir,cursor))!=0)return r;
	}else{
		cursor->blocks=(dir->size+sb->block_size-1)/sb->block_size;
		if(cursor->blocks>UINT32_MAX)RET(EFBIG);
	}
	cursor->initialized=true;
	return 0;
}

static int dir_cursor_load(ext_node*dir,ext_dir_cursor*cursor){
	if(cursor->indexed){
		if(cursor->leaf_index>=cursor->leaf_count)RET(ENOENT);
		cursor->logical=cursor->leaves[cursor->leaf_index];
	}else if(cursor->logical>=cursor->blocks)RET(ENOENT);
	if(cursor->leaf_raw)
		memcpy(cursor->raw,cursor->leaf_raw+
			cursor->leaf_index*dir->sb->block_size,dir->sb->block_size);
	else{
		int r=dir_block(dir,cursor->logical,cursor->raw,NULL);
		if(r)return r;
	}
	cursor->offset=0,cursor->loaded=true;
	return 0;
}

static int dir_cursor_next(ext_node*dir,ext_dir_cursor*cursor,ext_dirloc*out){
	ext_super*sb=dir->sb;
	uint32_t usable=sb->block_size-dir_tail_size(sb);
	int r;
	for(;;){
		if(!cursor->loaded){
			r=dir_cursor_load(dir,cursor);
			if(r)return r;
		}
		if(cursor->offset>=usable){
			if(cursor->indexed)cursor->leaf_index++;
			else cursor->logical++;
			cursor->loaded=false;
			continue;
		}
		ext_dirloc loc;
		if((r=dir_entry_parse(dir,cursor->raw,cursor->logical,
			cursor->offset,&loc))!=0)return r;
		if(unlikely(cursor->offset+loc.rec_len>usable))RET(EIO);
		cursor->offset+=loc.rec_len;
		if(!loc.ino||
			(loc.file_type==EXT_DIR_TAIL_TYPE&&!loc.name_len))continue;
		if((loc.name_len==1&&loc.name[0]=='.')||
			(loc.name_len==2&&!memcmp(loc.name,"..",2)))continue;
		*out=loc;
		return 0;
	}
}


int ext_dir_nth(ext_node*dir,size_t index,ext_dirloc*out){
	ext_super*sb=dir?dir->sb:NULL;
	ext_dir_cursor*cursor;
	ext_dirloc loc;
	int r;
	if(unlikely(!sb||!ext_node_is_dir(dir)||!out))RET(ENOTDIR);
	if((dir->flags&(EXT_ENCRYPT_FL|EXT_CASEFOLD_FL))!=0)
		return dir_scan(dir,NULL,index,out);
	if(unlikely((dir->flags&EXT_INDEX_FL)&&dir->links==1))RET(ENOTSUP);
	if(!dir->dir_cursor){
		if(unlikely(!(cursor=zalloc(sizeof(*cursor)))))RET(ENOMEM);
		cursor->raw=malloc(sb->block_size);
		if(!cursor->raw){free(cursor);RET(ENOMEM);}
		dir->dir_cursor=cursor;
	}else cursor=dir->dir_cursor;
	if(cursor->initialized&&(cursor->version!=dir->dir_version||
		cursor->size!=dir->size||cursor->flags!=dir->flags))
		dir_cursor_reset(cursor);
	if(cursor->initialized&&index<cursor->next_index)dir_cursor_reset(cursor);
	if(!cursor->initialized&&
		(unlikely((r=dir_cursor_init(dir,cursor))!=0))){
		dir_cursor_reset(cursor);
		return r;
	}
	if(cursor->entry_cache){
		if(index>=cursor->entry_count)RET(ENOENT);
		*out=cursor->entry_cache[index];
		return 0;
	}
	while(cursor->next_index<=index){
		if((r=dir_cursor_next(dir,cursor,&loc))!=0)return r;
		if(cursor->next_index==index){
			*out=loc;
			cursor->next_index++;
			return 0;
		}
		cursor->next_index++;
	}
	RET(EIO);
}

static void dir_entry_fill(ext_node*dir,uint8_t*at,uint32_t rec,const void*name,
	size_t len,uint32_t ino,uint8_t type){
	memzero(at,rec);
	ext_put_le32(at,ino),ext_put_le16(at+4,dir_rec_encode(dir->sb,rec));
	if(dir->sb->has_filetype)at[6]=(uint8_t)len,at[7]=type;
	else ext_put_le16(at+6,(uint16_t)len);
	memcpy(at+8,name,len);
}

static uint32_t dir_hash_rol(uint32_t value,unsigned shift){
	return(value<<shift)|(value>>(32U-shift));
}

static uint32_t dir_hash_legacy(const uint8_t*name,size_t len,bool is_unsigned){
	uint32_t hash0=0x12a3fe2dU,hash1=0x37abe8f9U;
	for(size_t i=0;i<len;i++){
		int32_t ch=is_unsigned?name[i]:(int8_t)name[i];
		uint32_t hash=hash1+(hash0^((uint32_t)ch*7152373U));
		if(hash&0x80000000U)hash-=0x7fffffffU;
		hash1=hash0,hash0=hash;
	}
	return hash0<<1;
}

static uint32_t dir_hash_half_md4(uint32_t state[4],const uint8_t*name,
	size_t len,bool is_unsigned){
	uint32_t input[8];
	uint32_t pad=(uint32_t)len|((uint32_t)len<<8);
	pad|=pad<<16;
	size_t bytes=MIN(len,sizeof(input));
	size_t words=bytes/4;
	for(size_t i=0;i<words;i++){
		uint32_t a=is_unsigned?name[i*4]:(uint32_t)(int32_t)(int8_t)name[i*4];
		uint32_t b=is_unsigned?name[i*4+1]:(uint32_t)(int32_t)(int8_t)name[i*4+1];
		uint32_t c=is_unsigned?name[i*4+2]:(uint32_t)(int32_t)(int8_t)name[i*4+2];
		uint32_t d=is_unsigned?name[i*4+3]:(uint32_t)(int32_t)(int8_t)name[i*4+3];
		input[i]=(a<<24)+(b<<16)+(c<<8)+d;
	}
	if(bytes%4){
		uint32_t value=pad;
		for(size_t i=words*4;i<bytes;i++){
			uint32_t ch=is_unsigned?name[i]:(uint32_t)(int32_t)(int8_t)name[i];
			value=ch+(value<<8);
		}
		input[words++]=value;
	}
	while(words<ARRAYLEN(input))input[words++]=pad;
	uint32_t a=state[0],b=state[1],c=state[2],d=state[3];
#define EXT_HASH_F(x,y,z) ((z)^((x)&((y)^(z))))
#define EXT_HASH_G(x,y,z) (((x)&(y))+(((x)^(y))&(z)))
#define EXT_HASH_H(x,y,z) ((x)^(y)^(z))
#define EXT_HASH_ROUND(fn,v,w,x,y,index,shift,constant) \
	(v=dir_hash_rol(v+fn(w,x,y)+input[index]+constant,shift))
	EXT_HASH_ROUND(EXT_HASH_F,a,b,c,d,0,3,0);
	EXT_HASH_ROUND(EXT_HASH_F,d,a,b,c,1,7,0);
	EXT_HASH_ROUND(EXT_HASH_F,c,d,a,b,2,11,0);
	EXT_HASH_ROUND(EXT_HASH_F,b,c,d,a,3,19,0);
	EXT_HASH_ROUND(EXT_HASH_F,a,b,c,d,4,3,0);
	EXT_HASH_ROUND(EXT_HASH_F,d,a,b,c,5,7,0);
	EXT_HASH_ROUND(EXT_HASH_F,c,d,a,b,6,11,0);
	EXT_HASH_ROUND(EXT_HASH_F,b,c,d,a,7,19,0);
	EXT_HASH_ROUND(EXT_HASH_G,a,b,c,d,1,3,0x5a827999U);
	EXT_HASH_ROUND(EXT_HASH_G,d,a,b,c,3,5,0x5a827999U);
	EXT_HASH_ROUND(EXT_HASH_G,c,d,a,b,5,9,0x5a827999U);
	EXT_HASH_ROUND(EXT_HASH_G,b,c,d,a,7,13,0x5a827999U);
	EXT_HASH_ROUND(EXT_HASH_G,a,b,c,d,0,3,0x5a827999U);
	EXT_HASH_ROUND(EXT_HASH_G,d,a,b,c,2,5,0x5a827999U);
	EXT_HASH_ROUND(EXT_HASH_G,c,d,a,b,4,9,0x5a827999U);
	EXT_HASH_ROUND(EXT_HASH_G,b,c,d,a,6,13,0x5a827999U);
	EXT_HASH_ROUND(EXT_HASH_H,a,b,c,d,3,3,0x6ed9eba1U);
	EXT_HASH_ROUND(EXT_HASH_H,d,a,b,c,7,9,0x6ed9eba1U);
	EXT_HASH_ROUND(EXT_HASH_H,c,d,a,b,2,11,0x6ed9eba1U);
	EXT_HASH_ROUND(EXT_HASH_H,b,c,d,a,6,15,0x6ed9eba1U);
	EXT_HASH_ROUND(EXT_HASH_H,a,b,c,d,1,3,0x6ed9eba1U);
	EXT_HASH_ROUND(EXT_HASH_H,d,a,b,c,5,9,0x6ed9eba1U);
	EXT_HASH_ROUND(EXT_HASH_H,c,d,a,b,0,11,0x6ed9eba1U);
	EXT_HASH_ROUND(EXT_HASH_H,b,c,d,a,4,15,0x6ed9eba1U);
#undef EXT_HASH_ROUND
#undef EXT_HASH_F
#undef EXT_HASH_G
#undef EXT_HASH_H
	state[0]+=a,state[1]+=b,state[2]+=c,state[3]+=d;
	return state[1]&~1U;
}

static int dir_dx_name_hash(ext_node*dir,const uint8_t*name,size_t len,
	uint8_t version,uint32_t*out){
	uint32_t state[4];
	bool seed=false;
	uint32_t flags=ext_get_le32(dir->sb->raw_super+352);
	bool is_unsigned=(flags&2U)!=0;
	if(version>1)RET(ENOTSUP);
	if(version==0)*out=dir_hash_legacy(name,len,is_unsigned);
	else{
		for(size_t i=0;i<ARRAYLEN(state);i++){
			state[i]=ext_get_le32(dir->sb->raw_super+236+i*4U);
			seed|=state[i]!=0;
		}
		if(!seed){
			state[0]=0x67452301U,state[1]=0xefcdab89U;
			state[2]=0x98badcfeU,state[3]=0x10325476U;
		}
		for(size_t offset=0;offset<len;offset+=32U){
			*out=dir_hash_half_md4(state,name+offset,len-offset,is_unsigned);
		}
		if(!len)*out=dir_hash_half_md4(state,name,0,is_unsigned);
	}
	if(*out==0xfffffffeU)*out=0xfffffffcU;
	return 0;
}

static int dir_dx_select_entry(ext_node*dir,const uint8_t*raw,bool root,
	uint32_t hash,uint32_t*out){
	uint32_t count,offset=root?32U:8U,index=0;
	int r=dir_dx_header(dir,raw,root,&count);
	if(r)return r;
	if(!count)RET(EIO);
	for(uint32_t i=1;i<count;i++){
		uint32_t current=ext_get_le32(raw+offset+i*EXT_DX_ENTRY_SIZE);
		if(current>hash)break;
		index=i;
	}
	*out=ext_get_le32(raw+offset+index*EXT_DX_ENTRY_SIZE+4)&0x0fffffffU;
	return *out?0:EIO;
}

static int dir_dx_select_leaf(ext_node*dir,const uint8_t*name,size_t name_len,
	uint32_t*leaf){
	ext_super*sb=dir->sb;
	uint8_t*root=NULL,*node=NULL;
	uint32_t count=0,child=0,hash=0;
	int r;
	if(unlikely(!(root=malloc(sb->block_size))))RET(ENOMEM);
	if((r=dir_index_block(dir,0,root,NULL))!=0)goto done;
	if((r=dir_dx_header(dir,root,true,&count))!=0)goto done;
	if((r=dir_dx_name_hash(dir,name,name_len,root[28],&hash))!=0)goto done;
	if((r=dir_dx_select_entry(dir,root,true,hash,&child))!=0)goto done;
	if(root[30]){
		if(unlikely(!(node=malloc(sb->block_size)))){r=ENOMEM;goto done;}
		if((r=dir_index_block(dir,child,node,NULL))!=0)goto done;
		if((r=dir_dx_header(dir,node,false,&count))!=0)goto done;
		if((r=dir_dx_select_entry(dir,node,false,hash,&child))!=0)goto done;
	}
	*leaf=child;
	r=0;
done:
	free(node),free(root);
	return r;
}

static int dir_index_add(ext_node*dir,const void*name,size_t name_len,
	uint32_t ino,uint8_t type,ext_dirloc*out){
	ext_super*sb=dir->sb;
	uint8_t*raw=NULL;
	uint32_t leaf=0,usable,need,offset=0;
	uint64_t physical;
	int r;
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	usable=sb->block_size-dir_tail_size(sb);
	need=ext_dir_min_rec((unsigned)name_len);
	if((r=dir_dx_select_leaf(dir,name,name_len,&leaf))!=0){
		if(r==ENOTSUP)r=ENOSPC;
		goto done;
	}
	if((r=dir_block(dir,leaf,raw,&physical))!=0)goto done;
	while(offset<usable){
		ext_dirloc loc;
		if((r=dir_entry_parse(dir,raw,leaf,offset,&loc))!=0)goto done;
		if(unlikely(offset+loc.rec_len>usable)){r=EIO;goto done;}
		if(!loc.ino&&loc.rec_len>=need){
			dir_entry_fill(dir,raw+offset,loc.rec_len,name,name_len,ino,type);
			if((r=dir_block_write(dir,physical,raw))!=0)goto done;
			if(out){
				memzero(out,sizeof(*out));
				out->ino=ino,out->logical=leaf,out->offset=offset;
				out->rec_len=loc.rec_len,out->name_len=(uint8_t)name_len;
				out->file_type=type,strlcpy(out->name,name,sizeof(out->name));
			}
			r=0;
			goto done;
		}
		if(loc.ino){
			uint32_t min=ext_dir_min_rec(loc.name_len);
			uint32_t space=loc.rec_len-min;
			if(space>=need){
				ext_put_le16(raw+offset+4,dir_rec_encode(sb,min));
				dir_entry_fill(dir,raw+offset+min,space,name,name_len,ino,type);
				if((r=dir_block_write(dir,physical,raw))!=0)goto done;
				if(out){
					memzero(out,sizeof(*out));
					out->ino=ino,out->logical=leaf;
					out->offset=offset+min,out->rec_len=space;
					out->name_len=(uint8_t)name_len,out->file_type=type;
					strlcpy(out->name,name,sizeof(out->name));
				}
				r=0;
				goto done;
			}
		}
		offset+=loc.rec_len;
	}
	r=ENOSPC;
done:
	free(raw);
	return r;
}

static int dir_make_linear(ext_node*dir){
	ext_super*sb=dir?dir->sb:NULL;
	uint8_t*raw=NULL,*packed=NULL,*seen=NULL;
	uint64_t*physical=NULL,blocks;
	uint32_t*leaves=NULL,entries;
	size_t leaf_count=0,used=0,pos=0;
	uint32_t flags,usable,entry,off,last_off;
	int r=0;
	if(unlikely(!sb))RET(EINVAL);
	if(!(dir->flags&EXT_INDEX_FL))return 0;
	if(unlikely(dir->links==1))RET(ENOTSUP);
	blocks=(dir->size+sb->block_size-1)/sb->block_size;
	if(unlikely(!blocks||blocks>UINT32_MAX||blocks>sb->blocks_count||
		dir->size%sb->block_size))RET(EIO);
	usable=sb->block_size-dir_tail_size(sb);
	if(unlikely(!usable||blocks>UINT64_MAX/usable||
		blocks*usable>EXT_DIR_LINEARIZE_MAX_BYTES))RET(E2BIG);
	/* Linearization rewrites every directory block in one journal transaction. */
	if(unlikely(blocks>UINT64_MAX-1U||
		(r=ext_txn_preflight(sb,blocks+1U))!=0))return r;
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	if((r=dir_index_block(dir,0,raw,NULL))!=0)goto done;
	if((r=dir_dx_header(dir,raw,true,&entries))!=0)goto done;
	if(unlikely(!(packed=malloc((size_t)(blocks*usable)))||
		!(seen=zalloc((size_t)((blocks+7U)/8U)))||
		!(physical=malloc((size_t)blocks*sizeof(*physical))))){
		r=ENOMEM;
		goto done;
	}
	off=0;
	for(unsigned i=0;i<2;i++){
		ext_dirloc loc;
		if(unlikely(off>=sb->block_size)){r=EIO;goto done;}
		if((r=dir_entry_parse(dir,raw,0,off,&loc))!=0)goto done;
		bool dot=(i==0&&loc.name_len==1&&loc.name[0]=='.')||
			(i==1&&loc.name_len==2&&!memcmp(loc.name,"..",2));
		if(unlikely(!loc.ino||!dot)){r=EIO;goto done;}
		entry=ext_dir_min_rec(loc.name_len);
		if(unlikely(used+entry>(size_t)(blocks*usable))){r=EIO;goto done;}
		memzero(packed+used,entry);
		memcpy(packed+used,raw+off,8+loc.name_len);
		used+=entry,off+=loc.rec_len;
	}
	if((r=dir_dx_collect(dir,&leaves,&leaf_count))!=0)goto done;
	for(size_t i=0;i<leaf_count;i++){
		uint32_t leaf=leaves[i];
		if(unlikely(seen[leaf>>3]&(1U<<(leaf&7)))){r=EIO;goto done;}
		seen[leaf>>3]|=(uint8_t)(1U<<(leaf&7));
		if((r=dir_block(dir,leaf,raw,NULL))!=0)goto done;
		off=0;
		while(off<usable){
			ext_dirloc loc;
			if((r=dir_entry_parse(dir,raw,leaf,off,&loc))!=0)goto done;
			off+=loc.rec_len;
			if(!loc.ino)continue;
			if(loc.file_type==EXT_DIR_TAIL_TYPE&&!loc.name_len)continue;
			bool dot=(loc.name_len==1&&loc.name[0]=='.')||
				(loc.name_len==2&&!memcmp(loc.name,"..",2));
			if(dot)continue;
			entry=ext_dir_min_rec(loc.name_len);
			if(unlikely(used+entry>(size_t)(blocks*usable))){r=EIO;goto done;}
			memzero(packed+used,entry);
			memcpy(packed+used,raw+loc.offset,8+loc.name_len);
			used+=entry;
		}
	}
	for(uint32_t logical=0;logical<blocks;logical++){
		bool unwritten;
		if((r=ext_map_block(dir,logical,false,&physical[logical],&unwritten))!=0)
			goto done;
		if(unlikely(!physical[logical]||unwritten)){r=EIO;goto done;}
	}
	for(uint32_t logical=0;logical<blocks;logical++){
		memzero(raw,sb->block_size);
		off=0,last_off=0;
		while(pos<used&&off<usable){
			uint32_t name_len=sb->has_filetype?packed[pos+6]:
				ext_get_le16(packed+pos+6);
			entry=ext_dir_min_rec(name_len);
			if(unlikely(off+entry>usable))break;
			memcpy(raw+off,packed+pos,entry);
			ext_put_le16(raw+off+4,dir_rec_encode(sb,entry));
			last_off=off,off+=entry,pos+=entry;
		}
		if(off<usable){
			if(!off){
				memzero(raw,sb->block_size);
				ext_put_le16(raw+4,dir_rec_encode(sb,usable));
			}else ext_put_le16(raw+last_off+4,
				dir_rec_encode(sb,usable-last_off));
		}
		if((r=dir_block_write(dir,physical[logical],raw))!=0)goto done;
	}
	if(unlikely(pos!=used)){r=EIO;goto done;}
	flags=dir->flags;
	dir->flags&=~EXT_INDEX_FL;
	if(unlikely((r=ext_inode_sync(dir))!=0))dir->flags=flags;
	else dir->dir_version++;
done:
	free(physical);
	free(seen);
	free(packed);
	free(leaves);
	free(raw);
	return r;
}

bool ext_dir_link_inc_allowed(ext_node*dir){
	ext_super*sb=dir?dir->sb:NULL;
	if(!sb||!ext_node_is_dir(dir))return false;
	if(dir->links==1&&(dir->flags&EXT_INDEX_FL||
		(sb->ro_compat&EXT_RO_DIR_NLINK)))return true;
	if(dir->links==UINT16_MAX)return false;
	if(!(sb->ro_compat&EXT_RO_DIR_NLINK)&&dir->links>=EXT_LINK_MAX)return false;
	return true;
}

void ext_dir_link_inc(ext_node*dir){
	ext_super*sb=dir?dir->sb:NULL;
	if(!sb||!ext_node_is_dir(dir)||!dir->links)return;
	if(dir->links==1&&(dir->flags&EXT_INDEX_FL||
		(sb->ro_compat&EXT_RO_DIR_NLINK)))return;
	if(dir->links<UINT16_MAX)dir->links++;
	if((dir->flags&EXT_INDEX_FL)&&(dir->links>EXT_LINK_MAX||dir->links==2))
		dir->links=1;
}

void ext_dir_link_dec(ext_node*dir){
	if(ext_node_is_dir(dir)&&dir->links>2)dir->links--;
}

int ext_dir_check_mutable(ext_node*dir){
	if(unlikely(!dir||!ext_node_is_dir(dir)))RET(EINVAL);
	if(unlikely(ext_node_deep_extent(dir)))RET(ENOTSUP);
	if(unlikely((dir->flags&EXT_INDEX_FL)&&dir->links==1))RET(ENOTSUP);
	return 0;
}

int ext_dir_add(ext_node*dir,const char*name,uint32_t ino,uint8_t type,ext_dirloc*out){
	ext_super*sb=dir?dir->sb:NULL;
	uint8_t*raw;
	uint64_t blocks,physical;
	uint32_t logical,offset,need,min,space,usable;
	ext_dirloc loc,existing;
	uint8_t encrypted[255];
	const void*disk_name=name;
	size_t name_len;
	int r;
	if(unlikely(!sb||!ext_node_is_dir(dir)||!name||!name[0]||!ino))RET(EINVAL);
	if(unlikely(sb->read_only))RET(EROFS);
	if(unlikely((r=ext_dir_check_mutable(dir))!=0))RET(r);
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
	if(dir->flags&EXT_INDEX_FL){
		r=dir_index_add(dir,disk_name,name_len,ino,type,out);
		if(!r){
			dir->dir_version++;
			return 0;
		}
		if(r!=ENOSPC)return r;
	}
	if(unlikely((r=dir_make_linear(dir))!=0))return r;
	need=ext_dir_min_rec((unsigned)name_len);
	usable=sb->block_size-dir_tail_size(sb);
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	blocks=(dir->size+sb->block_size-1)/sb->block_size;
	for(logical=0;logical<blocks;logical++){
		if(unlikely((r=dir_block(dir,logical,raw,&physical))!=0))goto done;
		for(offset=0;offset<usable;offset+=loc.rec_len){
			if(unlikely((r=dir_entry_parse(dir,raw,logical,offset,&loc))!=0))goto done;
			if(unlikely(offset+loc.rec_len>usable)){r=EIO;goto done;}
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
	dir_entry_fill(dir,raw,usable,disk_name,name_len,ino,type);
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
	dir->dir_version++;
done:
	free(raw);
	return r;
}

static int dir_find_disk(ext_node*dir,const ext_dirloc*want,ext_dirloc*out){
	ext_super*sb=dir->sb;
	uint8_t*raw;
	uint64_t blocks,physical;
	uint32_t logical,offset,usable;
	ext_dirloc loc;
	int r;
	usable=sb->block_size-dir_tail_size(sb);
	blocks=(dir->size+sb->block_size-1)/sb->block_size;
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	for(logical=0;logical<blocks;logical++){
		if((r=dir_block(dir,logical,raw,&physical))!=0)goto done;
		for(offset=0;offset<usable;offset+=loc.rec_len){
			if((r=dir_entry_parse(dir,raw,logical,offset,&loc))!=0)goto done;
			if(unlikely(offset+loc.rec_len>usable)){r=EIO;goto done;}
			if(loc.ino==want->ino&&loc.name_len==want->name_len&&
				!memcmp(loc.name,want->name,loc.name_len)){
				*out=loc;
				r=0;
				goto done;
			}
		}
	}
	r=ENOENT;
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
	if(unlikely((r=ext_dir_check_mutable(dir))!=0))RET(r);
	if(unlikely((r=dir_make_linear(dir))!=0))RET(r);
	if(unlikely((r=dir_find_disk(dir,loc,&cur))!=0))RET(r);
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	r=dir_block(dir,cur.logical,raw,&physical);
	if(r)goto done;
	{
		uint32_t usable=sb->block_size-dir_tail_size(sb);
		bool found=false;
		ext_dirloc item;
		while(offset<usable){
			if(unlikely((r=dir_entry_parse(dir,raw,cur.logical,offset,&item))!=0))
				goto done;
			if(unlikely(offset+item.rec_len>usable)){r=EIO;goto done;}
			if(offset==cur.offset){found=true;break;}
			prev=offset,offset+=item.rec_len;
		}
		if(unlikely(!found||item.ino!=cur.ino)){
			r=ENOENT;
			goto done;
		}
		cur=item;
	}
	if(prev!=UINT32_MAX){
		uint32_t prev_rec=dir_rec_decode(sb,ext_get_le16(raw+prev+4));
		ext_put_le16(raw+prev+4,dir_rec_encode(sb,prev_rec+cur.rec_len));
	}else ext_put_le32(raw+offset,0);
	r=dir_block_write(dir,physical,raw);
	if(!r)dir->dir_version++;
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
	if(unlikely((r=ext_dir_check_mutable(dir))!=0))RET(r);
	if(unlikely((r=dir_make_linear(dir))!=0))RET(r);
	if(unlikely((r=dir_find_disk(dir,loc,&cur))!=0))RET(r);
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	r=dir_block(dir,cur.logical,raw,&physical);
	if(!r){
		ext_put_le32(raw+cur.offset,ino);
		if(sb->has_filetype)raw[cur.offset+7]=type;
		r=dir_block_write(dir,physical,raw);
		if(!r)dir->dir_version++;
	}
	free(raw);
	return r;
}

int ext_dir_empty(ext_node*dir){
	ext_dirloc loc;
	int r;
	if(unlikely(!dir||!ext_node_is_dir(dir)))RET(ENOTDIR);
	r=dir_scan(dir,NULL,0,&loc);
	if(!r)return ENOTEMPTY;
	return r==ENOENT?0:r;
}

int ext_dir_set_parent(ext_node*dir,uint32_t parent){
	ext_dirloc loc;
	int r=ext_dir_check_mutable(dir);
	if(r)return r;
	r=ext_dir_find(dir,"..",&loc);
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
	mutex_lock_uninterruptible(&sb->lock);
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

// refuse before anything is allocated, a late failure poisons the transaction
static int ext_check_owner(ext_super*sb,const file_perm*perm){
	if(perm->acl)return EOPNOTSUPP;
	if(ext_get_le32(sb->raw_super+72)&&(perm->uid>UINT16_MAX||perm->gid>UINT16_MAX))return EOVERFLOW;
	return 0;
}

static int ext_create_owner(ext_node*node,const file_perm*perm){
	uid_t uid=node->uid;
	gid_t gid=node->gid;
	node->uid=perm->uid;
	node->gid=perm->gid;
	// the inode was charged to the caller, a setgid parent hands it to another group
	int r=ext_quota_transfer(node,uid,gid);
	if(r){
		node->uid=uid,node->gid=gid;
		return r;
	}
	return ext_inode_sync(node);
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
	mutex_lock_uninterruptible(&sb->lock);
	if(unlikely(sb->read_only)){
		r=EROFS;
		goto done;
	}
	if(unlikely((r=ext_dir_check_mutable(dir))!=0))goto done;
	if(unlikely((r=ext_quota_check_ids(sb,dir->uid,dir->gid,
		dir->projid))!=0))goto done;
	if((dir->flags&EXT_ENCRYPT_FL)&&!fscrypt_keyring_contains(&sb->keys,dir->crypt.policy.key_reference)){
		r=ENOKEY;
		goto done;
	}
	if(unlikely(sb->free_inodes<1||sb->free_blocks==0)){
		r=ENOSPC;
		goto done;
	}
	if(unlikely((r=ext_check_owner(sb,perm))!=0))goto done;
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
	ext_inode_times_touch(dir,true,true);
	if(unlikely((r=ext_inode_sync(dir))!=0))goto rollback;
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
	mutex_lock_uninterruptible(&sb->lock);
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
	mutex_lock_uninterruptible(&sb->lock);
	if(unlikely(sb->read_only)){
		r=EROFS;
		goto done;
	}
	if(unlikely((r=ext_dir_check_mutable(dir))!=0))goto done;
	if(unlikely((r=ext_quota_check_ids(sb,dir->uid,dir->gid,
		dir->projid))!=0))goto done;
	if((dir->flags&EXT_ENCRYPT_FL)&&!fscrypt_keyring_contains(&sb->keys,dir->crypt.policy.key_reference)){
		r=ENOKEY;
		goto done;
	}
	if(unlikely(sb->free_inodes<1||sb->free_blocks==0)){
		r=ENOSPC;
		goto done;
	}
	if(unlikely((r=ext_check_owner(sb,perm))!=0))goto done;
	if(unlikely((r=ext_txn_begin(sb))!=0))goto done;
	tx=true;
	r=ext_dir_find(dir,name,&found);
	if(!r){
		r=EEXIST;
		goto done;
	}
	if(unlikely(r!=ENOENT))goto done;
	if(unlikely(directory&&!ext_dir_link_inc_allowed(dir))){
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
	if(directory)ext_dir_link_inc(dir);
	ext_inode_times_touch(dir,true,true);
	if(unlikely((r=ext_inode_sync(dir))!=0))goto rollback;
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
