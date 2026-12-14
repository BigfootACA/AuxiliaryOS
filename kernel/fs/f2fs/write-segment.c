/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "writer-private.h"
#include "shrink-guard.h"

static bool current(f2fs_tx*tx,uint32_t seg){
	for(unsigned i=0;i<F2FS_LOG_COUNT;i++)if(tx->logs[i].segno==seg)return true;
	return false;
}

static bool reserved(const f2fs_tx*tx,uint32_t seg){
	return tx->reserved_segments&&seg<tx->v->segment_count_main&&
		(tx->reserved_segments[seg/8U]&(1U<<(seg%8U)))!=0;
}

int f2fs_tx_reserve_block(f2fs_tx*tx,uint32_t block){
	f2fs_volume*v;
	uint32_t seg;
	if(!tx||!(v=tx->v))return EINVAL;
	if(block<v->main_blkaddr||block>=v->block_count)return EINVAL;
	seg=(block-v->main_blkaddr)/F2FS_BLOCKS_PER_SEG;
	if(seg>=v->segment_count_main)return EINVAL;
	if(!tx->reserved_segments){
		size_t bytes=(v->segment_count_main+7U)/8U;
		if(!(tx->reserved_segments=zalloc(bytes)))return ENOMEM;
	}
	tx->reserved_segments[seg/8U]|=1U<<(seg%8U);
	return 0;
}

static int load_summary(f2fs_tx*tx,uint32_t block,f2fs_log*log,bool node){
	int r=f2fs_tx_read_block(tx,block,log->summary);
	if(r)return r;
	return log->summary[F2FS_SUM_TYPE]==(node?1U:0U)?0:EUCLEAN;
}

static int load_node_summary(f2fs_tx*tx,f2fs_log*log,unsigned type){
	f2fs_volume*v=tx->v;
	f2fs_sit_entry sit;
	uint8_t*raw;
	unsigned valid;
	int r;
	if((r=f2fs_sit_lookup(tx->super,log->segno,&sit)))return r;
	valid=sit.vblocks&F2FS_SIT_VBLOCKS_MASK;
	if(valid&&(sit.vblocks>>10)!=type)return EUCLEAN;
	memzero(log->summary,F2FS_BLOCK_SIZE);
	log->summary[F2FS_SUM_TYPE]=1;
	if(!valid)return 0;
	if(!(raw=malloc(F2FS_BLOCK_SIZE)))return ENOMEM;
	for(unsigned off=0;off<F2FS_BLOCKS_PER_SEG&&!r;off++){
		uint32_t nid;
		if(!f2fs_test_bit(off,sit.valid))continue;
		r=f2fs_tx_read_block(tx,v->main_blkaddr+log->segno*F2FS_BLOCKS_PER_SEG+off,raw);
		if(r)break;
		nid=optical_le32(raw+F2FS_NODE_FOOTER_OFFSET);
		if(!nid||nid>=v->max_nid){r=EUCLEAN;break;}
		uint8_t*sum=log->summary+off*F2FS_SUMMARY_SIZE;
		f2fs_put32(sum,nid);sum[4]=0;f2fs_put16(sum+5,0);
	}
	f2fs_free(raw,F2FS_BLOCK_SIZE);
	return r;
}

