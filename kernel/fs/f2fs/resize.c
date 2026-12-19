/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "resize.h"
#include "writer-private.h"

int f2fs_shrink_replay(optical_super*super,const uint8_t*old,
	const uint8_t*primary,const uint8_t*secondary,uint8_t*result){
	f2fs_volume*v=f2fs_volume_of(super);
	if(v->cp_pack_total>=F2FS_BLOCKS_PER_SEG)return EUCLEAN;
	uint8_t*record=malloc(F2FS_BLOCK_SIZE);
	if(!record)return ENOMEM;
	const uint8_t*sb=record+24;
	uint64_t offset=(uint64_t)(v->cp_start+v->cp_pack_total)*F2FS_BLOCK_SIZE;
	int r=optical_read(super,offset,record,F2FS_BLOCK_SIZE);
	if(r)goto out;
	uint32_t old_crc=optical_le32(record+16);
	if(optical_le64(record)!=F2FS_SHRINK_RECORD||
		optical_le32(record+F2FS_CP_CHECKSUM)!=f2fs_crc32(F2FS_MAGIC,record,F2FS_CP_CHECKSUM)||
		optical_le64(record+8)!=optical_le64(v->cp)||
		optical_le32(record+20)!=optical_le32(v->cp+optical_le32(v->cp+164))){
		r=EUCLEAN;
		goto out;
	}
	bool old_matches=old_crc==f2fs_crc32(F2FS_MAGIC,old,F2FS_SUPER_CRC_OFFSET);
	bool old_replaced=!memcmp(old,sb,F2FS_SUPER_SIZE);
	if(!old_matches&&!old_replaced){
		if(!secondary){r=EUCLEAN;goto out;}
		old_matches=old_crc==f2fs_crc32(F2FS_MAGIC,secondary,F2FS_SUPER_CRC_OFFSET);
		old_replaced=!memcmp(secondary,sb,F2FS_SUPER_SIZE);
		if(!old_matches&&!old_replaced){r=EUCLEAN;goto out;}
	}
	uint64_t segments=optical_le32(sb+68),sections=optical_le32(sb+44);
	uint64_t end=v->main_blkaddr+segments*F2FS_BLOCKS_PER_SEG;
	uint64_t reserved=(uint64_t)optical_le32(v->cp+28)*F2FS_BLOCKS_PER_SEG;
	if(optical_le32(sb)!=F2FS_MAGIC||memcmp(sb+108,v->uuid,sizeof(v->uuid))||
		optical_le32(sb+92)!=v->main_blkaddr||optical_le32(sb+76)!=v->cp_blkaddr||
		!segments||segments>v->segment_count_main||sections*v->segs_per_sec!=segments||
		optical_le64(sb+36)!=end||end>v->block_count||
		v->user_block_count+reserved!=segments*F2FS_BLOCKS_PER_SEG||
		optical_le32(v->cp+32)>=segments){
		r=EUCLEAN;
		goto out;
	}
	for(unsigned i=0;i<3;i++)if(optical_le32(v->cp+36+i*4)>=segments||
		optical_le32(v->cp+84+i*4)>=segments){r=EUCLEAN;goto out;}
	if(!secondary||memcmp(secondary,sb,F2FS_SUPER_SIZE))
		r=f2fs_write_super(super,sb,1);
	if(!r&&(!primary||memcmp(primary,sb,F2FS_SUPER_SIZE)))
		r=f2fs_write_super(super,sb,0);
	if(!r)memcpy(result,sb,F2FS_SUPER_SIZE);
out:
	free(record);
	return r;
}

static int evacuate_section(optical_super*super,f2fs_tx*tx,uint32_t first){
	f2fs_volume*volume=f2fs_volume_of(super);
	uint32_t end=first+volume->segs_per_sec;
	for(uint32_t seg=first;seg<end;seg++){
		f2fs_sit_entry entry;
		int error=f2fs_sit_lookup(super,seg,&entry);
		if(error)return error;
		if(!(entry.vblocks&F2FS_SIT_VBLOCKS_MASK))continue;
		uint32_t base=volume->main_blkaddr+seg*F2FS_BLOCKS_PER_SEG;
		for(unsigned offset=0;offset<F2FS_BLOCKS_PER_SEG;offset++){
			f2fs_block_owner owner;
			if(!f2fs_test_bit(offset,entry.valid))continue;
			uint32_t block=base+offset;
			error=f2fs_tx_owner(tx,block,&owner);
			/* Moving data can already have moved a node in this section. */
			if(error==ENOENT)continue;
			if(error)return error;
			if((unsigned)owner.log>=F2FS_LOG_COUNT)return EUCLEAN;
			/* Preserve ciphertext without requiring the file key. */
			error=f2fs_tx_relocate_raw(tx,block,&owner);
			if(error)return error;
		}
	}
	return 0;
}

