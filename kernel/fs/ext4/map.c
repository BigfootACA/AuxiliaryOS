/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ext block allocation, classic indirect blocks, extents and regular files.
 */

#include"ext4.h"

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

static bool ext_data_block(ext_super*sb,uint64_t block){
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

int ext_block_alloc(ext_super*sb,uint64_t*block){
	uint8_t*bitmap,*zero;
	uint64_t first,b;
	uint32_t g,bit,valid;
	int r=ENOSPC;
	if(unlikely(!sb||!block||sb->read_only))RET(sb&&sb->read_only?EROFS:EINVAL);
	if(unlikely(!(bitmap=malloc(sb->block_size))))RET(ENOMEM);
	if(unlikely(!(zero=zalloc(sb->block_size)))){free(bitmap);RET(ENOMEM);}
	for(g=0;g<sb->group_count;g++){
		if(!sb->groups[g].free_blocks)continue;
		first=ext_group_first(sb,g);
		valid=(uint32_t)MIN((uint64_t)sb->blocks_per_group,sb->blocks_count-first);
		if(unlikely((r=ext_block_read(sb,sb->groups[g].block_bitmap,bitmap))!=0))goto done;
		for(bit=0;bit<valid;bit++){
			if(bitmap[bit>>3]&(1U<<(bit&7)))continue;
			b=first+bit;
			if(unlikely(!b||ext_metadata_block(sb,b))){r=EIO;sb->read_only=true;goto done;}
			bitmap[bit>>3]|=(uint8_t)(1U<<(bit&7));
			if(unlikely((r=ext_block_write(sb,sb->groups[g].block_bitmap,bitmap))!=0))goto done;
			if(unlikely((r=ext_block_write(sb,b,zero))!=0)){
				ext_bitmap_change(sb,sb->groups[g].block_bitmap,bit,false);
				goto done;
			}
			sb->groups[g].free_blocks--,sb->free_blocks--;
			if(unlikely((r=ext_group_sync(sb,g))!=0)||
			   unlikely((r=ext_super_sync(sb,false))!=0))goto done;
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

int ext_block_free(ext_super*sb,uint64_t block){
	uint8_t*bitmap;
	uint64_t rel;
	uint32_t group,bit;
	int r;
	if(unlikely(!sb||sb->read_only||block<sb->first_data_block||
		block>=sb->blocks_count))RET(sb&&sb->read_only?EROFS:EINVAL);
	if(unlikely(ext_metadata_block(sb,block)))RET(EIO);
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

static void node_del_sector(ext_node*node){
	uint64_t n=node->sb->block_size/512U;
	if(node->sectors>=n)node->sectors-=n;
	else node->sectors=0;
}

static int classic_indices(ext_super*sb,uint32_t logical,unsigned*root,
	uint32_t idx[3],unsigned*depth){
	uint64_t per=sb->block_size/4U,n=logical;
	if(n<EXT_NDIR_BLOCKS){*root=(unsigned)n,*depth=0;return 0;}
	n-=EXT_NDIR_BLOCKS;
	if(n<per){*root=EXT_IND_BLOCK,*depth=1,idx[0]=(uint32_t)n;return 0;}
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

static int classic_map(ext_node*node,uint32_t logical,bool create,uint64_t*out){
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
			if(unlikely((r=ext_block_alloc(sb,&cur))!=0))RET(r);
			if(unlikely(cur>UINT32_MAX)){ext_block_free(sb,cur);RET(EFBIG);}
			node->block[root]=(uint32_t)cur,node_add_sector(node);
			if(unlikely((r=ext_inode_sync(node))!=0))RET(r);
		}
		*out=cur;
		return 0;
	}
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	cur=node->block[root];
	if(unlikely(cur&&!ext_data_block(sb,cur))){r=EIO;goto out;}
	if(!cur&&create){
		if(unlikely((r=ext_block_alloc(sb,&cur))!=0))goto out;
		if(unlikely(cur>UINT32_MAX)){ext_block_free(sb,cur);r=EFBIG;goto out;}
		node->block[root]=(uint32_t)cur,node_add_sector(node);
		if(unlikely((r=ext_inode_sync(node))!=0))goto out;
	}
	if(!cur){*out=0;r=0;goto out;}
	for(level=0;level<depth;level++){
		if(unlikely(!ext_data_block(sb,cur)||(r=ext_block_read(sb,cur,raw))!=0)){
			if(!ext_data_block(sb,cur))r=EIO;
			goto out;
		}
		next=ext_get_le32(raw+idx[level]*4U);
		if(unlikely(next&&!ext_data_block(sb,next))){r=EIO;goto out;}
		if(level+1==depth){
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
		if(!next){*out=0,r=0;goto out;}
		cur=next;
	}
	r=EIO;
out:
	free(raw);
	return r;
}

static int extent_header(const uint8_t*raw,size_t bytes,unsigned expected,
	uint16_t*entries,uint16_t*depth){
	uint16_t max;
	if(unlikely(bytes<12||ext_get_le16(raw)!=EXT_EXT_MAGIC))RET(EIO);
	*entries=ext_get_le16(raw+2),max=ext_get_le16(raw+4),*depth=ext_get_le16(raw+6);
	if(unlikely(*depth>EXT_MAX_EXTENT_DEPTH||*depth!=expected||!max||
		max>(bytes-12)/12||*entries>max||(*depth&&!*entries)))RET(EIO);
	return 0;
}

static void extent_root_load(ext_node*node,uint8_t raw[60]){
	unsigned i;
	for(i=0;i<EXT_N_BLOCKS;i++)ext_put_le32(raw+i*4,node->block[i]);
}

static void extent_root_store(ext_node*node,const uint8_t raw[60]){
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
	extent_root_load(node,root);
	depth=ext_get_le16(root+6),cur_depth=depth;
	for(;;){
		if(unlikely((r=extent_header(raw,raw==root?sizeof(root):sb->block_size,
			cur_depth,&entries,&depth))!=0))goto out;
		if(!cur_depth){
			for(i=0;i<entries;i++){
				const uint8_t*ex=raw+12+i*12;
				uint32_t first=ext_get_le32(ex);
				uint16_t encoded=ext_get_le16(ex+4);
				uint32_t len=encoded>0x8000U?encoded-0x8000U:encoded;
				if(unlikely(!len||(i&&first<last))) {r=EIO;goto out;}
				last=first+len;
				if(unlikely(last<first)){r=EIO;goto out;}
				if(logical<first||logical>=last)continue;
				start=((uint64_t)ext_get_le16(ex+6)<<32)|ext_get_le32(ex+8);
				if(unlikely(start>=sb->blocks_count||logical-first>=sb->blocks_count-start||
				   !ext_data_block(sb,start+(logical-first)))){
					r=EIO;goto out;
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
			if(unlikely(i&&key<=last)){r=EIO;goto out;}
			last=key;
			if(key>logical)break;
			child=((uint64_t)ext_get_le16(ix+8)<<32)|ext_get_le32(ix+4);
		}
		if(!child){*out=0,*unwritten=false,r=0;goto out;}
		if(unlikely(!ext_data_block(sb,child))){r=EIO;goto out;}
		if(!allocated&&unlikely(!(allocated=malloc(sb->block_size)))){r=ENOMEM;goto out;}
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
	extent_root_load(node,raw);
	if(unlikely((r=extent_header(raw,sizeof(raw),0,&entries,&depth))!=0))RET(r);
	max=ext_get_le16(raw+4),pos=entries;
	for(i=0;i<entries;i++){
		first=ext_get_le32(raw+12+i*12);
		if(first>=logical){pos=i;break;}
	}
	if(pos>0){
		uint8_t*prev=raw+12+(pos-1)*12;
		prev_first=ext_get_le32(prev);
		prev_len=ext_get_le16(prev+4);
		prev_phys=((uint64_t)ext_get_le16(prev+6)<<32)|ext_get_le32(prev+8);
		if(prev_len&&prev_len<0x8000U&&prev_first+prev_len==logical&&
		   prev_phys+prev_len==physical){
			ext_put_le16(prev+4,(uint16_t)(prev_len+1));
			extent_root_store(node,raw);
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
	extent_root_store(node,raw);
	return ext_inode_sync(node);
}

static int extent_map(ext_node*node,uint32_t logical,bool create,uint64_t*out,
	bool*unwritten){
	uint8_t root[60];
	uint64_t block;
	int r;
	if(unlikely((r=extent_lookup(node,logical,out,unwritten))!=0))RET(r);
	if(*out||!create)return 0;
	extent_root_load(node,root);
	if(unlikely(ext_get_le16(root+6)!=0))RET(ENOTSUP);
	if(unlikely((r=ext_block_alloc(node->sb,&block))!=0))RET(r);
	node_add_sector(node);
	if(unlikely((r=extent_insert_root(node,logical,block))!=0)){
		node_del_sector(node),ext_block_free(node->sb,block);
		RET(r);
	}
	*out=block,*unwritten=false;
	return 0;
}

int ext_map_block(ext_node*node,uint32_t logical,bool create,uint64_t*physical,
	bool*unwritten){
	int r;
	if(unlikely(!node||!physical||!unwritten))RET(EINVAL);
	if(node->flags&EXT_EXTENTS_FL)
		r=extent_map(node,logical,create,physical,unwritten);
	else *unwritten=false,r=classic_map(node,logical,create,physical);
	if(!r&&create&&*physical&&node->map_blocks<(uint64_t)logical+1)
		node->map_blocks=(uint64_t)logical+1;
	return r;
}

static int classic_clear_one(ext_node*node,uint32_t logical){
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
		if(unlikely((r=ext_inode_sync(node))!=0)){node->block[root]=(uint32_t)target;RET(r);}
		if(unlikely((r=ext_block_free(sb,target))!=0))RET(r);
		node_del_sector(node);
		return 0;
	}
	cur=node->block[root];
	if(!cur)return 0;
	if(unlikely(!ext_data_block(sb,cur)))RET(EIO);
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	for(level=0;level<depth;level++){
		if(unlikely(!ext_data_block(sb,cur))){r=EIO;goto out;}
		if(unlikely((r=ext_block_read(sb,cur,raw))!=0))goto out;
		next=ext_get_le32(raw+idx[level]*4U);
		if(!next){r=0;goto out;}
		if(unlikely(!ext_data_block(sb,next))){r=EIO;goto out;}
		if(level+1<depth){cur=next;continue;}
		target=next;
		ext_put_le32(raw+idx[level]*4U,0);
		if(unlikely((r=ext_block_write(sb,cur,raw))!=0))goto out;
		if(unlikely((r=ext_block_free(sb,target))!=0))goto out;
		node_del_sector(node),r=0;
	}
out:
	free(raw);
	return r;
}

static int classic_free_tree(ext_node*node,uint64_t block,unsigned depth){
	ext_super*sb=node->sb;
	uint8_t*raw;
	uint32_t i,n=sb->block_size/4U;
	uint64_t child;
	int first=0,r;
	if(!block)return 0;
	if(unlikely(!ext_data_block(sb,block)))RET(EIO);
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	if(unlikely((r=ext_block_read(sb,block,raw))!=0)){free(raw);RET(r);}
	for(i=0;i<n;i++){
		child=ext_get_le32(raw+i*4U);
		if(!child)continue;
		if(unlikely(!ext_data_block(sb,child))){if(!first)first=EIO;continue;}
		r=depth==1?ext_block_free(sb,child):classic_free_tree(node,child,depth-1);
		if(r&&!first)first=r;
		else if(!r&&depth==1)node_del_sector(node);
	}
	free(raw);
	r=ext_block_free(sb,block);
	if(r&&!first)first=r;
	else if(!r)node_del_sector(node);
	return first;
}

static int classic_drop_all(ext_node*node){
	uint32_t saved[EXT_N_BLOCKS];
	unsigned i;
	int first=0,r,sync_r;
	memcpy(saved,node->block,sizeof(saved));
	memzero(node->block,sizeof(node->block));
	/* Detach every tree before releasing storage; failures then only leak. */
	if(unlikely((r=ext_inode_sync(node))!=0)){
		memcpy(node->block,saved,sizeof(saved));
		return r;
	}
	for(i=0;i<EXT_NDIR_BLOCKS;i++)if(saved[i]){
		r=ext_block_free(node->sb,saved[i]);
		if(r&&!first)first=r;
		else if(!r)node_del_sector(node);
	}
	for(i=1;i<=3;i++)if(saved[EXT_IND_BLOCK+i-1]){
		r=classic_free_tree(node,saved[EXT_IND_BLOCK+i-1],i);
		if(r&&!first)first=r;
	}
	sync_r=ext_inode_sync(node);
	if(!first)first=sync_r;
	return first;
}

static int extent_free_node(ext_node*node,const uint8_t*raw,size_t bytes,
	unsigned expected,bool free_children){
	uint16_t entries,depth,i;
	uint64_t block,start;
	uint32_t len,j;
	uint8_t*child=NULL;
	int first=0,r;
	if(unlikely((r=extent_header(raw,bytes,expected,&entries,&depth))!=0))RET(r);
	if(!depth){
		for(i=0;i<entries;i++){
			const uint8_t*ex=raw+12+i*12;
			len=ext_get_le16(ex+4);
			if(len>0x8000U)len-=0x8000U;
			start=((uint64_t)ext_get_le16(ex+6)<<32)|ext_get_le32(ex+8);
			for(j=0;j<len;j++){
				if(unlikely(!ext_data_block(node->sb,start+j))){
					if(!first)first=EIO;
					continue;
				}
				r=ext_block_free(node->sb,start+j);
				if(r&&!first)first=r;
				else if(!r)node_del_sector(node);
			}
		}
		return first;
	}
	if(unlikely(!(child=malloc(node->sb->block_size))))RET(ENOMEM);
	for(i=0;i<entries;i++){
		const uint8_t*ix=raw+12+i*12;
		block=((uint64_t)ext_get_le16(ix+8)<<32)|ext_get_le32(ix+4);
		if(unlikely(!ext_data_block(node->sb,block))){
			if(!first)first=EIO;
			continue;
		}
		if(unlikely((r=ext_block_read(node->sb,block,child))!=0)){
			if(!first)first=r;
			continue;
		}
		r=extent_free_node(node,child,node->sb->block_size,expected-1,true);
		if(r&&!first)first=r;
		if(free_children){
			r=ext_block_free(node->sb,block);
			if(r&&!first)first=r;
			else if(!r)node_del_sector(node);
		}
	}
	free(child);
	return first;
}

static int extent_drop_all(ext_node*node){
	uint8_t raw[60],empty[60];
	uint16_t depth;
	int r;
	extent_root_load(node,raw);
	depth=ext_get_le16(raw+6);
	memzero(empty,sizeof(empty));
	ext_put_le16(empty,EXT_EXT_MAGIC),ext_put_le16(empty+4,4);
	extent_root_store(node,empty);
	if(unlikely((r=ext_inode_sync(node))!=0)){
		extent_root_store(node,raw);
		return r;
	}
	r=extent_free_node(node,raw,sizeof(raw),depth,true);
	if(ext_inode_sync(node)!=0&&!r)r=EIO;
	return r;
}

static int extent_drop_tail(ext_node*node,uint64_t first){
	uint8_t raw[60];
	struct free_range{uint64_t physical;uint32_t first;uint32_t count;}ranges[4];
	uint16_t entries,depth,i,out=0;
	uint32_t logical,len,keep,j,nranges=0;
	uint64_t physical;
	bool unwritten;
	int r,first_error=0;
	extent_root_load(node,raw);
	depth=ext_get_le16(raw+6);
	if(depth)RET(ENOTSUP);
	if(unlikely((r=extent_header(raw,sizeof(raw),0,&entries,&depth))!=0))RET(r);
	for(i=0;i<entries;i++){
		uint8_t*ex=raw+12+i*12;
		logical=ext_get_le32(ex),len=ext_get_le16(ex+4);
		unwritten=len>0x8000U;
		if(unwritten)len-=0x8000U;
		physical=((uint64_t)ext_get_le16(ex+6)<<32)|ext_get_le32(ex+8);
		if((uint64_t)logical+len<=first){
			if(out!=i)memcpy(raw+12+out*12,ex,12);
			out++;
			continue;
		}
		keep=first>logical?(uint32_t)(first-logical):0;
		if(nranges<sizeof(ranges)/sizeof(ranges[0]))ranges[nranges++]=(struct free_range){
			.physical=physical,.first=keep,.count=len-keep,
		};
		if(keep){
			ext_put_le16(ex+4,(uint16_t)(keep+(unwritten?0x8000U:0)));
			if(out!=i)memcpy(raw+12+out*12,ex,12);
			out++;
		}
	}
	memzero(raw+12+out*12,(entries-out)*12);
	ext_put_le16(raw+2,out);
	extent_root_store(node,raw);
	if(unlikely((r=ext_inode_sync(node))!=0))return r;
	for(i=0;i<nranges;i++)for(j=0;j<ranges[i].count;j++){
		r=ext_block_free(node->sb,ranges[i].physical+ranges[i].first+j);
		if(r&&!first_error)first_error=r;
		else if(!r)node_del_sector(node);
	}
	if(ext_inode_sync(node)!=0&&!first_error)first_error=EIO;
	return first_error;
}

int ext_drop_blocks(ext_node*node,uint64_t first,bool all){
	uint64_t old_blocks,l;
	int r=0,one;
	if(unlikely(!node||node->sb->read_only))RET(node&&node->sb->read_only?EROFS:EINVAL);
	if(ext_node_fast_symlink(node)){
		if(all)memzero(node->block,sizeof(node->block));
		node->map_blocks=0;
		return 0;
	}
	if(node->flags&EXT_EXTENTS_FL)
		r=all?extent_drop_all(node):extent_drop_tail(node,first);
	else if(all)r=classic_drop_all(node);
	else{
		old_blocks=node->map_blocks;
		for(l=first;l<old_blocks;l++){
			if(l>UINT32_MAX){r=EFBIG;break;}
			one=classic_clear_one(node,(uint32_t)l);
			if(one&&!r)r=one;
			if(one)break;
		}
		if(!r)r=ext_inode_sync(node);
	}
	if(!r)node->map_blocks=all?0:MIN(node->map_blocks,first);
	return r;
}

int ext_file_read(file*fo,void*buff,size_t len,size_t*done){
	ext_super*sb=ext_file_super(fo);
	ext_node*node=ext_file_node(fo);
	uint64_t pos,left,physical;
	size_t total=0,inside,chunk;
	bool unwritten;
	int r=0;
	if(unlikely(!fo||!buff||!done||!sb||!node||fo->pos<0))RET(EINVAL);
	if(unlikely(ext_node_is_dir(node)))RET(EISDIR);
	if(unlikely(ext_node_is_symlink(node)))RET(EINVAL);
	*done=0;
	mutex_lock(&sb->lock);
	pos=(uint64_t)fo->pos;
	if(pos>=node->size)goto out;
	left=MIN((uint64_t)len,node->size-pos);
	while(total<left){
		inside=(size_t)(pos%sb->block_size);
		chunk=(size_t)MIN(left-total,(uint64_t)sb->block_size-inside);
		if(unlikely(pos/sb->block_size>UINT32_MAX)){r=EFBIG;break;}
		r=ext_map_block(node,(uint32_t)(pos/sb->block_size),false,&physical,&unwritten);
		if(r)break;
		if(!physical||unwritten)memzero((uint8_t*)buff+total,chunk);
		else{
			r=ext_raw_read(sb,physical*sb->block_size+inside,(uint8_t*)buff+total,chunk);
			if(r)break;
		}
		pos+=chunk,total+=chunk;
	}
	fo->pos+=(off_t)total,*done=total;
out:
	mutex_unlock(&sb->lock);
	return r;
}

static int ext_zero_eof_gap(ext_node*node,uint64_t write_pos){
	ext_super*sb=node->sb;
	uint64_t physical,eof=node->size,end;
	size_t inside,len;
	uint8_t*zero;
	bool unwritten;
	int r;
	if(write_pos<=eof||(inside=(size_t)(eof%sb->block_size))==0)return 0;
	end=MIN(write_pos,eof+(sb->block_size-inside));
	if(unlikely(eof/sb->block_size>UINT32_MAX))RET(EFBIG);
	r=ext_map_block(node,(uint32_t)(eof/sb->block_size),false,&physical,&unwritten);
	if(r||!physical||unwritten)return r;
	len=(size_t)(end-eof);
	if(unlikely(!(zero=zalloc(len))))RET(ENOMEM);
	r=ext_raw_write(sb,physical*sb->block_size+inside,zero,len);
	free(zero);
	return r;
}

int ext_file_write(file*fo,const void*buff,size_t len,size_t*done){
	ext_super*sb=ext_file_super(fo);
	ext_node*node=ext_file_node(fo);
	uint64_t pos,physical,end;
	size_t total=0,inside,chunk;
	bool unwritten;
	int r=0,sync_r;
	if(unlikely(!fo||!buff||!done||!sb||!node||fo->pos<0))RET(EINVAL);
	if(unlikely(ext_node_is_dir(node)))RET(EISDIR);
	if(unlikely(ext_node_is_symlink(node)))RET(EINVAL);
	*done=0;
	mutex_lock(&sb->lock);
	if(unlikely(sb->read_only)){r=EROFS;goto out;}
	pos=(uint64_t)fo->pos;
	if(unlikely((uint64_t)len>UINT64_MAX-pos)){r=EFBIG;goto out;}
	if(unlikely((r=ext_zero_eof_gap(node,pos))!=0))goto out;
	end=pos+len;
	while(total<len){
		inside=(size_t)(pos%sb->block_size);
		chunk=MIN(len-total,(size_t)sb->block_size-inside);
		if(unlikely(pos/sb->block_size>UINT32_MAX)){r=EFBIG;break;}
		r=ext_map_block(node,(uint32_t)(pos/sb->block_size),true,&physical,&unwritten);
		if(r)break;
		if(unwritten){r=ENOTSUP;break;}
		r=ext_raw_write(sb,physical*sb->block_size+inside,(const uint8_t*)buff+total,chunk);
		if(r)break;
		pos+=chunk,total+=chunk;
	}
	if(pos>node->size)node->size=pos;
	if(total||(end==node->size)){
		sync_r=ext_inode_sync(node);
		if(!r&&sync_r)r=sync_r;
	}
	fo->pos+=(off_t)total,*done=total;
out:
	mutex_unlock(&sb->lock);
	return r;
}

int ext_file_truncate(file*fo,size_t size){
	ext_super*sb=ext_file_super(fo);
	ext_node*node=ext_file_node(fo);
	uint64_t physical,first,old;
	size_t inside,zero_len;
	uint8_t*zero=NULL;
	bool unwritten;
	int r=0;
	if(unlikely(!fo||!sb||!node))RET(EINVAL);
	if(unlikely(ext_node_is_dir(node)))RET(EISDIR);
	if(unlikely(ext_node_is_symlink(node)))RET(EINVAL);
	mutex_lock(&sb->lock);
	if(unlikely(sb->read_only)){r=EROFS;goto out;}
	old=node->size;
	if(size==old)goto out;
	if(size>old){
		if(unlikely((r=ext_zero_eof_gap(node,size))!=0))goto out;
		node->size=size,r=ext_inode_sync(node);
		goto out;
	}
	inside=size%sb->block_size;
	if(inside){
		first=size/sb->block_size;
		if(unlikely(first>UINT32_MAX)){r=EFBIG;goto out;}
		r=ext_map_block(node,(uint32_t)first,false,&physical,&unwritten);
		if(r)goto out;
		if(physical&&!unwritten){
			zero_len=sb->block_size-inside;
			if(unlikely(!(zero=zalloc(zero_len)))){r=ENOMEM;goto out;}
			r=ext_raw_write(sb,physical*sb->block_size+inside,zero,zero_len);
			free(zero),zero=NULL;
			if(r)goto out;
		}
	}
	/* Persist the safe short size before detaching and releasing blocks. */
	node->size=size;
	if(unlikely((r=ext_inode_sync(node))!=0)){node->size=old;goto out;}
	first=(size+sb->block_size-1)/sb->block_size;
	r=ext_drop_blocks(node,first,size==0);
out:
	free(zero);
	mutex_unlock(&sb->lock);
	return r;
}

int ext_file_get_size(file*fo,size_t*size){
	ext_super*sb=ext_file_super(fo);
	ext_node*node=ext_file_node(fo);
	int r=0;
	if(unlikely(!fo||!size||!sb||!node))RET(EINVAL);
	mutex_lock(&sb->lock);
	if(unlikely(node->size>SIZE_MAX))r=EOVERFLOW;
	else *size=(size_t)node->size;
	mutex_unlock(&sb->lock);
	return r;
}