int f2fs_tx_load_logs(f2fs_tx*tx){
	f2fs_volume*v=tx->v;
	uint32_t start=v->cp_start+v->cp_pack_start;
	uint32_t footer=v->cp_start+v->cp_pack_total-1;
	bool compact=v->cp_flags&F2FS_CP_COMPACT_SUM;
	bool nodes=v->cp_flags&(F2FS_CP_UMOUNT|F2FS_CP_FASTBOOT);
	uint32_t data_end;
	int r;
	if(!tx->recovery&&!(v->cp_flags&F2FS_CP_UMOUNT))return EUCLEAN;
	if(v->cp_pack_total<=2U||v->cp_pack_total>F2FS_BLOCKS_PER_SEG||
		v->cp_pack_start>=v->cp_pack_total-1U)return EUCLEAN;
	data_end=footer-(nodes?3U:0U);
	if(data_end<=start)return EUCLEAN;
	for(unsigned i=0;i<F2FS_LOG_COUNT;i++){
		bool node=i>=F2FS_HOT_NODE;
		unsigned idx=i%3;
		f2fs_log*log=&tx->logs[i];
		log->segno=optical_le32(tx->cp+(node?36:84)+4*idx);
		log->next=optical_le16(tx->cp+(node?68:116)+2*idx);
		if(tx->cp[176+i]>1)return ENOTSUP;
		if(log->segno>=v->segment_count_main||log->next>F2FS_BLOCKS_PER_SEG)return EUCLEAN;
		for(unsigned j=0;j<i;j++)if(log->segno==tx->logs[j].segno)return EUCLEAN;
		log->summary[F2FS_SUM_TYPE]=node;
	}
	if(!compact){
		if(data_end-start!=3U)return EUCLEAN;
		for(unsigned i=0;i<3;i++)
			if((r=load_summary(tx,start+i,&tx->logs[i],false)))return r;
	}else{
		uint8_t*buf=malloc(F2FS_BLOCK_SIZE);
		uint32_t page=start;
		unsigned at=2U*F2FS_SUM_JOURNAL_SIZE;
		if(!buf)return ENOMEM;
		r=f2fs_tx_read_block(tx,page,buf);
		for(unsigned i=0;!r&&i<3;i++){
			f2fs_log*log=&tx->logs[i];
			unsigned entries=tx->cp[176+i]?F2FS_BLOCKS_PER_SEG:log->next;
			for(unsigned j=0;j<entries;j++){
				if(at+F2FS_SUMMARY_SIZE>F2FS_SUM_TYPE){
					at=0;
					if(++page>=data_end){r=EUCLEAN;break;}
					if((r=f2fs_tx_read_block(tx,page,buf)))break;
				}
				memcpy(log->summary+j*F2FS_SUMMARY_SIZE,buf+at,F2FS_SUMMARY_SIZE);
				at+=F2FS_SUMMARY_SIZE;
			}
		}
		f2fs_free(buf,F2FS_BLOCK_SIZE);
		if(r)return r;
	}
	if(nodes){
		for(unsigned i=3;i<F2FS_LOG_COUNT;i++)
			if((r=load_summary(tx,footer-6+i,&tx->logs[i],true)))return r;
	}else{
		for(unsigned i=3;i<F2FS_LOG_COUNT;i++)
			if((r=load_node_summary(tx,&tx->logs[i],i)))return r;
	}
	return 0;
}

static int rotate(f2fs_tx*tx,unsigned type){
	f2fs_log*log=&tx->logs[type];
	f2fs_volume*v=tx->v;
	uint32_t max=(tx->limit-v->main_blkaddr)/F2FS_BLOCKS_PER_SEG;
	for(uint32_t seg=0;seg<max;seg++){
		if(current(tx,seg)||reserved(tx,seg))continue;
		f2fs_sit_entry live,stable;
		int r=f2fs_tx_get_sit(tx,seg,&live);
		if(r)return r;
		if(live.vblocks&F2FS_SIT_VBLOCKS_MASK)continue;
		if((r=f2fs_sit_lookup(tx->super,seg,&stable)))return r;
		if(stable.vblocks&F2FS_SIT_VBLOCKS_MASK)continue;
		uint32_t base=v->main_blkaddr+seg*F2FS_BLOCKS_PER_SEG;
		if(tx->super->write_context){
			unsigned off=0;
			while(off<F2FS_BLOCKS_PER_SEG&&!f2fs_guard_old_live(tx->super,base+off))off++;
			if(off!=F2FS_BLOCKS_PER_SEG)continue;
		}
		uint32_t addr=v->ssa_blkaddr+log->segno;
		f2fs_write_page*p=f2fs_tx_page(tx,F2FS_TX_SSA,addr,true);
		if(!p)return ENOMEM;
		p->address=addr;
		memcpy(p->raw,log->summary,F2FS_BLOCK_SIZE);
		if((r=f2fs_tx_get_sit(tx,log->segno,&live)))return r;
		uint32_t free_segs=optical_le32(tx->cp+32);
		if(live.vblocks&F2FS_SIT_VBLOCKS_MASK){
			if(!free_segs)return EUCLEAN;
			f2fs_put32(tx->cp+32,free_segs-1);
		}
		log->segno=seg;
		log->next=0;
		tx->cp[176+type]=0;
		memzero(log->summary,F2FS_BLOCK_SIZE);
		log->summary[F2FS_SUM_TYPE]=type>=F2FS_HOT_NODE;
		f2fs_sit_entry new_entry={.vblocks=(uint16_t)(type<<10)};
		return f2fs_tx_set_sit(tx,seg,&new_entry);
	}
	return ENOSPC;
}

int f2fs_tx_rotate_logs(f2fs_tx*tx){
	if(!tx)return EINVAL;
	uint32_t limit=(tx->limit-tx->v->main_blkaddr)/F2FS_BLOCKS_PER_SEG;
	for(unsigned i=0;i<F2FS_LOG_COUNT;i++)if(tx->logs[i].segno>=limit){
		int r=rotate(tx,i);
		if(r)return tx->error=r;
	}
	return 0;
}