static int evacuate_tail(optical_super*super,const f2fs_resize_layout*plan){
	f2fs_volume*volume=f2fs_volume_of(super);
	for(uint32_t first=plan->main_segments;first<volume->segment_count_main;
		first+=volume->segs_per_sec){
		f2fs_tx*tx;
		int error=f2fs_tx_begin(super,plan->main_end,&tx);
		if(error)return error;
		error=f2fs_tx_rotate_logs(tx);
		if(!error)error=evacuate_section(super,tx,first);
		if(error)f2fs_tx_abort(tx);
		else error=f2fs_tx_commit(tx);
		if(error)return error;
	}
	return 0;
}

int f2fs_resize_commit(optical_super*super,uint32_t sections,
	uint32_t reserve_root){
	f2fs_resize_layout planned;
	f2fs_tx*tx;
	f2fs_volume*volume;
	int error;
	if(!super)return EINVAL;
	volume=f2fs_volume_of(super);
	if(!volume)return EINVAL;
	error=f2fs_resize_layout_plan(volume,super->bytes/F2FS_BLOCK_SIZE,
		sections,reserve_root,&planned);
	if(error)return error;
	if(sections==volume->section_count)return 0;
	if((error=f2fs_resize_preflight(super,sections,reserve_root)))return error;
	if((error=evacuate_tail(super,&planned)))return error;
	error=f2fs_tx_begin(super,planned.main_end,&tx);
	if(error)return error;
	f2fs_resize_geometry geometry={
		.block_count=planned.blocks,.user_block_count=planned.user_blocks,
		.main_segments=planned.main_segments,.sections=planned.sections,
	};
	error=f2fs_tx_set_geometry(tx,&geometry);
	if(!error)return f2fs_tx_commit(tx);
	f2fs_tx_abort(tx);
	return error;
}

int f2fs_resize_check(optical_super*super,uint64_t target_blocks){
	f2fs_volume*volume=f2fs_volume_of(super);
	f2fs_resize_layout plan;
	f2fs_tx*tx;
	int error;
	if(!super||!volume||!target_blocks)return EINVAL;
	error=f2fs_resize_layout_target(volume,
		(uint64_t)super->bytes/F2FS_BLOCK_SIZE,
		target_blocks,volume->root_reserved,&plan);
	if(error)return error;
	if(plan.main_segments<volume->segment_count_main){
		error=f2fs_resize_preflight(super,plan.sections,volume->root_reserved);
		if(error)return error;
	}
	error=f2fs_tx_begin(super,0,&tx);
	if(error)return error;
	f2fs_resize_geometry target={
		.block_count=plan.blocks,.user_block_count=plan.user_blocks,
		.main_segments=plan.main_segments,.sections=plan.sections,
	};
	error=f2fs_tx_set_geometry(tx,&target);
	f2fs_tx_abort(tx);
	return error;
}

int f2fs_resize_commit_target(optical_super*super,uint64_t target_blocks){
	f2fs_resize_layout planned;
	f2fs_tx*tx;
	f2fs_volume*volume;
	uint32_t limit=0;
	int error;
	if(!super)return EINVAL;
	volume=f2fs_volume_of(super);
	if(!volume||!target_blocks)return EINVAL;
	error=f2fs_resize_layout_target(volume,
		(uint64_t)super->bytes/F2FS_BLOCK_SIZE,
		target_blocks,volume->root_reserved,&planned);
	if(error)return error;
	if(target_blocks==volume->block_count)return 0;
	if(planned.main_segments<volume->segment_count_main){
		if((error=f2fs_resize_preflight(super,planned.sections,
			volume->root_reserved)))return error;
		limit=planned.main_end;
		if((error=evacuate_tail(super,&planned)))return error;
	}
	error=f2fs_tx_begin(super,limit,&tx);
	if(error)return error;
	f2fs_resize_geometry geometry={
		.block_count=planned.blocks,.user_block_count=planned.user_blocks,
		.main_segments=planned.main_segments,.sections=planned.sections,
	};
	error=f2fs_tx_set_geometry(tx,&geometry);
	if(!error)return f2fs_tx_commit(tx);
	f2fs_tx_abort(tx);
	return error;
}
