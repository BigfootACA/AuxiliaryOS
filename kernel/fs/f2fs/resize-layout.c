/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "resize.h"
#include "writer-private.h"

static uint32_t f2fs_resize_log_segment(const f2fs_volume*volume,unsigned type){
	return optical_le32(volume->cp+(type>=F2FS_HOT_NODE?36:84)+4*(type%3));
}

static uint16_t f2fs_resize_log_next(const f2fs_volume*volume,unsigned type){
	return optical_le16(volume->cp+(type>=F2FS_HOT_NODE?68:116)+2*(type%3));
}

typedef struct f2fs_resize_sim_log{
	uint32_t segno;
	uint16_t next;
	f2fs_sit_entry entry;
}f2fs_resize_sim_log;

typedef struct f2fs_resize_sim{
	uint32_t limit;
	uint8_t*available;
	f2fs_resize_sim_log logs[F2FS_LOG_COUNT];
}f2fs_resize_sim;

static bool f2fs_resize_sim_current(const f2fs_resize_sim*sim,uint32_t segno){
	for(unsigned i=0;i<F2FS_LOG_COUNT;i++)
		if(sim->logs[i].segno==segno)return true;
	return false;
}

/* rotate() selects an empty segment below the new main-area limit. The
 * selected segment becomes a current log; an old empty log below the limit
 * becomes available again when it is rotated away. */
static int f2fs_resize_sim_rotate(f2fs_resize_sim*sim,unsigned type){
	f2fs_resize_sim_log*log=&sim->logs[type];
	uint32_t selected=sim->limit;
	for(uint32_t seg=0;seg<sim->limit;seg++)
		if(sim->available[seg]&&!f2fs_resize_sim_current(sim,seg)){
			selected=seg;
			break;
		}
	if(selected==sim->limit)return ENOSPC;
	sim->available[selected]=0;
	uint32_t old=log->segno;
	if(old<sim->limit&&!(log->entry.vblocks&F2FS_SIT_VBLOCKS_MASK))
		sim->available[old]=1;
	log->segno=selected;
	log->next=0;
	memzero(&log->entry,sizeof(log->entry));
	log->entry.vblocks=(uint16_t)(type<<10);
	return 0;
}

/* This is deliberately the same state machine as f2fs_tx_allocate(): the
 * post-fill rotate is part of the allocation's cost even when no later
 * block uses that log. */
static int f2fs_resize_sim_allocate(f2fs_resize_sim*sim,unsigned type){
	f2fs_resize_sim_log*log=&sim->logs[type];
	int error;
	if(log->segno>=sim->limit||log->next==F2FS_BLOCKS_PER_SEG){
		if((error=f2fs_resize_sim_rotate(sim,type)))return error;
	}
	if(log->next>=F2FS_BLOCKS_PER_SEG||f2fs_test_bit(log->next,log->entry.valid))
		return EUCLEAN;
	if(log->entry.vblocks&F2FS_SIT_VBLOCKS_MASK&&
		log->entry.vblocks>>10!=type)return EUCLEAN;
	log->entry.vblocks=(uint16_t)(type<<10)+
		1+(log->entry.vblocks&F2FS_SIT_VBLOCKS_MASK);
	log->entry.valid[log->next/8U]|=0x80U>>(log->next%8U);
	log->next++;
	while(log->next<F2FS_BLOCKS_PER_SEG&&
		f2fs_test_bit(log->next,log->entry.valid))log->next++;
	if(log->next==F2FS_BLOCKS_PER_SEG)
		return f2fs_resize_sim_rotate(sim,type);
	return 0;
}