int f2fs_tx_rotate_recovery(f2fs_tx*tx){
	if(!tx)return EINVAL;
	for(unsigned i=0;i<F2FS_LOG_COUNT;i++){
		f2fs_log*log=&tx->logs[i];
		if(reserved(tx,log->segno)||tx->cp[176+i]||log->next==F2FS_BLOCKS_PER_SEG){
			int r=rotate(tx,i);
			if(r)return r;
		}
	}
	return 0;
}

int f2fs_tx_allocate(f2fs_tx*tx,const f2fs_block_owner*owner,uint32_t*address){
	f2fs_volume*v=tx->v;
	unsigned type=owner->log;
	if(type>=F2FS_LOG_COUNT)return EINVAL;
	f2fs_log*log=&tx->logs[type];
	uint32_t max=(tx->limit-tx->v->main_blkaddr)/F2FS_BLOCKS_PER_SEG;
	uint64_t count=optical_le64(tx->cp+16);
	uint64_t usable=optical_le64(tx->cp+8);
	if(tx->v->root_reserved&&task_current()&&task_current()->euid)
		usable-=MIN(usable,tx->v->root_reserved);
	if(count>=usable)return ENOSPC;
	int r;
	while(log->next<F2FS_BLOCKS_PER_SEG&&f2fs_guard_old_live(tx->super,v->main_blkaddr+log->segno*F2FS_BLOCKS_PER_SEG+log->next))
		log->next++;
	if(log->segno>=max||log->next==F2FS_BLOCKS_PER_SEG||reserved(tx,log->segno))
		if((r=rotate(tx,type)))return r;
	f2fs_sit_entry entry;
	if((r=f2fs_tx_get_sit(tx,log->segno,&entry)))return r;
	f2fs_sit_entry stable;
	if((r=f2fs_sit_lookup(tx->super,log->segno,&stable)))return r;
	if(f2fs_test_bit(log->next,stable.valid))return EUCLEAN;
	if(f2fs_test_bit(log->next,entry.valid))return EUCLEAN;
	if((entry.vblocks&F2FS_SIT_VBLOCKS_MASK)&&entry.vblocks>>10!=type)return EUCLEAN;
	entry.vblocks=(type<<10)+1+(entry.vblocks&F2FS_SIT_VBLOCKS_MASK);
	entry.valid[log->next/8]|=0x80U>>(log->next%8);
	if((r=f2fs_tx_set_sit(tx,log->segno,&entry)))return r;
	uint8_t*s=log->summary+log->next*F2FS_SUMMARY_SIZE;
	f2fs_put32(s,owner->nid);s[4]=owner->version;f2fs_put16(s+5,owner->slot);
	*address=tx->v->main_blkaddr+log->segno*F2FS_BLOCKS_PER_SEG+log->next++;
	while(log->next<F2FS_BLOCKS_PER_SEG&&(f2fs_test_bit(log->next,entry.valid)||
		f2fs_test_bit(log->next,stable.valid)||
		f2fs_guard_old_live(tx->super,v->main_blkaddr+log->segno*F2FS_BLOCKS_PER_SEG+log->next)))log->next++;
	f2fs_put64(tx->cp+16,count+1);
	return log->next==F2FS_BLOCKS_PER_SEG?rotate(tx,type):0;
}

int f2fs_tx_invalidate(f2fs_tx*tx,uint32_t address){
	f2fs_volume*v=tx->v;
	if(address<v->main_blkaddr||address>=v->block_count)return EUCLEAN;
	uint32_t index=address-v->main_blkaddr,seg=index/F2FS_BLOCKS_PER_SEG;
	unsigned off=index%F2FS_BLOCKS_PER_SEG;
	f2fs_sit_entry entry;
	int r=f2fs_tx_get_sit(tx,seg,&entry);
	if(r)return r;
	if(!f2fs_test_bit(off,entry.valid)||!optical_le64(tx->cp+16))return EUCLEAN;
	entry.valid[off/8]&=~(0x80U>>(off%8));
	entry.vblocks--;
	if((r=f2fs_tx_set_sit(tx,seg,&entry)))return r;
	f2fs_put64(tx->cp+16,optical_le64(tx->cp+16)-1);
	if(!(entry.vblocks&F2FS_SIT_VBLOCKS_MASK)&&!current(tx,seg))
		f2fs_put32(tx->cp+32,optical_le32(tx->cp+32)+1);
	return 0;
}
