/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "shrink-guard.h"

#define F2FS_SHRINK_BITMAP_MAX_BYTES (64U*1024U*1024U)

typedef struct shrink_guard{
	shrink_log log;
	blk_write_fence fence[2];
	uint8_t*allowed[2],*old_live;
	unsigned active;
	uint32_t kept_segments;
	bool tail_only;
}shrink_guard;

static int shrink_bitmap_bytes(uint64_t blocks,size_t*out){
	uint64_t bytes;
	if(!out||blocks>UINT64_MAX-7U)return EOVERFLOW;
	bytes=(blocks+7U)/8U;
	if(bytes>SIZE_MAX||bytes>F2FS_SHRINK_BITMAP_MAX_BYTES)return E2BIG;
	*out=(size_t)bytes;
	return 0;
}

static void permit(uint8_t*map,uint32_t block){
	map[block/8]|=0x80U>>(block%8);
}

static bool checkpoint_summary(f2fs_volume*v,uint32_t seg){
	for(unsigned i=0;i<3;i++)
		if(optical_le32(v->cp+36+i*4)==seg||optical_le32(v->cp+84+i*4)==seg)return true;
	return false;
}

static int set_fence(optical_super*super,shrink_guard*g,unsigned which,uint32_t arm){
	blk_write_fence*fence=&g->fence[which];
	*fence=(blk_write_fence){
		.allowed=g->allowed[g->active],
		.units=g->log.identity.old_blocks,
		.unit_sectors=SHRINK_UNIT,
		.guarded_units=g->log.metadata_blocks,
		.armed_unit=arm,
		.owner=super,
	};
	int r=blk_write_fence_set(super->disk,fence);
	if(!r&&g->log.raw!=super->disk)r=blk_write_fence_set(g->log.raw,fence);
	return r;
}

static void allow_journal(shrink_guard*g,uint8_t*map){
	for(unsigned i=0;i<g->log.backup_count+2*g->log.log_count;i++)
		memset(map+g->log.segments[i]/8,0xff,F2FS_BLOCKS_PER_SEG/8);
}

int f2fs_guard_refresh(optical_super*super,bool publish_super){
	shrink_guard*g=super->write_context;
	if(!g)return 0;
	f2fs_volume*v=f2fs_volume_of(super);
	uint8_t*map=g->allowed[g->active^1U];
	memzero(map,(g->log.identity.old_blocks+7)/8);
	allow_journal(g,map);
	if(!g->tail_only){
		uint32_t cp=v->cp_blkaddr+(v->cp_start==v->cp_blkaddr?F2FS_BLOCKS_PER_SEG:0);
		memset(map+cp/8,0xff,F2FS_BLOCKS_PER_SEG/8);
		for(uint32_t i=0;i<v->sit_blocks;i++)
			permit(map,v->sit_blkaddr+i+(f2fs_test_bit(i,v->sit_bitmap)?0:v->sit_blocks));
		for(uint32_t i=0;i<v->nat_blocks;i++){
			uint32_t base=v->nat_blkaddr+i+i/F2FS_BLOCKS_PER_SEG*F2FS_BLOCKS_PER_SEG;
			permit(map,base+(f2fs_test_bit(i,v->nat_bitmap)?0:F2FS_BLOCKS_PER_SEG));
		}
		if(publish_super){permit(map,0);permit(map,1);}
		f2fs_sit_cursor cursor={.address=UINT32_MAX,.page=malloc(F2FS_BLOCK_SIZE)};
		if(!cursor.page)return ENOMEM;
		int r=0;
		for(uint32_t seg=0;seg<v->segment_count_main;seg++){
			f2fs_sit_entry sit;
			if((r=f2fs_guard_sit(super,&cursor,seg,&sit)))break;
			/* The current segment's authoritative summary is in the pack. */
			if(!(sit.vblocks&F2FS_SIT_VBLOCKS_MASK)||checkpoint_summary(v,seg))permit(map,v->ssa_blkaddr+seg);
			if(seg>=g->kept_segments)continue;
			uint32_t base=v->main_blkaddr+seg*F2FS_BLOCKS_PER_SEG;
			for(unsigned i=0;i<sizeof(sit.valid);i++)
				map[base/8+i]=~(sit.valid[i]|g->old_live[base/8+i]);
		}
		free(cursor.page);
		if(r)return r;
	}
	g->active^=1U;
	return set_fence(super,g,g->active,UINT32_MAX);
}

