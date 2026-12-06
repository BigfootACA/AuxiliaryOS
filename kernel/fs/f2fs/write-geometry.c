/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "writer-private.h"
#include "resize.h"

/* The caller retains the larger mapping throughout publication. */
int f2fs_tx_set_geometry(f2fs_tx*tx,const f2fs_resize_geometry*g){
	if(!tx||!g||!g->sections||!g->main_segments)return EINVAL;
	f2fs_volume*v=tx->v;
	uint64_t blocks=(uint64_t)g->main_segments*F2FS_BLOCKS_PER_SEG;
	uint64_t reserve=(uint64_t)optical_le32(tx->cp+28)*F2FS_BLOCKS_PER_SEG;
	if(g->block_count>tx->super->bytes/F2FS_BLOCK_SIZE||g->block_count>=F2FS_COMPRESS_ADDR||
		blocks+v->main_blkaddr>g->block_count||blocks<=reserve||
		g->user_block_count!=blocks-reserve)return EINVAL;
	if(g->main_segments>(uint64_t)v->sit_blocks*F2FS_SIT_ENTRY_PER_BLOCK||
		g->main_segments>v->main_blkaddr-v->ssa_blkaddr)return ENOTSUP;
	if(g->user_block_count<optical_le64(tx->cp+16)+
		(uint64_t)optical_le32(tx->cp+24)*F2FS_BLOCKS_PER_SEG)return ENOSPC;
	if(g->main_segments<v->segment_count_main&&tx->limit>blocks+v->main_blkaddr)return EINVAL;
	if(tx->orphan_count)return EBUSY;
	tx->geometry=*g;
	return 0;
}

int f2fs_write_super(optical_super*super,const uint8_t*raw,unsigned copy){
	if(!super||!super->exclusive||copy>1)return EINVAL;
	uint8_t*page=malloc(F2FS_BLOCK_SIZE);
	if(!page)return ENOMEM;
	int r=optical_read(super,(uint64_t)copy*F2FS_BLOCK_SIZE,page,F2FS_BLOCK_SIZE);
	if(!r){
		memcpy(page+F2FS_SUPER_OFFSET,raw,F2FS_SUPER_SIZE);
		r=optical_check_media(super);
		if(!r)r=blk_write_owner(super->disk,(uint64_t)copy*(F2FS_BLOCK_SIZE/BLOCK_SECTOR_SIZE),
			page,F2FS_BLOCK_SIZE,super);
		if(!r)r=blk_flush(super->disk);
	}
	f2fs_free(page,F2FS_BLOCK_SIZE);
	return r;
}

/* The first old-geometry checkpoint places sanitized entries in the
 * inactive SIT copy. After it is durable, mirror each affected page into
 * the now inactive copy, including the old entries sharing its first page. */
static int mirror_growth(f2fs_tx*tx,uint32_t old,uint32_t end,uint8_t*scratch){
	f2fs_volume*v=tx->v;
	for(unsigned idx=old/F2FS_SIT_ENTRY_PER_BLOCK;idx<=(end-1)/F2FS_SIT_ENTRY_PER_BLOCK;idx++){
		uint32_t selected=v->sit_blkaddr+idx,other=selected+v->sit_blocks;
		if(f2fs_test_bit(idx,v->sit_bitmap)){uint32_t tmp=selected;selected=other;other=tmp;}
		int r=f2fs_tx_read_block(tx,selected,scratch);
		if(!r)r=f2fs_tx_submit_block(tx,other,scratch);
		if(r)return r;
	}
	memzero(scratch,F2FS_BLOCK_SIZE);
	for(uint32_t seg=old;seg<end;seg++){
		int r=f2fs_tx_submit_block(tx,v->ssa_blkaddr+seg,scratch);
		if(r)return r;
	}
	return blk_flush(tx->super->disk);
}

