/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ext block allocation, classic indirect blocks, extents and regular files.
 */

#include"../ext4.h"

static uint64_t ext_group_first(ext_super*sb,uint32_t group){
	return (uint64_t)sb->first_data_block+(uint64_t)group*sb->blocks_per_group;
}

static bool ext_metadata_block(ext_super*sb,uint64_t block){
	uint64_t rel,tables;
	uint32_t first_group,g;
	if(ext_fixed_metadata_block(sb,block))return true;
	tables=((uint64_t)sb->inodes_per_group*sb->inode_size+sb->block_size-1)/
		sb->block_size;
	first_group=0;
	if(!(sb->incompat&EXT_INCOMPAT_FLEX_BG)){
		rel=block-sb->first_data_block;
		first_group=(uint32_t)(rel/sb->blocks_per_group);
	}
	for(g=first_group;g<sb->group_count;g++){
		ext_group*x=&sb->groups[g];
		if(block==x->block_bitmap||block==x->inode_bitmap)return true;
		if(block>=x->inode_table&&block-x->inode_table<tables)return true;
		if(!(sb->incompat&EXT_INCOMPAT_FLEX_BG))break;
	}
	return false;
}

bool ext_data_block(ext_super*sb,uint64_t block){
	return block>=sb->first_data_block&&block<sb->blocks_count&&
		!ext_metadata_block(sb,block);
}

static int ext_bitmap_change(ext_super*sb,uint64_t bitmap,uint32_t bit,bool set){
	uint8_t*raw;
	int r;
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	r=ext_block_read(sb,bitmap,raw);
	if(!r){
		if(set)raw[bit>>3]|=(uint8_t)(1U<<(bit&7));
		else raw[bit>>3]&=(uint8_t)~(1U<<(bit&7));
		r=ext_block_write(sb,bitmap,raw);
	}
	free(raw);
	return r;
}

static int block_alloc(ext_super*sb,uint64_t*block,ext_node*node,
	uint32_t logical,fscrypt_inode_info*key){
	uint8_t*bitmap,*zero;
	uint64_t first,b;
	uint32_t g,bit,valid;
	int r=ENOSPC;
	if(unlikely(!sb||!block||sb->read_only))RET(sb&&sb->read_only?EROFS:EINVAL);
	if(unlikely(!(bitmap=malloc(sb->block_size))))RET(ENOMEM);
	if(unlikely(!(zero=zalloc(sb->block_size)))){
		free(bitmap);
		RET(ENOMEM);
	}
	if(key&&(r=ext_crypt_block(node,key,logical,zero,true)))goto done;
	for(g=0;g<sb->group_count;g++){
		if(!sb->groups[g].free_blocks)continue;
		first=ext_group_first(sb,g);
		valid=(uint32_t)MIN((uint64_t)sb->blocks_per_group,sb->blocks_count-first);
		if(unlikely((r=ext_block_read(sb,sb->groups[g].block_bitmap,bitmap))!=0))goto done;
		for(bit=0;bit<valid;bit++){
			if(bitmap[bit>>3]&(1U<<(bit&7)))continue;
			b=first+bit;
			if(unlikely(!b||ext_metadata_block(sb,b))){
				r=EIO;
				sb->read_only=true;
				goto done;
			}
			bitmap[bit>>3]|=(uint8_t)(1U<<(bit&7));
			if(unlikely((r=ext_bitmap_store(sb,sb->groups[g].block_bitmap,bitmap))!=0))goto done;
			if(unlikely((r=ext_raw_write(sb,b*sb->block_size,zero,sb->block_size))!=0)){
				ext_bitmap_change(sb,sb->groups[g].block_bitmap,bit,false);
				goto done;
			}
			sb->groups[g].free_blocks--,sb->free_blocks--;
			if(unlikely((r=ext_group_sync(sb,g))!=0)||unlikely((r=ext_super_sync(sb,false))!=0))goto done;
			*block=b,r=0;
			goto done;
		}
		r=EIO,sb->read_only=true;
		goto done;
	}
done:
	free(zero),free(bitmap);
	return r;
}

