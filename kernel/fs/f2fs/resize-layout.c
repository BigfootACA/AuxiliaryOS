/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "resize.h"
#include "writer-private.h"

static uint32_t f2fs_resize_log_segment(const f2fs_volume*volume,unsigned type){
	return optical_le32(volume->cp+(type>=F2FS_HOT_NODE?36:84)+4*(type%3));
}

static uint16_t f2fs_resize_log_next(const f2fs_volume*volume,unsigned type){
	return optical_le16(volume->cp+(type>=F2FS_HOT_NODE?68:116)+2*(type%3));
}

static bool f2fs_resize_current_log(const f2fs_volume*volume,uint32_t segment){
	for(unsigned i=0;i<F2FS_LOG_COUNT;i++)
		if(f2fs_resize_log_segment(volume,i)==segment)return true;
	return false;
}

static int f2fs_resize_log_free_slots(optical_super*super,
	const f2fs_volume*volume,uint32_t limit,unsigned type,uint64_t*slots){
	f2fs_sit_entry entry;
	uint32_t segment=f2fs_resize_log_segment(volume,type);
	uint16_t next=f2fs_resize_log_next(volume,type);
	if(next>F2FS_BLOCKS_PER_SEG)return EUCLEAN;
	if(segment>=limit){*slots=0;return 0;}
	int error=f2fs_sit_lookup(super,segment,&entry);
	if(error)return error;
	*slots=0;
	for(unsigned offset=next;offset<F2FS_BLOCKS_PER_SEG;offset++)
		if(!f2fs_test_bit(offset,entry.valid))(*slots)++;
	return 0;
}

static int f2fs_resize_tail_allocations(optical_super*super,
	const f2fs_volume*volume,const f2fs_resize_layout*plan,
	uint64_t allocations[F2FS_LOG_COUNT]){
	for(uint32_t segment=plan->main_segments;
		segment<volume->segment_count_main;segment++){
		f2fs_sit_entry entry;
		int error=f2fs_sit_lookup(super,segment,&entry);
		if(error)return error;
		uint32_t valid=entry.vblocks&F2FS_SIT_VBLOCKS_MASK;
		unsigned type=entry.vblocks>>10;
		if(type>=F2FS_LOG_COUNT)return EUCLEAN;
		if(type>=F2FS_HOT_NODE||!valid)continue;
		if(allocations[type]>UINT64_MAX-valid||
			allocations[F2FS_HOT_NODE]>UINT64_MAX-valid||
			allocations[F2FS_COLD_NODE]>UINT64_MAX-(uint64_t)valid*3U)
			return EOVERFLOW;
		allocations[type]+=valid;
		/* Each data update can dirty its inode and three indirect nodes. */
		allocations[F2FS_HOT_NODE]+=valid;
		allocations[F2FS_COLD_NODE]+=(uint64_t)valid*3U;
	}
	return 0;
}

