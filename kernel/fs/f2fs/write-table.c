/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "writer-private.h"

/* A changed table page is always based on the selected copy, including
 * for the second and later updates to entries in the same page. */
static int table_entry(f2fs_tx*tx,bool nat,uint32_t key,bool edit,
	uint8_t*scratch,uint8_t**result){
	f2fs_volume*v=tx->v;
	uint32_t count=nat?F2FS_NAT_ENTRY_PER_BLOCK:F2FS_SIT_ENTRY_PER_BLOCK;
	uint32_t size=nat?F2FS_NAT_ENTRY_SIZE:F2FS_SIT_ENTRY_SIZE;
	uint32_t idx=key/count,delta=nat?F2FS_BLOCKS_PER_SEG:v->sit_blocks;
	const uint8_t*map=nat?v->nat_bitmap:v->sit_bitmap;
	uint64_t base=nat?(uint64_t)v->nat_blkaddr+idx+
		(idx/F2FS_BLOCKS_PER_SEG)*F2FS_BLOCKS_PER_SEG:(uint64_t)v->sit_blkaddr+idx;
	if(idx>=(nat?v->nat_blocks:v->sit_blocks)||base+delta>UINT32_MAX)return EIO;
	bool alternate=f2fs_test_bit(idx,map);
	uint32_t src=base+(alternate?delta:0),dst=base+(alternate?0:delta);
	f2fs_write_page*p=f2fs_tx_page(tx,F2FS_TX_TABLE,dst,false);
	if(!p&&edit){
		p=f2fs_tx_page(tx,F2FS_TX_TABLE,dst,true);
		if(!p)return ENOMEM;
		int r=f2fs_tx_read_block(tx,src,p->raw);
		if(r)return tx->error=r;
		p->address=dst;
		tx->cp[(map-v->cp)+idx/8]^=0x80U>>(idx%8);
	}
	if(!p){
		int r=f2fs_tx_read_block(tx,src,scratch);
		if(r)return r;
	}
	*result=(p?p->raw:scratch)+(key%count)*size;
	return 0;
}

int f2fs_tx_get_nat(f2fs_tx*tx,uint32_t nid,f2fs_nat_entry*entry){
	uint8_t*p,*scratch;
	if(nid>=tx->v->max_nid)return EIO;
	if(!(scratch=malloc(F2FS_BLOCK_SIZE)))return ENOMEM;
	int r=table_entry(tx,true,nid,false,scratch,&p);
	if(!r)*entry=(f2fs_nat_entry){.version=p[0],.ino=optical_le32(p+1),.block=optical_le32(p+5)};
	f2fs_free(scratch,F2FS_BLOCK_SIZE);
	return r;
}

int f2fs_tx_set_nat(f2fs_tx*tx,uint32_t nid,const f2fs_nat_entry*entry){
	uint8_t*p;
	if(nid>=tx->v->max_nid)return EIO;
	int r=table_entry(tx,true,nid,true,NULL,&p);
	if(r)return r;
	p[0]=entry->version;
	f2fs_put32(p+1,entry->ino);f2fs_put32(p+5,entry->block);
	return 0;
}

int f2fs_tx_get_sit(f2fs_tx*tx,uint32_t segno,f2fs_sit_entry*entry){
	uint8_t*p,*scratch;
	if(segno>=tx->v->segment_count_main)return EIO;
	if(!(scratch=malloc(F2FS_BLOCK_SIZE)))return ENOMEM;
	int r=table_entry(tx,false,segno,false,scratch,&p);
	if(!r){
		entry->vblocks=optical_le16(p);
		memcpy(entry->valid,p+2,sizeof(entry->valid));
		entry->mtime=optical_le64(p+66);
		unsigned count=0;
		for(size_t i=0;i<sizeof(entry->valid);i++)count+=__builtin_popcount(entry->valid[i]);
		if(count!=(entry->vblocks&F2FS_SIT_VBLOCKS_MASK)||
			entry->vblocks>>10>=F2FS_LOG_COUNT)r=EUCLEAN;
	}
	f2fs_free(scratch,F2FS_BLOCK_SIZE);
	return r;
}

int f2fs_tx_set_sit(f2fs_tx*tx,uint32_t segno,const f2fs_sit_entry*entry){
	uint8_t*p;
	if(segno>=MAX(tx->v->segment_count_main,tx->geometry.main_segments))return EIO;
	int r=table_entry(tx,false,segno,true,NULL,&p);
	if(r)return r;
	f2fs_put16(p,entry->vblocks);memcpy(p+2,entry->valid,sizeof(entry->valid));
	f2fs_put64(p+66,entry->mtime);
	return 0;
}

int f2fs_tx_import_journals(f2fs_tx*tx){
	f2fs_volume*v=tx->v;
	for(size_t i=0;i<v->nat_journal_count;i++){
		f2fs_nat_journal*j=&v->nat_journal[i];
		int r=f2fs_tx_set_nat(tx,j->nid,&j->entry);
		if(r)return r;
	}
	for(size_t i=0;i<v->sit_journal_count;i++){
		f2fs_sit_journal*j=&v->sit_journal[i];
		int r=f2fs_tx_set_sit(tx,j->segno,&j->entry);
		if(r)return r;
	}
	memzero(tx->logs[F2FS_HOT_DATA].summary+F2FS_SUM_JOURNAL,F2FS_SUM_JOURNAL_SIZE);
	memzero(tx->logs[F2FS_COLD_DATA].summary+F2FS_SUM_JOURNAL,F2FS_SUM_JOURNAL_SIZE);
	return 0;
}