static int f2fs_resize_sim_init(f2fs_resize_sim*sim,optical_super*super,
	const f2fs_volume*volume,uint32_t limit){
	if(!sim||!super||!volume)return EINVAL;
	*sim=(f2fs_resize_sim){.limit=limit};
	if(!limit)return EINVAL;
	if(!(sim->available=calloc(limit,sizeof(*sim->available))))
		return ENOMEM;
	for(unsigned i=0;i<F2FS_LOG_COUNT;i++){
		f2fs_resize_sim_log*log=&sim->logs[i];
		log->segno=f2fs_resize_log_segment(volume,i);
		log->next=f2fs_resize_log_next(volume,i);
		if(log->segno>=volume->segment_count_main||
			log->next>F2FS_BLOCKS_PER_SEG){
			f2fs_free(sim->available,limit);
			sim->available=NULL;
			return EUCLEAN;
		}
		for(unsigned j=0;j<i;j++)if(log->segno==sim->logs[j].segno){
			f2fs_free(sim->available,limit);
			sim->available=NULL;
			return EUCLEAN;
		}
		int error=f2fs_sit_lookup(super,log->segno,&log->entry);
		if(error){
			f2fs_free(sim->available,limit);
			sim->available=NULL;
			return error;
		}
	}
	for(uint32_t seg=0;seg<limit;seg++){
		if(f2fs_resize_sim_current(sim,seg))continue;
		f2fs_sit_entry entry;
		int error=f2fs_sit_lookup(super,seg,&entry);
		if(error){
			f2fs_free(sim->available,limit);
			sim->available=NULL;
			return error;
		}
		if(!(entry.vblocks&F2FS_SIT_VBLOCKS_MASK))
			sim->available[seg]=1;
	}
	return 0;
}

static int f2fs_resize_summary(optical_super*super,const f2fs_volume*volume,
	uint32_t segment,uint32_t offset,unsigned type,
	uint8_t summary[F2FS_SUMMARY_SIZE]){
	uint32_t log_type=F2FS_LOG_COUNT;
	for(unsigned i=0;i<F2FS_LOG_COUNT;i++)
		if(f2fs_resize_log_segment(volume,i)==segment){log_type=i;break;}
	uint64_t address;
	if(log_type<F2FS_LOG_COUNT){
		if(log_type!=type)return EUCLEAN;
		if(type<F2FS_HOT_NODE&&(volume->cp_flags&F2FS_CP_COMPACT_SUM))
			return ENOTSUP;
		uint64_t end=(uint64_t)volume->cp_start+volume->cp_pack_total;
		if(!volume->cp_pack_total||end<7U)return EIO;
		address=end-1U-6U+log_type;
	}else address=(uint64_t)volume->ssa_blkaddr+segment;
	uint8_t*block=malloc(F2FS_BLOCK_SIZE);
	if(!block)return ENOMEM;
	int error=optical_read(super,address*F2FS_BLOCK_SIZE,block,F2FS_BLOCK_SIZE);
	if(!error&&block[F2FS_SUM_TYPE]!=(type>=F2FS_HOT_NODE))error=EUCLEAN;
	if(!error)memcpy(summary,block+offset*F2FS_SUMMARY_SIZE,F2FS_SUMMARY_SIZE);
	f2fs_free(block,F2FS_BLOCK_SIZE);
	return error;
}

/* Resolve the destination selected by f2fs_tx_relocate_raw(). A failed
 * inspection is handled by the caller with all possible destinations, which
 * keeps preflight conservative when a damaged metadata path cannot be proved. */
static int f2fs_resize_block_destination(optical_super*super,
	const f2fs_volume*volume,uint32_t block,unsigned source,
	f2fs_log_type*destination){
	uint32_t segment=(block-volume->main_blkaddr)/F2FS_BLOCKS_PER_SEG;
	uint32_t offset=(block-volume->main_blkaddr)%F2FS_BLOCKS_PER_SEG;
	uint8_t summary[F2FS_SUMMARY_SIZE];
	f2fs_nat_entry nat;
	int error=f2fs_resize_summary(super,volume,segment,offset,source,summary);
	if(error)return error;
	uint32_t nid=optical_le32(summary);
	if((error=f2fs_nat_lookup(super,nid,&nat)))return error;
	if(!nat.ino||!nat.block)return EIO;
	if(source>=F2FS_HOT_NODE){
		if(nat.block!=block)return EIO;
		uint8_t*node=malloc(F2FS_BLOCK_SIZE);
		if(!node)return ENOMEM;
		error=f2fs_node_read(super,nat.ino,node);
		f2fs_free(node,F2FS_BLOCK_SIZE);
		if(error)return error;
		*destination=nat.ino==nid?F2FS_HOT_NODE:F2FS_COLD_NODE;
		return 0;
	}
	uint8_t*inode=malloc(F2FS_BLOCK_SIZE);
	if(!inode)return ENOMEM;
	error=f2fs_node_read(super,nat.ino,inode);
	if(!error){
		uint16_t mode=optical_le16(inode);
		bool encrypted=(S_ISREG(mode)||S_ISLNK(mode))&&(inode[2]&4U);
		*destination=encrypted?(f2fs_log_type)source:
			(S_ISDIR(mode)?F2FS_HOT_DATA:F2FS_WARM_DATA);
	}
	f2fs_free(inode,F2FS_BLOCK_SIZE);
	return error;
}