int f2fs_resize_layout_plan(const f2fs_volume*volume,uint64_t mapped_blocks,
	uint32_t sections,uint32_t reserve_root,f2fs_resize_layout*out){
	uint64_t section_blocks,old_main_blocks,old_end;
	uint64_t metadata_blocks,new_main_blocks,new_segments,reserve;
	uint64_t sit_capacity,ssa_capacity;
	uint32_t reserved_segs,overprovision_segs;
	if(!volume||!out||!volume->cp||!sections||sections>volume->section_count)
		return EINVAL;
	if(!(volume->cp_flags&F2FS_CP_UMOUNT)||
		(volume->cp_flags&~(F2FS_CP_UMOUNT|F2FS_CP_COMPACT_SUM|F2FS_CP_NAT_BITS|
		F2FS_CP_LARGE_NAT_BITMAP|0x340U)))
		return EUCLEAN;
	if(!volume->segs_per_sec||!volume->section_count||
		(uint64_t)volume->section_count*volume->segs_per_sec!=
		volume->segment_count_main||volume->segment0_blkaddr>volume->main_blkaddr||
		volume->ssa_blkaddr>=volume->main_blkaddr)return EUCLEAN;
	section_blocks=(uint64_t)volume->segs_per_sec*F2FS_BLOCKS_PER_SEG;
	old_main_blocks=(uint64_t)volume->segment_count_main*F2FS_BLOCKS_PER_SEG;
	old_end=volume->main_blkaddr+old_main_blocks;
	metadata_blocks=volume->main_blkaddr-volume->segment0_blkaddr;
	if(metadata_blocks%F2FS_BLOCKS_PER_SEG||old_end>volume->block_count||
		volume->block_count-old_end>=section_blocks||
		volume->block_count>mapped_blocks||volume->block_count>=F2FS_COMPRESS_ADDR)
		return EUCLEAN;
	new_main_blocks=(uint64_t)sections*section_blocks;
	new_segments=new_main_blocks/F2FS_BLOCKS_PER_SEG;
	if(!new_segments)return ENOSPC;
	sit_capacity=(uint64_t)volume->sit_blocks*F2FS_SIT_ENTRY_PER_BLOCK;
	ssa_capacity=volume->main_blkaddr-volume->ssa_blkaddr;
	if(volume->segment_count_main>sit_capacity||
		volume->segment_count_main>ssa_capacity)return EUCLEAN;
	reserved_segs=optical_le32(volume->cp+F2FS_CP_RESERVED_SEGS);
	overprovision_segs=optical_le32(volume->cp+F2FS_CP_OVERPROVISION_SEGS);
	if(!reserved_segs||reserved_segs>overprovision_segs||
		volume->user_block_count>=old_main_blocks||
		volume->valid_block_count>volume->user_block_count)return EUCLEAN;
	reserve=old_main_blocks-volume->user_block_count;
	if(reserve!=(uint64_t)overprovision_segs*F2FS_BLOCKS_PER_SEG)return EUCLEAN;
	if(new_main_blocks<=reserve)return ENOSPC;
	if(sections<volume->section_count&&
		volume->valid_block_count+(uint64_t)reserved_segs*F2FS_BLOCKS_PER_SEG+
		reserve_root>new_main_blocks-reserve)return ENOSPC;
	*out=(f2fs_resize_layout){
		.blocks=volume->main_blkaddr+new_main_blocks,
		.user_blocks=new_main_blocks-reserve,
		.sections=sections,
		.segments=(uint32_t)(metadata_blocks/F2FS_BLOCKS_PER_SEG+new_segments),
		.main_segments=(uint32_t)new_segments,
		.main_end=(uint32_t)(volume->main_blkaddr+new_main_blocks),
		.reserve_root=reserve_root,
	};
	return 0;
}

int f2fs_resize_preflight(optical_super*super,uint32_t sections,
	uint32_t reserve_root){
	f2fs_volume*volume=f2fs_volume_of(super);
	f2fs_resize_layout plan;
	uint64_t free_segments,required_rotations,log_segments;
	uint64_t allocations[F2FS_LOG_COUNT]={0};
	uint32_t orphan_pages;
	if(!volume||!super)return EINVAL;
	if(volume->orphan_count)return ENOSPC;
	int error=f2fs_resize_layout_plan(volume,super->bytes/F2FS_BLOCK_SIZE,
		sections,reserve_root,&plan);
	if(error)return error;
	orphan_pages=f2fs_orphan_page_count(volume->orphan_count);
	uint32_t checkpoint_summaries,checkpoint_pack,checkpoint_required;
	if((error=f2fs_checkpoint_pack_size(volume->cp_payload,orphan_pages,true,
		&checkpoint_summaries,&checkpoint_pack,&checkpoint_required)))return error;
	if(checkpoint_required>F2FS_BLOCKS_PER_SEG)
		return ENOSPC;
	log_segments=0;
	for(unsigned i=0;i<F2FS_LOG_COUNT;i++){
		uint32_t segment=f2fs_resize_log_segment(volume,i);
		if(segment>=volume->segment_count_main)return EUCLEAN;
		for(unsigned j=0;j<i;j++)
			if(f2fs_resize_log_segment(volume,j)==segment)return EUCLEAN;
		if(segment>=plan.main_segments)log_segments++;
	}
	if((error=f2fs_resize_tail_allocations(super,volume,&plan,allocations)))
		return error;
	required_rotations=log_segments;
	for(unsigned i=0;i<F2FS_LOG_COUNT;i++){
		uint64_t slots,need,rotations;
		if((error=f2fs_resize_log_free_slots(super,volume,plan.main_segments,
			i,&slots)))return error;
		need=allocations[i]>slots?allocations[i]-slots:0;
		rotations=(need+F2FS_BLOCKS_PER_SEG-1U)/F2FS_BLOCKS_PER_SEG;
		if(required_rotations>UINT64_MAX-rotations)return EOVERFLOW;
		required_rotations+=rotations;
	}
	free_segments=0;
	for(uint32_t seg=0;seg<plan.main_segments;seg++){
		if(f2fs_resize_current_log(volume,seg))continue;
		f2fs_sit_entry entry;
		if((error=f2fs_sit_lookup(super,seg,&entry)))return error;
		if(!(entry.vblocks&F2FS_SIT_VBLOCKS_MASK))free_segments++;
	}
	if(free_segments<required_rotations)
		return ENOSPC;
	return 0;
}
