/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "writer-private.h"

static int load_summary(f2fs_tx*tx,uint32_t seg,unsigned off,uint8_t*raw,unsigned type){
	const uint8_t*summary=NULL;
	uint8_t*scratch=NULL;
	for(unsigned i=0;i<F2FS_LOG_COUNT;i++)if(tx->logs[i].segno==seg){
		if(i!=type)return EUCLEAN;
		summary=tx->logs[i].summary;
	}
	if(!summary){
		uint32_t addr=tx->v->ssa_blkaddr+seg;
		f2fs_write_page*p=f2fs_tx_page(tx,F2FS_TX_SSA,addr,false);
		if(p)summary=p->raw;
		else{
			if(!(scratch=malloc(F2FS_BLOCK_SIZE)))return ENOMEM;
			int r=f2fs_tx_read_block(tx,addr,scratch);
			if(r){free(scratch);return r;}
			summary=scratch;
		}
	}
	int r=summary[F2FS_SUM_TYPE]!=(type>=F2FS_HOT_NODE)?EUCLEAN:0;
	if(!r)memcpy(raw,summary+off*F2FS_SUMMARY_SIZE,F2FS_SUMMARY_SIZE);
	free(scratch);
	return r;
}

/* Invert the logical node offsets assigned by get_node_path. The indirect
 * nodes themselves carry nids, never data addresses. */
static int logical_start(uint32_t noffset,uint32_t direct,uint32_t*start){
	const uint32_t n=F2FS_ADDRS_PER_BLOCK;
	if(!noffset){*start=0;return 0;}
	if(noffset<=2){*start=direct+(noffset-1)*n;return 0;}
	uint64_t index=2;
	noffset-=3;
	if(noffset<2*(n+1)){
		if(!(noffset%(n+1)))return EUCLEAN;
		index+=(noffset/(n+1))*n+noffset%(n+1)-1;
	}else{
		noffset-=2*(n+1);
		if(!noffset--)return EUCLEAN;
		if(!(noffset%(n+1))||noffset/(n+1)>=n)return EUCLEAN;
		index+=2*n+(uint64_t)(noffset/(n+1))*n+noffset%(n+1)-1;
	}
	uint64_t value=direct+index*n;
	if(value>UINT32_MAX)return EUCLEAN;
	*start=value;
	return 0;
}

int f2fs_tx_owner(f2fs_tx*tx,uint32_t block,f2fs_block_owner*owner){
	if(!tx||!owner)return EINVAL;
	f2fs_volume*v=tx->v;
	if(block<v->main_blkaddr||block>=v->block_count)return EINVAL;
	unsigned i=block-v->main_blkaddr,seg=i/F2FS_BLOCKS_PER_SEG,off=i%F2FS_BLOCKS_PER_SEG;
	f2fs_sit_entry sit;
	int r=f2fs_tx_get_sit(tx,seg,&sit);
	if(r)return r;
	if(!f2fs_test_bit(off,sit.valid))return ENOENT;
	f2fs_block_owner found={.log=sit.vblocks>>10};
	uint8_t summary[F2FS_SUMMARY_SIZE];
	if((r=load_summary(tx,seg,off,summary,found.log)))return r;
	found.nid=optical_le32(summary);
	f2fs_nat_entry nat;
	if((r=f2fs_tx_get_nat(tx,found.nid,&nat)))return r;
	if(!nat.ino||!nat.block)return EUCLEAN;
	found.ino=nat.ino;
	uint8_t*node;
	if((r=f2fs_tx_node(tx,found.nid,&node)))return r;
	if(found.log>=F2FS_HOT_NODE){
		if(nat.block!=block)return EUCLEAN;
	}else{
		uint8_t*inode;
		if((r=f2fs_tx_node(tx,nat.ino,&inode)))return r;
		unsigned extra=(inode[3]&F2FS_EXTRA_ATTR)?optical_le16(inode+360):0;
		unsigned xattr=v->feature&F2FS_FEATURE_FLEXIBLE_INLINE_XATTR?
			(extra?optical_le16(inode+362):0):(inode[3]&F2FS_INLINE_XATTR?50U:0);
		if(extra>36||extra%4||extra/4+xattr>=F2FS_DEF_ADDRS_PER_INODE)return EUCLEAN;
		uint32_t direct=F2FS_DEF_ADDRS_PER_INODE-extra/4-xattr;
		found.slot=optical_le16(summary+5);found.version=summary[4];
		bool in_inode=found.ino==found.nid;
		if(found.version!=nat.version||found.slot>=(in_inode?direct:F2FS_ADDRS_PER_BLOCK))return EUCLEAN;
		uint8_t*slot=node+(in_inode?F2FS_INODE_ADDR_OFFSET+extra:0)+4*found.slot;
		if(optical_le32(slot)!=block)return EUCLEAN;
		uint32_t noffset=optical_le32(node+F2FS_NODE_FOOTER_OFFSET+8)>>3;
		if((!noffset)!=in_inode)return EUCLEAN;
		if((r=logical_start(noffset,direct,&found.logical)))return r;
		found.logical+=found.slot;
		if((r=f2fs_tx_check_parent(tx,nat.ino,found.logical,found.nid,found.slot,block)))return r;
		found.encrypted_data=(S_ISREG(optical_le16(inode))||S_ISLNK(optical_le16(inode)))&&
			(inode[2]&4U)!=0;
	}
	*owner=found;
	return 0;
}

