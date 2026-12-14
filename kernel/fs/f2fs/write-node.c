/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "writer-private.h"

int f2fs_tx_node(f2fs_tx*tx,uint32_t nid,uint8_t**raw){
	if(!tx||!raw||nid<tx->v->root_ino||nid>=tx->v->max_nid)return EINVAL;
	f2fs_write_page*p=f2fs_tx_page(tx,F2FS_TX_NODE,nid,false);
	if(!p){
		f2fs_nat_entry entry;
		int r=f2fs_tx_get_nat(tx,nid,&entry);
		if(r)return r;
		if(!entry.block)return ENOENT;
		if(!(p=f2fs_tx_page(tx,F2FS_TX_NODE,nid,true)))return ENOMEM;
		if((r=f2fs_node_read(tx->super,nid,p->raw)))return tx->error=r;
		p->ino=entry.ino;
	}
	if(p->removed)return ENOENT;
	*raw=p->raw;
	return 0;
}

int f2fs_tx_new_node(f2fs_tx*tx,uint32_t ino,uint32_t noffset,
	uint32_t*nid,uint8_t**raw){
	if(!tx||!nid||!raw||ino>=tx->v->max_nid||noffset>UINT32_MAX/8||(!ino&&noffset))return EINVAL;
	uint32_t first=tx->v->root_ino+1,max=tx->v->max_nid;
	if(first>=max)return ENOSPC;
	uint32_t n=optical_le32(tx->cp+152);
	if(n<first||n>=max)n=first;
	for(uint32_t i=0;i<max-first;i++,n=n+1==max?first:n+1){
		f2fs_nat_entry entry;
		int r=f2fs_tx_get_nat(tx,n,&entry);
		if(r)return r;
		if(entry.block||f2fs_tx_page(tx,F2FS_TX_NODE,n,false))continue;
		f2fs_write_page*p=f2fs_tx_page(tx,F2FS_TX_NODE,n,true);
		if(!p)return ENOMEM;
		p->new_node=true;p->ino=ino?ino:n;
		f2fs_put32(p->raw+F2FS_NODE_FOOTER_OFFSET,n);
		f2fs_put32(p->raw+F2FS_NODE_FOOTER_OFFSET+4,p->ino);
		f2fs_put32(p->raw+F2FS_NODE_FOOTER_OFFSET+8,noffset<<3);
		if(!ino)f2fs_put64(p->raw+24,1);
		f2fs_put32(tx->cp+152,n+1==max?first:n+1);
		*nid=n;*raw=p->raw;
		return 0;
	}
	return ENOSPC;
}

int f2fs_tx_new_inode_at(f2fs_tx*tx,uint32_t ino,uint8_t**raw){
	if(!tx||!raw||ino<=tx->v->root_ino||ino>=tx->v->max_nid)return EINVAL;
	if(f2fs_tx_page(tx,F2FS_TX_NODE,ino,false))return EEXIST;
	f2fs_nat_entry entry;
	int r=f2fs_tx_get_nat(tx,ino,&entry);
	if(r)return r;
	if(entry.block)return EEXIST;
	f2fs_write_page*p=f2fs_tx_page(tx,F2FS_TX_NODE,ino,true);
	if(!p)return ENOMEM;
	p->new_node=true;p->ino=ino;
	f2fs_put32(p->raw+F2FS_NODE_FOOTER_OFFSET,ino);
	f2fs_put32(p->raw+F2FS_NODE_FOOTER_OFFSET+4,ino);
	f2fs_put32(p->raw+F2FS_NODE_FOOTER_OFFSET+8,0);
	f2fs_put64(p->raw+24,1);
	*raw=p->raw;
	return 0;
}

int f2fs_tx_drop_node(f2fs_tx*tx,uint32_t nid){
	uint8_t*raw;
	if(!tx||nid==tx->v->root_ino)return EINVAL;
	int r=f2fs_tx_node(tx,nid,&raw);
	if(!r)f2fs_tx_page(tx,F2FS_TX_NODE,nid,false)->removed=true;
	return r;
}

static int change_count(uint8_t*p,int delta){
	uint32_t count=optical_le32(p);
	if((delta<0&&!count)||(delta>0&&count==UINT32_MAX))return EUCLEAN;
	f2fs_put32(p,count+delta);
	return 0;
}

static uint64_t node_cp_version(const f2fs_tx*tx){
	uint64_t version=optical_le64(tx->cp);
	if(optical_le32(tx->cp+132)&F2FS_CP_CRC_RECOVERY){
		uint32_t offset=optical_le32(tx->cp+164);
		if(offset>=F2FS_CP_MIN_CHECKSUM&&offset<=F2FS_CP_CHECKSUM)
			version|=(uint64_t)optical_le32(tx->cp+offset)<<32;
	}
	return version;
}

static int place_node(f2fs_tx*tx,f2fs_write_page*p){
	uint32_t nid=p->key;
	bool inode=p->ino==nid;
	uint8_t*footer=p->raw+F2FS_NODE_FOOTER_OFFSET;
	if(optical_le32(footer)!=nid||optical_le32(footer+4)!=p->ino)return EUCLEAN;
	f2fs_nat_entry nat;
	int r=f2fs_tx_get_nat(tx,nid,&nat);
	if(r)return r;
	if(p->new_node&&p->removed)return 0;
	if(!p->new_node){
		if(nat.ino!=p->ino||!nat.block)return EUCLEAN;
		if((r=f2fs_tx_invalidate(tx,nat.block)))return r;
	}
	if(p->new_node||p->removed){
		int delta=p->removed?-1:1;
		if((r=change_count(tx->cp+144,delta)))return r;
		if(inode&&(r=change_count(tx->cp+148,delta)))return r;
	}
	if(p->removed){nat.block=0;nat.ino=0;nat.version++;}
	else{
		f2fs_block_owner owner={.nid=nid,.version=nat.version,
			.log=inode?F2FS_HOT_NODE:F2FS_COLD_NODE};
		if((r=f2fs_tx_allocate(tx,&owner,&p->address)))return r;
		nat.ino=p->ino;nat.block=p->address;
		f2fs_put32(footer+8,optical_le32(footer+8)&~6U); /* no fsync/dentry mark */
		f2fs_put64(footer+12,node_cp_version(tx));
		f2fs_put32(footer+20,F2FS_NULL_ADDR);
		if(inode&&(tx->v->feature&F2FS_FEATURE_INODE_CHKSUM)){
			if(!(p->raw[3]&F2FS_EXTRA_ATTR)||optical_le16(p->raw+360)<12)return EUCLEAN;
			f2fs_put32(p->raw+368,0);
			uint32_t crc=f2fs_crc32(UINT32_MAX,tx->v->uuid,16);
			crc=f2fs_crc32(crc,footer+4,4);
			crc=f2fs_crc32(crc,p->raw+68,4);
			f2fs_put32(p->raw+368,f2fs_crc32(crc,p->raw,F2FS_BLOCK_SIZE));
		}
	}
	return f2fs_tx_set_nat(tx,nid,&nat);
}

int f2fs_tx_place_nodes(f2fs_tx*tx){
	for(f2fs_write_page*p=tx->pages;p;p=p->next)if(p->kind==F2FS_TX_NODE){
		int r=place_node(tx,p);
		if(r)return r;
	}
	return 0;
}