int ext_block_alloc(ext_super*sb,uint64_t*block){
	return block_alloc(sb,block,NULL,0,NULL);
}

int ext_block_free(ext_super*sb,uint64_t block){
	uint8_t*bitmap;
	uint64_t rel;
	uint32_t group,bit;
	int r;
	if(unlikely(!sb||sb->read_only||block<sb->first_data_block||block>=sb->blocks_count))RET(sb&&sb->read_only?EROFS:EINVAL);
	if(unlikely(ext_metadata_block(sb,block)))RET(EIO);
	/* Commit the detached inode or indirect pointer before advertising reuse. */
	if((r=ext_flush_media(sb)))return r;
	rel=block-sb->first_data_block;
	group=(uint32_t)(rel/sb->blocks_per_group);
	bit=(uint32_t)(rel%sb->blocks_per_group);
	if(unlikely(group>=sb->group_count))RET(EIO);
	if(unlikely(!(bitmap=malloc(sb->block_size))))RET(ENOMEM);
	r=ext_block_read(sb,sb->groups[group].block_bitmap,bitmap);
	if(!r){
		if(unlikely(!(bitmap[bit>>3]&(1U<<(bit&7)))))r=EIO,sb->read_only=true;
		else{
			bitmap[bit>>3]&=(uint8_t)~(1U<<(bit&7));
			r=ext_block_write(sb,sb->groups[group].block_bitmap,bitmap);
		}
	}
	free(bitmap);
	if(r)RET(r);
	sb->groups[group].free_blocks++,sb->free_blocks++;
	if(unlikely((r=ext_group_sync(sb,group))!=0))RET(r);
	return ext_super_sync(sb,false);
}

static void node_add_sector(ext_node*node){
	node->sectors+=node->sb->block_size/512U;
}

void ext_node_del_sector(ext_node*node){
	uint64_t n=node->sb->block_size/512U;
	if(node->sectors>=n)node->sectors-=n;
	else node->sectors=0;
}

static int classic_indices(ext_super*sb,uint32_t logical,unsigned*root,uint32_t idx[3],unsigned*depth){
	uint64_t per=sb->block_size/4U,n=logical;
	if(n<EXT_NDIR_BLOCKS){
		*root=(unsigned)n,*depth=0;
		return 0;
	}
	n-=EXT_NDIR_BLOCKS;
	if(n<per){
		*root=EXT_IND_BLOCK,*depth=1,idx[0]=(uint32_t)n;
		return 0;
	}
	n-=per;
	if(n<per*per){
		*root=EXT_DIND_BLOCK,*depth=2;
		idx[0]=(uint32_t)(n/per),idx[1]=(uint32_t)(n%per);
		return 0;
	}
	n-=per*per;
	if(per&&n<per*per*per){
		*root=EXT_TIND_BLOCK,*depth=3;
		idx[0]=(uint32_t)(n/(per*per));
		idx[1]=(uint32_t)((n/per)%per),idx[2]=(uint32_t)(n%per);
		return 0;
	}
	RET(EFBIG);
}