bool f2fs_guard_old_live(optical_super*super,uint32_t block){
	shrink_guard*g=super->write_context;
	return g&&block<g->log.identity.new_blocks&&f2fs_test_bit(block,g->old_live);
}

int f2fs_guard_write(optical_super*super,uint32_t block,const void*page){
	shrink_guard*g=super->write_context;
	int r=optical_check_media(super);
	if(r)return r;
	if(!g||block>=g->log.metadata_blocks)return blk_write_owner(super->disk,shrink_sector(block),page,F2FS_BLOCK_SIZE,super);
	if(!f2fs_test_bit(block,g->allowed[g->active]))return EROFS;
	if((r=shrink_log_append(&g->log,SHRINK_REC_INTENT,block,1,NULL)))return r;
	r=set_fence(super,g,g->active^1U,block);
	if(!r)r=blk_write_owner(super->disk,shrink_sector(block),page,F2FS_BLOCK_SIZE,super);
	int disarm=set_fence(super,g,g->active,UINT32_MAX);
	if(!r)r=disarm;
	if(!r)r=blk_flush(super->disk);
	if(r)return r;
	uint8_t hash[32],*readback=malloc(F2FS_BLOCK_SIZE);
	if(!readback)return ENOMEM;
	r=blk_read_raw(g->log.raw,shrink_sector(block),readback,F2FS_BLOCK_SIZE);
	if(!r)r=shrink_hash(readback,F2FS_BLOCK_SIZE,hash);
	if(!r)r=shrink_log_append(&g->log,SHRINK_REC_COMPLETE,block,1,hash);
	free(readback);
	return r;
}

static int check_primary(gendisk*disk,const f2fs_shrink_identity*id,uint8_t*page){
	uint8_t hash[32];
	int r=blk_read_raw(disk,0,page,F2FS_BLOCK_SIZE);
	if(!r)r=shrink_hash(page,F2FS_BLOCK_SIZE,hash);
	if(!r&&memcmp(hash,id->primary_sha256,sizeof(hash)))r=ESTALE;
	return r;
}

static int layout(optical_super*super,shrink_guard*g,f2fs_resize_layout*plan){
	f2fs_volume*v=f2fs_volume_of(super);
	const f2fs_shrink_identity*id=&g->log.identity;
	uint64_t section_size=(uint64_t)v->segs_per_sec*F2FS_BLOCKS_PER_SEG;
	if(v->orphan_count||id->old_blocks!=v->block_count||id->new_blocks<=v->main_blkaddr||
		v->main_blkaddr%F2FS_BLOCKS_PER_SEG||!section_size||(id->new_blocks-v->main_blkaddr)%section_size)return EUCLEAN;
	uint32_t sections=(id->new_blocks-v->main_blkaddr)/section_size;
	int r=f2fs_resize_layout_plan(v,super->bytes/F2FS_BLOCK_SIZE,sections,plan->reserve_root,plan);
	if(r)return r;
	g->kept_segments=plan->main_segments;
	g->log.metadata_blocks=v->main_blkaddr;
	g->log.backup_count=v->main_blkaddr/F2FS_BLOCKS_PER_SEG;
	f2fs_sit_cursor cursor={.address=UINT32_MAX,.page=malloc(F2FS_BLOCK_SIZE)};
	if(!cursor.page)return ENOMEM;
	r=check_primary(g->log.raw,id,cursor.page);
	if(!r&&super->disk!=g->log.raw)r=check_primary(super->disk,id,cursor.page);
	if(!r)r=optical_read(super,F2FS_SUPER_OFFSET,cursor.page,F2FS_SUPER_SIZE);
	for(unsigned i=2762;!r&&i<2810;i++)if(cursor.page[i])r=EUCLEAN;
	uint32_t available=0;
	/* Two packs, both superblocks, and the first import of the CP journals.
	 * A relocation allocates up to five blocks including parent nodes. Each
	 * allocation can change three SIT pages, one NAT page and one SSA page. */
	uint64_t writes=2ULL*(v->cp_payload+8)+2+2*F2FS_LOG_COUNT+1+v->sit_journal_count+v->nat_journal_count;
	for(uint32_t seg=0;!r&&seg<v->segment_count_main;seg++){
		f2fs_sit_entry entry;
		if((r=f2fs_guard_sit(super,&cursor,seg,&entry)))break;
		uint32_t block=v->main_blkaddr+seg*F2FS_BLOCKS_PER_SEG;
		if(seg<plan->main_segments){
			if(g->old_live)memcpy(g->old_live+block/8,entry.valid,sizeof(entry.valid));
			continue;
		}
		unsigned valid=entry.vblocks&F2FS_SIT_VBLOCKS_MASK;
		if(valid)writes+=25ULL*valid+v->cp_payload+8;
		if(!valid&&!checkpoint_summary(v,seg)&&available<SHRINK_MAX_SEGMENTS)g->log.segments[available++]=block;
	}
	free(cursor.page);
	if(r)return r;
	/* Each guarded shrink write appends one intent and one completion.
	 * Restore skips blocks already equal to the backup, so across any
	 * number of interrupted Recover attempts each changed metadata block
	 * consumes at most one intent and one completion. A pending intent is
	 * completed without another intent. Reserve both verification kinds. */
	uint64_t records=g->log.metadata_blocks/SHRINK_CHUNK_BLOCKS+2*writes+
		2ULL*g->log.metadata_blocks+2;
	uint64_t log_pages=1+(records+SHRINK_LOG_ENTRIES-1)/SHRINK_LOG_ENTRIES;
	uint64_t log_segs=(log_pages+F2FS_BLOCKS_PER_SEG-1)/F2FS_BLOCKS_PER_SEG;
	if(g->log.backup_count+2*log_segs>available)return ENOBUFS;
	g->log.log_count=log_segs;
	g->log.record_limit=records;
	g->log.cp_version=optical_le64(v->cp);
	g->log.cp_crc=optical_le32(v->cp+optical_le32(v->cp+164));
	return f2fs_resize_preflight(super,sections,plan->reserve_root);
}

