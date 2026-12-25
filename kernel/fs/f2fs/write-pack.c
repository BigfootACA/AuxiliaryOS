/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "writer-private.h"
#include "resize.h"
#include "shrink-guard.h"

static int write_pages(f2fs_tx*tx,f2fs_page_kind kind){
	for(f2fs_write_page*p=tx->pages;p;p=p->next){
		if(p->kind!=kind||p->removed)continue;
		int r=(kind==F2FS_TX_TABLE||kind==F2FS_TX_SSA)?f2fs_guard_write(tx->super,p->address,p->raw):p->raw_view?
			blk_write_raw(tx->super->disk,
				(uint64_t)p->address*(F2FS_BLOCK_SIZE/BLOCK_SECTOR_SIZE),
				p->raw,F2FS_BLOCK_SIZE,tx->super):
			f2fs_tx_crypt_io(tx,BIO_WRITE,p->address,p->raw,
				p->encrypted?&p->crypto:NULL);
		if(r)return r;
	}
	return 0;
}

static int write_orphans(f2fs_tx*tx,uint32_t start,uint32_t pages){
	if(!pages)return 0;
	uint8_t*raw=malloc(F2FS_BLOCK_SIZE);
	if(!raw)return ENOMEM;
	int r=0;
	for(unsigned i=0;i<pages;i++){
		memzero(raw,F2FS_BLOCK_SIZE);
		unsigned n=MIN(tx->orphan_count-i*F2FS_ORPHANS_PER_PAGE,F2FS_ORPHANS_PER_PAGE);
		for(unsigned j=0;j<n;j++)f2fs_put32(raw+j*4,tx->orphans[i*F2FS_ORPHANS_PER_PAGE+j]);
		f2fs_put16(raw+4084,i+1);f2fs_put16(raw+4086,pages);
		f2fs_put32(raw+4088,n);
		if((r=f2fs_tx_submit_block(tx,start+i,raw)))break;
	}
	f2fs_free(raw,F2FS_BLOCK_SIZE);
	return r;
}

int f2fs_checkpoint_pack_size(uint32_t cp_payload,uint32_t orphan_pages,
	bool redo,uint32_t*summaries,uint32_t*total,uint32_t*required){
	uint64_t summary=1ULL+cp_payload+orphan_pages;
	uint64_t packed=summary+7U;
	uint64_t needed=packed+(redo?1U:0U);
	if(!summaries||!total||!required)return EINVAL;
	if(summary>UINT32_MAX||packed>UINT32_MAX||needed>UINT32_MAX)return EOVERFLOW;
	*summaries=(uint32_t)summary;
	*total=(uint32_t)packed;
	*required=(uint32_t)needed;
	return 0;
}

static int write_shrink_record(f2fs_tx*tx,uint32_t address,const uint8_t*sb,
	uint32_t old_crc){
	uint8_t*record=zalloc(F2FS_BLOCK_SIZE);
	if(!record)return ENOMEM;
	f2fs_put64(record,F2FS_SHRINK_RECORD);
	f2fs_put64(record+8,optical_le64(tx->cp));
	f2fs_put32(record+16,old_crc);
	f2fs_put32(record+20,optical_le32(tx->cp+optical_le32(tx->cp+164)));
	memcpy(record+24,sb,F2FS_SUPER_SIZE);
	f2fs_put32(record+F2FS_CP_CHECKSUM,f2fs_crc32(F2FS_MAGIC,record,F2FS_CP_CHECKSUM));
	int r=f2fs_tx_submit_block(tx,address,record);
	free(record);
	return r;
}