static unsigned f2fs_resize_unknown_destinations(unsigned source,
	f2fs_log_type destinations[F2FS_LOG_COUNT]){
	unsigned count=0;
	if(source>=F2FS_HOT_NODE){
		destinations[count++]=F2FS_HOT_NODE;
		destinations[count++]=F2FS_COLD_NODE;
		return count;
	}
	destinations[count++]=(f2fs_log_type)source;
	if(source!=F2FS_HOT_DATA)destinations[count++]=F2FS_HOT_DATA;
	if(source!=F2FS_WARM_DATA)destinations[count++]=F2FS_WARM_DATA;
	return count;
}

static int f2fs_resize_sim_tail(optical_super*super,
	const f2fs_volume*volume,const f2fs_resize_layout*plan,
	f2fs_resize_sim*sim){
	bool first=true;
	for(uint32_t segment=plan->main_segments;
		segment<volume->segment_count_main;segment++){
		f2fs_sit_entry entry;
		int error=f2fs_sit_lookup(super,segment,&entry);
		if(error)return error;
		uint32_t valid=entry.vblocks&F2FS_SIT_VBLOCKS_MASK;
		if(!first&&!valid)continue;
		if(first){
			for(unsigned i=0;i<F2FS_LOG_COUNT;i++)
				if(sim->logs[i].segno>=plan->main_segments&&
					(error=f2fs_resize_sim_rotate(sim,i)))return error;
			first=false;
		}
		uint64_t data_blocks=0;
		uint64_t node_hot=0,node_cold=0;
		for(unsigned offset=0;offset<F2FS_BLOCKS_PER_SEG;offset++){
			if(!f2fs_test_bit(offset,entry.valid))continue;
			unsigned source=entry.vblocks>>10;
			if(source>=F2FS_LOG_COUNT)return EUCLEAN;
			uint32_t block=volume->main_blkaddr+
				segment*F2FS_BLOCKS_PER_SEG+offset;
			f2fs_log_type destination;
			if(source>=F2FS_HOT_NODE){
				error=f2fs_resize_block_destination(super,volume,block,
					source,&destination);
				if(error){
					/* A node is placed as either HOT_NODE or COLD_NODE. */
					if(++node_hot==UINT64_MAX||++node_cold==UINT64_MAX)
						return EOVERFLOW;
				}else if(destination==F2FS_HOT_NODE){
					if(node_hot==UINT64_MAX)return EOVERFLOW;
					node_hot++;
				}else if(destination==F2FS_COLD_NODE){
					if(node_cold==UINT64_MAX)return EOVERFLOW;
				}else return EUCLEAN;
				continue;
			}
			data_blocks++;
			error=f2fs_resize_block_destination(super,volume,block,source,
				&destination);
			if(error){
				f2fs_log_type destinations[F2FS_LOG_COUNT];
				unsigned count=f2fs_resize_unknown_destinations(source,destinations);
				for(unsigned i=0;i<count;i++)
					if((error=f2fs_resize_sim_allocate(sim,destinations[i])))return error;
			}else if((error=f2fs_resize_sim_allocate(sim,destination)))return error;
		}
		/* data_path() can load an inode and up to three indirect nodes for
		 * every data owner. This is an upper bound; duplicate pages only
		 * reduce the actual placement count. */
		if(data_blocks>UINT64_MAX/3U)return EOVERFLOW;
		for(uint64_t i=0;i<data_blocks;i++){
			if((error=f2fs_resize_sim_allocate(sim,F2FS_HOT_NODE)))return error;
			for(unsigned j=0;j<3;j++)
				if((error=f2fs_resize_sim_allocate(sim,F2FS_COLD_NODE)))return error;
		}
		for(uint64_t i=0;i<node_hot;i++)
			if((error=f2fs_resize_sim_allocate(sim,F2FS_HOT_NODE)))return error;
		for(uint64_t i=0;i<node_cold;i++)
			if((error=f2fs_resize_sim_allocate(sim,F2FS_COLD_NODE)))return error;
	}
	return 0;
}

