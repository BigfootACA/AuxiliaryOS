/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ext classic indirect-block tree release.
 */

#include"../ext4.h"

static int classic_free_tree(ext_node*node,uint64_t block,unsigned depth){
	ext_super*sb=node->sb;
	uint8_t*raw;
	uint32_t i,n=sb->block_size/4U;
	uint64_t child;
	int first=0,r;
	if(!block)return 0;
	if(unlikely(!ext_data_block(sb,block)))RET(EIO);
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	if(unlikely((r=ext_block_read(sb,block,raw))!=0)){
		free(raw);
		RET(r);
	}
	for(i=0;i<n;i++){
		child=ext_get_le32(raw+i*4U);
		if(!child)continue;
		if(unlikely(!ext_data_block(sb,child))){
			if(!first)first=EIO;
			continue;
		}
		r=depth==1?ext_block_free(sb,child):classic_free_tree(node,child,depth-1);
		if(r&&!first)first=r;
		else if(!r&&depth==1)ext_node_del_sector(node);
	}
	free(raw);
	r=ext_block_free(sb,block);
	if(r&&!first)first=r;
	else if(!r)ext_node_del_sector(node);
	return first;
}

int ext_classic_drop_all(ext_node*node){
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
		else if(!r)ext_node_del_sector(node);
	}
	for(i=1;i<=3;i++)if(saved[EXT_IND_BLOCK+i-1]){
		r=classic_free_tree(node,saved[EXT_IND_BLOCK+i-1],i);
		if(r&&!first)first=r;
	}
	sync_r=ext_inode_sync(node);
	if(!first)first=sync_r;
	return first;
}