static int pack(f2fs_tx*tx,const uint8_t*sb,uint32_t old_crc){
	f2fs_volume*v=tx->v;
	uint32_t orphan_pages=f2fs_orphan_page_count(tx->orphan_count);
	uint32_t summaries,total,required;
	uint32_t target=v->cp_blkaddr+(v->cp_start==v->cp_blkaddr?F2FS_BLOCKS_PER_SEG:0);
	int r=f2fs_checkpoint_pack_size(v->cp_payload,orphan_pages,sb!=NULL,
		&summaries,&total,&required);
	if(r)return r;
	if(required>F2FS_BLOCKS_PER_SEG)return ENOSPC;
	uint32_t flags=(v->cp_flags&F2FS_CP_LARGE_NAT_BITMAP)|F2FS_CP_UMOUNT|0x40U;
	if(orphan_pages)flags|=2;
	f2fs_put64(tx->cp,optical_le64(v->cp)+1);
	f2fs_put32(tx->cp+132,flags);f2fs_put32(tx->cp+136,total);
	f2fs_put32(tx->cp+140,summaries);
	for(unsigned i=0;i<F2FS_LOG_COUNT;i++){
		bool node=i>=F2FS_HOT_NODE;
		f2fs_put32(tx->cp+(node?36:84)+4*(i%3),tx->logs[i].segno);
		f2fs_put16(tx->cp+(node?68:116)+2*(i%3),tx->logs[i].next);
	}
	uint32_t at=optical_le32(tx->cp+164);
	if(at<F2FS_CP_MIN_CHECKSUM||at>F2FS_CP_CHECKSUM)return EUCLEAN;
	uint32_t crc=f2fs_crc32(F2FS_MAGIC,tx->cp,at);
	crc=f2fs_crc32(crc,tx->cp+at+4,F2FS_CP_CHECKSUM-at);
	f2fs_put32(tx->cp+at,crc);

	r=write_pages(tx,F2FS_TX_DATA);
	if(!r)r=blk_flush(tx->super->disk);
	if(!r)r=write_pages(tx,F2FS_TX_NODE);
	if(!r)r=write_pages(tx,F2FS_TX_TABLE);
	if(!r)r=write_pages(tx,F2FS_TX_SSA);
	for(unsigned i=0;!r&&i<=v->cp_payload;i++)
		r=f2fs_tx_submit_block(tx,target+i,tx->cp+i*F2FS_BLOCK_SIZE);
	if(!r)r=write_orphans(tx,target+1+v->cp_payload,orphan_pages);
	for(unsigned i=0;!r&&i<F2FS_LOG_COUNT;i++)
		r=f2fs_tx_submit_block(tx,target+summaries+i,tx->logs[i].summary);
	if(!r&&sb)r=write_shrink_record(tx,target+total,sb,old_crc);
	if(!r)r=blk_flush(tx->super->disk);
	if(r)return r;
	r=f2fs_tx_submit_block(tx,target+total-1,tx->cp);
	if(!r)r=blk_flush(tx->super->disk);
	if(r){
		v->write_poisoned=true;
		return EUCLEAN;
	}
	memcpy(v->cp,tx->cp,v->cp_size);
	v->cp_start=target;v->cp_flags=flags;v->cp_pack_total=total;v->cp_pack_start=summaries;
	v->cp_version=optical_le64(v->cp);
	v->free_segment_count=optical_le32(v->cp+32);
	v->valid_block_count=optical_le64(v->cp+16);
	v->valid_node_count=optical_le32(v->cp+144);v->valid_inode_count=optical_le32(v->cp+148);
	free(v->orphans);v->orphans=tx->orphans;v->orphan_count=tx->orphan_count;tx->orphans=NULL;
	f2fs_free(v->nat_journal,v->nat_journal_count*sizeof(*v->nat_journal));
	v->nat_journal=NULL;v->nat_journal_count=0;
	f2fs_free(v->sit_journal,v->sit_journal_count*sizeof(*v->sit_journal));
	v->sit_journal=NULL;v->sit_journal_count=0;
	tx->super->free_blocks=v->user_block_count-v->valid_block_count;
	tx->super->free_files=v->max_nid-v->valid_node_count;
	return f2fs_guard_refresh(tx->super,sb!=NULL);
}

int f2fs_tx_pack(f2fs_tx*tx){return pack(tx,NULL,0);}

int f2fs_tx_pack_shrink(f2fs_tx*tx,const uint8_t*sb,uint32_t old_crc){
	return pack(tx,sb,old_crc);
}