static int classic_map(ext_node*node,uint32_t logical,bool create,fscrypt_inode_info*key,uint64_t*out){
	ext_super*sb=node->sb;
	uint32_t idx[3],next;
	uint64_t cur,new_block;
	uint8_t*raw=NULL;
	unsigned root=0,depth=0,level;
	int r;
	if(unlikely((r=classic_indices(sb,logical,&root,idx,&depth))!=0))RET(r);
	if(!depth){
		cur=node->block[root];
		if(unlikely(cur&&!ext_data_block(sb,cur)))RET(EIO);
		if(!cur&&create){
			if((r=block_alloc(sb,&cur,node,logical,key)))return r;
			if(unlikely(cur>UINT32_MAX)){
				ext_block_free(sb,cur);
				RET(EFBIG);
			}
			node->block[root]=(uint32_t)cur,node_add_sector(node);
			if(unlikely((r=ext_inode_sync(node))!=0))RET(r);
		}
		*out=cur;
		return 0;
	}
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	cur=node->block[root];
	if(unlikely(cur&&!ext_data_block(sb,cur))){
		r=EIO;
		goto out;
	}
	if(!cur&&create){
		if(unlikely((r=ext_block_alloc(sb,&cur))!=0))goto out;
		if(unlikely(cur>UINT32_MAX)){
			ext_block_free(sb,cur);
			r=EFBIG;
			goto out;
		}
		node->block[root]=(uint32_t)cur,node_add_sector(node);
		if(unlikely((r=ext_inode_sync(node))!=0))goto out;
	}
	if(!cur){
		*out=0;
		r=0;
		goto out;
	}
	for(level=0;level<depth;level++){
		if(unlikely(!ext_data_block(sb,cur)||(r=ext_block_read(sb,cur,raw))!=0)){
			if(!ext_data_block(sb,cur))r=EIO;
			goto out;
		}
		next=ext_get_le32(raw+idx[level]*4U);
		if(unlikely(next&&!ext_data_block(sb,next))){
			r=EIO;
			goto out;
		}
		if(level+1==depth){
			if(!next&&create){
				if((r=block_alloc(sb,&new_block,node,logical,key)))goto out;
				if(unlikely(new_block>UINT32_MAX)){
					ext_block_free(sb,new_block);r=EFBIG;goto out;
				}
				ext_put_le32(raw+idx[level]*4U,(uint32_t)new_block);
				if(unlikely((r=ext_block_write(sb,cur,raw))!=0)){
					ext_block_free(sb,new_block);goto out;
				}
				next=(uint32_t)new_block,node_add_sector(node);
				if(unlikely((r=ext_inode_sync(node))!=0))goto out;
			}
			*out=next,r=0;
			goto out;
		}
		if(!next&&create){
			if(unlikely((r=ext_block_alloc(sb,&new_block))!=0))goto out;
			if(unlikely(new_block>UINT32_MAX)){
				ext_block_free(sb,new_block);r=EFBIG;goto out;
			}
			ext_put_le32(raw+idx[level]*4U,(uint32_t)new_block);
			if(unlikely((r=ext_block_write(sb,cur,raw))!=0)){
				ext_block_free(sb,new_block);goto out;
			}
			next=(uint32_t)new_block,node_add_sector(node);
			if(unlikely((r=ext_inode_sync(node))!=0))goto out;
		}
		if(!next){
			*out=0,r=0;
			goto out;
		}
		cur=next;
	}
	r=EIO;
out:
	free(raw);
	return r;
}

int ext_extent_header(const uint8_t*raw,size_t bytes,unsigned expected,uint16_t*entries,uint16_t*depth){
	uint16_t max;
	if(unlikely(bytes<12||ext_get_le16(raw)!=EXT_EXT_MAGIC))RET(EIO);
	*entries=ext_get_le16(raw+2),max=ext_get_le16(raw+4),*depth=ext_get_le16(raw+6);
	if(unlikely(*depth>EXT_MAX_EXTENT_DEPTH||*depth!=expected||!max||max>(bytes-12)/12||*entries>max||(*depth&&!*entries)))RET(EIO);
	return 0;
}

void ext_extent_root_load(ext_node*node,uint8_t raw[60]){
	unsigned i;
	for(i=0;i<EXT_N_BLOCKS;i++)ext_put_le32(raw+i*4,node->block[i]);
}

void ext_extent_root_store(ext_node*node,const uint8_t raw[60]){
	unsigned i;
	for(i=0;i<EXT_N_BLOCKS;i++)node->block[i]=ext_get_le32(raw+i*4);
}