static int check_owner(f2fs_tx*tx,uint32_t block,const f2fs_block_owner*expected){
	if(!tx||!expected)return EINVAL;
	f2fs_block_owner owner;
	int r=f2fs_tx_owner(tx,block,&owner);
	if(r)return r;
	if(owner.ino!=expected->ino||owner.nid!=expected->nid||owner.log!=expected->log||
		owner.slot!=expected->slot||owner.version!=expected->version||
		owner.logical!=expected->logical||owner.encrypted_data!=expected->encrypted_data)return ESTALE;
	return 0;
}

bool f2fs_tx_pinned(const f2fs_tx*tx,uint32_t ino){
	return tx->super&&(gendisk_ino_is_extent_pinned(tx->super->disk,ino)||
		gendisk_ino_is_extent_pinned(tx->super->disk,(ino_t)ino+2U));
}

int f2fs_tx_relocate_raw(f2fs_tx*tx,uint32_t block,const f2fs_block_owner*owner){
	if(tx&&owner&&f2fs_tx_pinned(tx,owner->ino))return ETXTBSY;
	int r=check_owner(tx,block,owner);
	if(r)return r;
	if(owner->log>=F2FS_HOT_NODE)return 0;
	if(owner->encrypted_data)return f2fs_tx_relocate_raw_data(tx,block,owner);
	{
		uint8_t*buf=malloc(F2FS_BLOCK_SIZE);
		if(!buf)return ENOMEM;
		r=f2fs_tx_read_data(tx,owner->ino,owner->logical,NULL,buf);
		if(!r)r=f2fs_tx_write_data(tx,owner->ino,owner->logical,NULL,buf);
		f2fs_free(buf,F2FS_BLOCK_SIZE);
		return r;
	}
}

int f2fs_tx_relocate(f2fs_tx*tx,uint32_t block,const f2fs_block_owner*expected,
	const bio_crypt_ctx*crypto){
	if(tx&&expected&&f2fs_tx_pinned(tx,expected->ino))return ETXTBSY;
	int r=check_owner(tx,block,expected);
	if(r)return r;
	f2fs_block_owner owner=*expected;
	if(owner.log>=F2FS_HOT_NODE)return crypto?EINVAL:0;
	uint8_t*buf=malloc(F2FS_BLOCK_SIZE);
	if(!buf)return ENOMEM;
	blk_crypto_key key={0};
	bio_crypt_ctx ctx;
	if(owner.encrypted_data&&!crypto){
		uint8_t*raw;
		/* Queued pages refer to the file key until commit, and its lock is
		 * held with it: one file for each transaction. */
		if(tx->crypt){
			if(tx->crypt->ino!=owner.ino){r=EBUSY;goto out;}
			r=fscrypt_prepare_blk_key(tx->crypt->info,&key);
		}else if(!(r=f2fs_tx_node(tx,owner.ino,&raw)))
			r=f2fs_prepare_contents(tx->super,tx,raw,owner.ino,&tx->crypt,&key);
		if(r||(r=f2fs_contents_ctx(tx->crypt->info,&key,owner.logical,&ctx)))goto out;
		crypto=&ctx;
	}
	r=f2fs_tx_read_data(tx,owner.ino,owner.logical,crypto,buf);
	if(!r)r=f2fs_tx_write_data(tx,owner.ino,owner.logical,crypto,buf);
out:
	f2fs_wipe(&key,sizeof(key));
	f2fs_free(buf,F2FS_BLOCK_SIZE);
	return r;
}