int f2fs_tx_resize_pack(f2fs_tx*tx){
	f2fs_volume*v=tx->v;
	f2fs_resize_geometry*g=&tx->geometry;
	uint8_t*page=malloc(F2FS_BLOCK_SIZE),*sb=malloc(F2FS_SUPER_SIZE);
	uint32_t old=v->segment_count_main,end=g->main_segments;
	bool publishing=false;
	int r=ENOMEM;
	if(!page||!sb)goto out;
	if((r=f2fs_tx_read_block(tx,0,page)))goto out;
	memcpy(sb,page+F2FS_SUPER_OFFSET,F2FS_SUPER_SIZE);
	if((r=f2fs_tx_read_block(tx,1,page)))goto out;
	uint64_t segs_per_sec=optical_le32(sb+24);
	if(memcmp(sb,page+F2FS_SUPER_OFFSET,F2FS_SUPER_SIZE)||optical_le32(sb)!=F2FS_MAGIC||
		optical_le64(sb+36)!=v->block_count||optical_le32(sb+68)!=old||
		!segs_per_sec||(uint64_t)g->sections*segs_per_sec!=end||
		(end<old&&g->block_count!=v->main_blkaddr+(uint64_t)end*F2FS_BLOCKS_PER_SEG)||
		(end>=old&&g->block_count%((uint64_t)F2FS_BLOCKS_PER_SEG*segs_per_sec))||
		g->block_count-(v->main_blkaddr+(uint64_t)end*F2FS_BLOCKS_PER_SEG)>=
		segs_per_sec*F2FS_BLOCKS_PER_SEG){r=EUCLEAN;goto out;}
	uint32_t old_crc=f2fs_crc32(F2FS_MAGIC,sb,F2FS_SUPER_CRC_OFFSET);
	f2fs_put64(sb+36,g->block_count);f2fs_put32(sb+44,g->sections);
	f2fs_put32(sb+48,end+(v->main_blkaddr-v->segment0_blkaddr)/F2FS_BLOCKS_PER_SEG);
	f2fs_put32(sb+68,end);
	if(v->feature&0x800U)f2fs_put32(sb+3068,f2fs_crc32(F2FS_MAGIC,sb,3068));
	for(unsigned i=0;i<F2FS_LOG_COUNT;i++)if(tx->logs[i].segno>=end){r=EBUSY;goto out;}
	for(uint32_t seg=end;seg<old;seg++){
		f2fs_sit_entry sit;
		if((r=f2fs_tx_get_sit(tx,seg,&sit)))goto out;
		if(sit.vblocks&F2FS_SIT_VBLOCKS_MASK){r=EBUSY;goto out;}
	}
	for(uint32_t seg=old;seg<end;seg++){
		f2fs_sit_entry empty={0};
		if((r=f2fs_tx_set_sit(tx,seg,&empty)))goto out;
	}
	uint32_t free_segs=optical_le32(tx->cp+32);
	if(end<old&&free_segs<old-end){r=EUCLEAN;goto out;}
	if(end<old){
		f2fs_put32(tx->cp+32,free_segs-(old-end));
		f2fs_put64(tx->cp+8,g->user_block_count);
		publishing=true;
		if((r=f2fs_tx_pack_shrink(tx,sb,old_crc))||
			(r=f2fs_write_super(tx->super,sb,1))||
			(r=f2fs_write_super(tx->super,sb,0)))goto out;
		goto done;
	}
	/* Evacuations and sanitized SIT pages are now durable with the old
	 * capacity. No reader observes the intermediate publication. */
	if((r=f2fs_tx_pack(tx)))goto out;
	while(tx->pages){
		f2fs_write_page*p=tx->pages;tx->pages=p->next;f2fs_free(p,sizeof(*p));
	}
	if(end>old&&(r=mirror_growth(tx,old,end,page)))goto out;
	publishing=true;
	if((r=f2fs_write_super(tx->super,sb,1))||
		(r=f2fs_write_super(tx->super,sb,0)))goto out;
	f2fs_put32(tx->cp+32,free_segs+end-old);
	f2fs_put64(tx->cp+8,g->user_block_count);
	if((r=f2fs_tx_pack(tx)))goto out;
done:
	v->segment_count_main=end;v->block_count=g->block_count;v->user_block_count=g->user_block_count;
	v->section_count=g->sections;
	tx->super->blocks=v->block_count-v->segment0_blkaddr;
	tx->super->free_blocks=v->user_block_count-v->valid_block_count;
out:
	if(r&&publishing){v->write_poisoned=true;r=EUCLEAN;}
	f2fs_free(page,F2FS_BLOCK_SIZE);f2fs_free(sb,F2FS_SUPER_SIZE);
	return r;
}