static int extent_lookup(ext_node*node,uint32_t logical,uint64_t*out,bool*unwritten){
	ext_super*sb=node->sb;
	uint8_t root[60],*raw=root,*allocated=NULL;
	uint16_t entries,depth,cur_depth,i;
	uint32_t key,last=0;
	uint64_t child=0,start;
	int r;
		ext_extent_root_load(node,root);
	depth=ext_get_le16(root+6),cur_depth=depth;
	for(;;){
		r=ext_extent_header(raw,raw==root?sizeof(root):sb->block_size,cur_depth,&entries,&depth);
		if(unlikely(r!=0))goto out;
		if(!cur_depth){
			for(i=0;i<entries;i++){
				const uint8_t*ex=raw+12+i*12;
				uint32_t first=ext_get_le32(ex);
				uint16_t encoded=ext_get_le16(ex+4);
				uint32_t len=encoded>0x8000U?encoded-0x8000U:encoded;
				if(unlikely(!len||(i&&first<last))){
					r=EIO;
					goto out;
				}
				last=first+len;
				if(unlikely(last<first)){
					r=EIO;
					goto out;
				}
				if(logical<first||logical>=last)continue;
				start=((uint64_t)ext_get_le16(ex+6)<<32)|ext_get_le32(ex+8);
				if(
					unlikely(
						start>=sb->blocks_count||logical-first>=sb->blocks_count-start||
						!ext_data_block(sb,start+(logical-first))
					)
				){
					r=EIO;
					goto out;
				}
				*out=start+(logical-first);
				*unwritten=encoded>0x8000U;
				r=0;goto out;
			}
			*out=0,*unwritten=false,r=0;goto out;
		}
		child=0,last=0;
		for(i=0;i<entries;i++){
			const uint8_t*ix=raw+12+i*12;
			key=ext_get_le32(ix);
			if(unlikely(i&&key<=last)){
				r=EIO;
				goto out;
			}
			last=key;
			if(key>logical)break;
			child=((uint64_t)ext_get_le16(ix+8)<<32)|ext_get_le32(ix+4);
		}
		if(!child){
			*out=0,*unwritten=false,r=0;
			goto out;
		}
		if(unlikely(!ext_data_block(sb,child))){
			r=EIO;
			goto out;
		}
		if(!allocated&&unlikely(!(allocated=malloc(sb->block_size)))){
			r=ENOMEM;
			goto out;
		}
		if(unlikely((r=ext_block_read(sb,child,allocated))!=0))goto out;
		raw=allocated,cur_depth--;
	}
out:
	free(allocated);
	return r;
}

static int extent_insert_root(ext_node*node,uint32_t logical,uint64_t physical){
	uint8_t raw[60],entry[12];
	uint16_t entries,depth,max,i,pos;
	uint32_t first,prev_first,prev_len;
	uint64_t prev_phys;
	int r;
	if(unlikely(physical>0xffffffffffffULL))RET(EFBIG);
	ext_extent_root_load(node,raw);
	if(unlikely((r=ext_extent_header(raw,sizeof(raw),0,&entries,&depth))!=0))RET(r);
	max=ext_get_le16(raw+4),pos=entries;
	for(i=0;i<entries;i++){
		first=ext_get_le32(raw+12+i*12);
		if(first>=logical){
			pos=i;
			break;
		}
	}
	if(pos>0){
		uint8_t*prev=raw+12+(pos-1)*12;
		prev_first=ext_get_le32(prev);
		prev_len=ext_get_le16(prev+4);
		prev_phys=((uint64_t)ext_get_le16(prev+6)<<32)|ext_get_le32(prev+8);
		if(prev_len&&prev_len<0x8000U&&prev_first+prev_len==logical&&prev_phys+prev_len==physical){
			ext_put_le16(prev+4,(uint16_t)(prev_len+1));
			ext_extent_root_store(node,raw);
			return ext_inode_sync(node);
		}
	}
	if(unlikely(entries>=max))RET(ENOTSUP);
	memzero(entry,sizeof(entry));
	ext_put_le32(entry,logical),ext_put_le16(entry+4,1);
	ext_put_le16(entry+6,(uint16_t)(physical>>32));
	ext_put_le32(entry+8,(uint32_t)physical);
	memmove(raw+12+(pos+1)*12,raw+12+pos*12,(entries-pos)*12);
	memcpy(raw+12+pos*12,entry,sizeof(entry));
	ext_put_le16(raw+2,(uint16_t)(entries+1));
	ext_extent_root_store(node,raw);
	return ext_inode_sync(node);
}