static int f2fs_resize_layout_build(const f2fs_volume*volume,uint64_t mapped_blocks,
	uint32_t sections,uint32_t reserve_root,uint64_t blocks,f2fs_resize_layout*out){
	uint64_t section_blocks,old_main_blocks,old_end;
	uint64_t metadata_blocks,new_main_blocks,new_segments,reserve;
	uint64_t sit_capacity,ssa_capacity;
	uint32_t reserved_segs,overprovision_segs;
	if(!volume||!out||!volume->cp||!sections)return EINVAL;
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
	if(new_main_blocks>UINT32_MAX-volume->main_blkaddr)return EOVERFLOW;
	new_segments=new_main_blocks/F2FS_BLOCKS_PER_SEG;
	if(!new_segments)return ENOSPC;
	sit_capacity=(uint64_t)volume->sit_blocks*F2FS_SIT_ENTRY_PER_BLOCK;
	ssa_capacity=volume->main_blkaddr-volume->ssa_blkaddr;
	if(volume->segment_count_main>sit_capacity||
		volume->segment_count_main>ssa_capacity)return EUCLEAN;
	if(new_segments>sit_capacity||new_segments>ssa_capacity)return ENOTSUP;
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
		.blocks=blocks,
		.user_blocks=new_main_blocks-reserve,
		.sections=sections,
		.segments=(uint32_t)(metadata_blocks/F2FS_BLOCKS_PER_SEG+new_segments),
		.main_segments=(uint32_t)new_segments,
		.main_end=(uint32_t)(volume->main_blkaddr+new_main_blocks),
		.reserve_root=reserve_root,
	};
	return 0;
}

int f2fs_resize_layout_plan(const f2fs_volume*volume,uint64_t mapped_blocks,
	uint32_t sections,uint32_t reserve_root,f2fs_resize_layout*out){
	uint64_t section_blocks,blocks;
	if(!volume||!out||!volume->cp||!sections||sections>volume->section_count)
		return EINVAL;
	if(!volume->segs_per_sec)return EUCLEAN;
	section_blocks=(uint64_t)volume->segs_per_sec*F2FS_BLOCKS_PER_SEG;
	if((uint64_t)sections*section_blocks>UINT32_MAX-volume->main_blkaddr)
		return EOVERFLOW;
	blocks=(uint64_t)volume->main_blkaddr+(uint64_t)sections*section_blocks;
	return f2fs_resize_layout_build(volume,mapped_blocks,sections,reserve_root,
		blocks,out);
}

int f2fs_resize_layout_target(const f2fs_volume*volume,uint64_t mapped_blocks,
	uint64_t target_blocks,uint32_t reserve_root,f2fs_resize_layout*out){
	uint64_t section_blocks,sections;
	if(!volume||!out||!volume->cp||!target_blocks)return EINVAL;
	if(!volume->segs_per_sec||volume->main_blkaddr<volume->segment0_blkaddr)
		return EUCLEAN;
	section_blocks=(uint64_t)volume->segs_per_sec*F2FS_BLOCKS_PER_SEG;
	if(!section_blocks||target_blocks<=volume->main_blkaddr||
		(target_blocks-volume->main_blkaddr)%section_blocks)return EINVAL;
	if(target_blocks>mapped_blocks||target_blocks>F2FS_COMPRESS_ADDR)return ERANGE;
	sections=(target_blocks-volume->main_blkaddr)/section_blocks;
	if(!sections||sections>UINT32_MAX)return EUCLEAN;
	return f2fs_resize_layout_build(volume,mapped_blocks,(uint32_t)sections,
		reserve_root,target_blocks,out);
}

int f2fs_resize_preflight(optical_super*super,uint32_t sections,
	uint32_t reserve_root){
	f2fs_volume*volume=f2fs_volume_of(super);
	f2fs_resize_layout plan;
	f2fs_resize_sim sim;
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
	if((error=f2fs_resize_sim_init(&sim,super,volume,plan.main_segments)))
		return error;
	error=f2fs_resize_sim_tail(super,volume,&plan,&sim);
	f2fs_free(sim.available,plan.main_segments);
	return error;
}