static int shrink_guarded(
	gendisk*view,gendisk*raw,const f2fs_shrink_identity*id,uint32_t reserve_root,bool run
){
	int r=shrink_identity_check(raw,id);
	if(r)return r;
	if(!view||view->capacity!=raw->capacity)return EINVAL;
	if(view!=raw&&(view->parent!=raw||view->start_sector!=raw->start_sector))return ESTALE;
	shrink_guard g={.log={.identity=*id,.raw=raw},.tail_only=true};
	f2fs_guard_open mount={0};
	bool claimed=false;
	r=f2fs_guard_open_view(view,&mount);
	if(r)goto out;
	optical_super*super=mount.super;
	g.log.holder=super;
	if(raw!=view){
		r=blk_claim_range(raw,super,0,raw->capacity);
		if(r)goto out;
		claimed=true;
	}
	g.log.segments=malloc(SHRINK_MAX_SEGMENTS*sizeof(*g.log.segments));
	if(run){
		size_t old_bytes,new_bytes;
		if((r=shrink_bitmap_bytes(id->old_blocks,&old_bytes))||
			(r=shrink_bitmap_bytes(id->new_blocks,&new_bytes)))goto out;
		g.old_live=zalloc(new_bytes);
		for(unsigned i=0;i<2;i++)g.allowed[i]=zalloc(old_bytes);
	}
	if(!g.log.segments||(run&&(!g.old_live||!g.allowed[0]||!g.allowed[1]))){r=ENOMEM;goto out;}
	f2fs_resize_layout plan={.reserve_root=reserve_root};
	if(run){
		r=shrink_log_discover(&g.log);
		if(r!=ENOENT){
			if(!r)r=EALREADY;
			goto out;
		}
	}
	if((r=layout(super,&g,&plan))||!run)goto out;
	super->write_context=&g;
	r=f2fs_guard_refresh(super,false);
	if(!r)r=shrink_log_create(&g.log);
	if(!r){
		g.tail_only=false;
		r=f2fs_guard_refresh(super,false);
	}
	if(!r)r=f2fs_resize_commit(super,plan.sections,plan.reserve_root);
	blk_write_fence_clear(view,super);
	if(raw!=view)blk_write_fence_clear(raw,super);
	super->write_context=NULL;
out:
	free(g.log.segments);
	free(g.log.page);
	free(g.old_live);
	free(g.allowed[0]);
	free(g.allowed[1]);
	if(claimed)blk_release_range(raw,mount.super,0,raw->capacity);
	f2fs_guard_close(&mount);
	return r;
}

int f2fs_shrink_guard_plan(gendisk*view,gendisk*raw,const f2fs_shrink_identity*identity,uint32_t reserve_root){
	return shrink_guarded(view,raw,identity,reserve_root,false);
}

int f2fs_shrink_guard_run(gendisk*view,gendisk*raw,const f2fs_shrink_identity*identity,uint32_t reserve_root){
	return shrink_guarded(view,raw,identity,reserve_root,true);
}