static int extent_map(ext_node*node,uint32_t logical,bool create,fscrypt_inode_info*key,
	uint64_t*out,bool*unwritten){
	uint8_t root[60];
	uint64_t block;
	int r;
	if(unlikely((r=extent_lookup(node,logical,out,unwritten))!=0))RET(r);
	if(*out||!create)return 0;
	ext_extent_root_load(node,root);
	if(unlikely(ext_get_le16(root+6)!=0))RET(ENOTSUP);
	if((r=block_alloc(node->sb,&block,node,logical,key)))return r;
	node_add_sector(node);
	if(unlikely((r=extent_insert_root(node,logical,block))!=0)){
		ext_node_del_sector(node),ext_block_free(node->sb,block);
		RET(r);
	}
	*out=block,*unwritten=false;
	return 0;
}

static int map_block(ext_node*node,uint32_t logical,bool create,fscrypt_inode_info*key,
	uint64_t*physical,bool*unwritten){
	int r;
	if(unlikely(!node||!physical||!unwritten))RET(EINVAL);
	if(node->flags&EXT_EXTENTS_FL)
		r=extent_map(node,logical,create,key,physical,unwritten);
	else *unwritten=false,r=classic_map(node,logical,create,key,physical);
	if(!r&&create&&*physical&&node->map_blocks<(uint64_t)logical+1)
		node->map_blocks=(uint64_t)logical+1;
	return r;
}

int ext_map_block(ext_node*node,uint32_t logical,bool create,uint64_t*physical,bool*unwritten){
	return map_block(node,logical,create,NULL,physical,unwritten);
}

int ext_map_file_block(ext_node*node,uint32_t logical,fscrypt_inode_info*key,
	uint64_t*physical,bool*unwritten){
	if((node->flags&EXT_ENCRYPT_FL)&&!key)return ENOKEY;
	return map_block(node,logical,true,key,physical,unwritten);
}

int ext_classic_clear_one(ext_node*node,uint32_t logical){
	ext_super*sb=node->sb;
	uint32_t idx[3],next;
	uint64_t cur,target;
	uint8_t*raw=NULL;
	unsigned root=0,depth=0,level;
	int r;
	if(unlikely((r=classic_indices(sb,logical,&root,idx,&depth))!=0))RET(r);
	if(!depth){
		target=node->block[root];
		if(!target)return 0;
		if(unlikely(!ext_data_block(sb,target)))RET(EIO);
		node->block[root]=0;
		if(unlikely((r=ext_inode_sync(node))!=0)){
			node->block[root]=(uint32_t)target;
			RET(r);
		}
		if(unlikely((r=ext_block_free(sb,target))!=0))RET(r);
		ext_node_del_sector(node);
		return 0;
	}
	cur=node->block[root];
	if(!cur)return 0;
	if(unlikely(!ext_data_block(sb,cur)))RET(EIO);
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	for(level=0;level<depth;level++){
		if(unlikely(!ext_data_block(sb,cur))){
			r=EIO;
			goto out;
		}
		if(unlikely((r=ext_block_read(sb,cur,raw))!=0))goto out;
		next=ext_get_le32(raw+idx[level]*4U);
		if(!next){
			r=0;
			goto out;
		}
		if(unlikely(!ext_data_block(sb,next))){
			r=EIO;
			goto out;
		}
		if(level+1<depth){
			cur=next;
			continue;
		}
		target=next;
		ext_put_le32(raw+idx[level]*4U,0);
		if(unlikely((r=ext_block_write(sb,cur,raw))!=0))goto out;
		if(unlikely((r=ext_block_free(sb,target))!=0))goto out;
		ext_node_del_sector(node),r=0;
	}
out:
	free(raw);
	return r;
}
