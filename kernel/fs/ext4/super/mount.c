#include"../ext4.h"

static void ext_release_retry_event(void*context){
	filesystem_release_retry(context);
}

static bool ext_option(const char*options,const char*name){
	const char*option=options;
	size_t length=name?strlen(name):0;
	while(option&&*option&&length){
		const char*end=strchr(option,',');
		size_t current=end?(size_t)(end-option):strlen(option);
		if(current==length&&!memcmp(option,name,length))return true;
		option=end?end+1:NULL;
	}
	return false;
}

static int ext_rw_option(const char*options){
	const char*option=options;
	int mode=0;
	while(option&&*option){
		const char*end=strchr(option,',');
		size_t length=end?(size_t)(end-option):strlen(option);
		if(length==2&&!memcmp(option,"ro",2))mode=-1;
		else if(length==2&&!memcmp(option,"rw",2))mode=1;
		option=end?end+1:NULL;
	}
	return mode;
}

static void ext_release_claim(ext_super*sb,filesystem*fs){
	if(unlikely(!sb||!sb->claimed))return;
	if(sb->claim_count)blk_release_holder(sb->disk,sb);
	else if(sb->shared_claim)blk_release_shared(sb->disk);
	else blk_release(sb->disk,fs);
	sb->claimed=false;
}

static int ext_convert_claim(ext_super*sb,bool shared){
	int r;
	if(!sb||!sb->claimed||sb->shared_claim==shared)return 0;
	r=blk_convert_range(sb->disk,sb,sb->claim_start,sb->claim_count,shared);
	if(!r)sb->shared_claim=shared;
	return r;
}

static int ext_validate_super(ext_super*sb){
	uint64_t disk_bytes,fs_bytes,gdt_off,gdt_bytes;
	uint64_t data_blocks,groups_by_blocks,groups_by_inodes;
	uint32_t log,rev;
	const uint32_t supported_incompat=EXT_INCOMPAT_FILETYPE|
		EXT_INCOMPAT_RECOVER|EXT_INCOMPAT_EXTENTS|EXT_INCOMPAT_64BIT|
		EXT_INCOMPAT_FLEX_BG|EXT_INCOMPAT_CSUM_SEED|EXT_INCOMPAT_ENCRYPT|
		EXT_INCOMPAT_CASEFOLD;
	/*
	 * Read-only compatibility features not used by this driver are safe
	 * to ignore only while the volume is mounted read-only: QUOTA and
	 * PROJECT are not accounted, VERITY file data is not authenticated,
	 * ORPHAN_PRESENT is not recovered, and GDT_CSUM/DIR_NLINK/EXTRA_ISIZE
	 * are metadata read paths.  SPARSE_SUPER, LARGE_FILE and HUGE_FILE are
	 * already part of the normal mapping path.
	 */
	const uint32_t understood_ro=EXT_RO_SPARSE_SUPER|EXT_RO_LARGE_FILE|
		EXT_RO_BTREE_DIR|EXT_RO_HUGE_FILE|EXT_RO_GDT_CSUM|EXT_RO_DIR_NLINK|
		EXT_RO_EXTRA_ISIZE|EXT_RO_QUOTA|EXT_RO_METADATA_CSUM|EXT_RO_READONLY|
		EXT_RO_PROJECT|EXT_RO_VERITY|EXT_RO_ORPHAN_PRESENT;
	if(unlikely(ext_get_le16(sb->raw_super+56)!=EXT_MAGIC))RET(EINVAL);
	log=ext_get_le32(sb->raw_super+24);
	if(unlikely(log>6))RET(EINVAL);
	sb->block_size=EXT_MIN_BLOCK_SIZE<<log;
	if(unlikely(sb->block_size>EXT_MAX_BLOCK_SIZE))RET(EINVAL);
	sb->inode_count=ext_get_le32(sb->raw_super);
	sb->blocks_count=ext_get_le32(sb->raw_super+4);
	sb->first_data_block=ext_get_le32(sb->raw_super+20);
	sb->blocks_per_group=ext_get_le32(sb->raw_super+32);
	sb->inodes_per_group=ext_get_le32(sb->raw_super+40);
	rev=ext_get_le32(sb->raw_super+76);
	if(unlikely(rev>1))RET(ENOTSUP);
	sb->first_ino=rev?ext_get_le32(sb->raw_super+84):11;
	sb->inode_size=rev?ext_get_le16(sb->raw_super+88):EXT_GOOD_OLD_INODE_SIZE;
	sb->compat=ext_get_le32(sb->raw_super+92);
	sb->incompat=ext_get_le32(sb->raw_super+96);
	sb->ro_compat=ext_get_le32(sb->raw_super+100);
	sb->has_filetype=has_bit(sb->incompat,EXT_INCOMPAT_FILETYPE);
	sb->has_extents=has_bit(sb->incompat,EXT_INCOMPAT_EXTENTS);
	sb->has_64bit=has_bit(sb->incompat,EXT_INCOMPAT_64BIT);
	if(sb->has_64bit)sb->blocks_count|=(uint64_t)ext_get_le32(sb->raw_super+336)<<32;
	sb->free_blocks=ext_get_le32(sb->raw_super+12);
	if(sb->has_64bit)sb->free_blocks|=(uint64_t)ext_get_le32(sb->raw_super+344)<<32;
	sb->reserved_blocks=ext_get_le32(sb->raw_super+8);
	if(sb->has_64bit)
		sb->reserved_blocks|=(uint64_t)ext_get_le32(sb->raw_super+340)<<32;
	sb->free_inodes=ext_get_le32(sb->raw_super+16);
	sb->reserved_gdt_blocks=sb->compat&EXT_COMPAT_RESIZE_INODE?
		ext_get_le16(sb->raw_super+206):0;
	if(unlikely(!sb->inode_count||!sb->blocks_count||!sb->blocks_per_group||!sb->inodes_per_group))RET(EINVAL);
	if(unlikely(sb->first_ino<=EXT_ROOT_INO||sb->first_ino>sb->inode_count))RET(EINVAL);
	if(unlikely((sb->compat&EXT_COMPAT_RESIZE_INODE)&&
		(!rev||sb->first_ino<=EXT_RESIZE_INO)))RET(EINVAL);
	if(unlikely(sb->block_size==1024?sb->first_data_block!=1:sb->first_data_block!=0))RET(EINVAL);
	if(unlikely(sb->blocks_per_group>sb->block_size*8U||sb->inodes_per_group>sb->block_size*8U))RET(EINVAL);
	if(unlikely(sb->inode_size<EXT_GOOD_OLD_INODE_SIZE||sb->inode_size>sb->block_size||(sb->inode_size&(sb->inode_size-1))))RET(EINVAL);
	if(unlikely((uint64_t)sb->inodes_per_group*sb->inode_size>(uint64_t)sb->blocks_per_group*sb->block_size))RET(EINVAL);
	if(unlikely(sb->incompat&~supported_incompat)){
		log_error("unsupported incompat features %#x",
			sb->incompat&~supported_incompat);
		RET(ENOTSUP);
	}
	/*
	 * Casefolded directories require Unicode case folding and the
	 * encrypted-name SipHash path.  Accept the feature for read-only
	 * access so Android userdata can be inspected, but never write it.
	 */
	if((sb->incompat&EXT_INCOMPAT_CASEFOLD)&&!sb->read_only){
		sb->read_only=true;
		sb->intrinsic_read_only=true;
		sb->read_only_reason="casefold requires a read-only mount";
	}
	if(unlikely(sb->ro_compat&EXT_RO_BIGALLOC)){
		log_error("bigalloc is not supported");
		RET(ENOTSUP);
	}
	if(unlikely(sb->incompat&EXT_INCOMPAT_META_BG)){
		log_error("meta_bg is not supported");
		RET(ENOTSUP);
	}
	if(sb->ro_compat&~understood_ro){
		sb->read_only=true;
		sb->intrinsic_read_only=true;
		sb->read_only_reason="unrecognised read-only feature";
	}
	if(sb->ro_compat&(EXT_RO_READONLY|EXT_RO_VERITY|EXT_RO_ORPHAN_PRESENT)){
		sb->read_only=true;
		sb->intrinsic_read_only=true;
		sb->read_only_reason="metadata updates need an unsupported feature";
	}
	if(sb->ro_compat&EXT_RO_PROJECT){
		sb->read_only=true;
		sb->intrinsic_read_only=true;
		sb->read_only_reason="project quota is not supported";
	}
	if(sb->compat&EXT_COMPAT_ORPHAN_FILE){
		sb->read_only=true;
		sb->intrinsic_read_only=true;
		sb->read_only_reason="orphan_file is not supported";
	}
	if(sb->disk->read_only){
		sb->read_only=true;
		sb->intrinsic_read_only=true;
		sb->read_only_reason="block device is read-only";
	}
	sb->desc_size=sb->has_64bit?ext_get_le16(sb->raw_super+254):32;
	if(!sb->desc_size)sb->desc_size=32;
	if(unlikely(sb->desc_size<(sb->has_64bit?64U:32U)||sb->desc_size>sb->block_size||(sb->desc_size&(sb->desc_size-1))))RET(EINVAL);
	if(unlikely(sb->blocks_count<=sb->first_data_block))RET(EINVAL);
	data_blocks=sb->blocks_count-sb->first_data_block;
	groups_by_blocks=(data_blocks+sb->blocks_per_group-1)/sb->blocks_per_group;
	groups_by_inodes=((uint64_t)sb->inode_count+sb->inodes_per_group-1)/sb->inodes_per_group;
	if(unlikely(!groups_by_blocks||groups_by_blocks!=groups_by_inodes||groups_by_blocks>UINT32_MAX))RET(EINVAL);
	sb->group_count=(uint32_t)groups_by_blocks;
	if(unlikely(sb->free_blocks>sb->blocks_count||sb->reserved_blocks>sb->blocks_count||sb->free_inodes>sb->inode_count))RET(EINVAL);
	if(unlikely(sb->group_count>UINT64_MAX/sb->desc_size))RET(EOVERFLOW);
	gdt_bytes=(uint64_t)sb->group_count*sb->desc_size;
	sb->gdt_blocks=(uint32_t)((gdt_bytes+sb->block_size-1)/sb->block_size);
	if(unlikely(sb->reserved_gdt_blocks>sb->block_size/4U||(uint64_t)1+sb->gdt_blocks+sb->reserved_gdt_blocks>sb->blocks_per_group))
		RET(EINVAL);
	if(unlikely(sb->disk->capacity>UINT64_MAX/BLOCK_SECTOR_SIZE))RET(EOVERFLOW);
	disk_bytes=sb->disk->capacity*BLOCK_SECTOR_SIZE;
	if(unlikely(sb->blocks_count>disk_bytes/sb->block_size))RET(EIO);
	fs_bytes=sb->blocks_count*sb->block_size;
	gdt_off=(uint64_t)(sb->first_data_block+1)*sb->block_size;
	if(unlikely(gdt_off>fs_bytes||gdt_bytes>fs_bytes-gdt_off))RET(EINVAL);
	return 0;
}

static int ext_validate_mount_options(const char*options){
	const char*at=options;
	while(at&&*at){
		const char*end=strchr(at,',');
		size_t length=end?(size_t)(end-at):strlen(at);
		if(!((length==2&&!memcmp(at,"rw",2))||
			(length==2&&!memcmp(at,"ro",2))||
			(length==8&&!memcmp(at,"volatile",8))||
			(length==10&&!memcmp(at,"norecovery",10))||
			(length==12&&!memcmp(at,"data=ordered",12))||
			(length==12&&!memcmp(at,"data=journal",12))||
			(length==14&&!memcmp(at,"data=writeback",14))))return EOPNOTSUPP;
		at=end?end+1:NULL;
	}
	return 0;
}

static int ext_mount_initial(filesystem*fs,file*root){
	ext_super*sb;
	gendisk*disk=fs?fs->source:NULL;
	char mount_options[sizeof(fs->mount_options)];
	unsigned dirty_limit;
	uint16_t state;
	uint32_t journal_inum;
	bool journal_dirty,no_flush=false;
	bool home_error;
	int rw_option;
	int r;
	if(unlikely(!fs||!root||!disk))RET(EINVAL);
	if((r=buffer_parse_mount_options(fs->mount_options,mount_options,
		sizeof(mount_options),&dirty_limit)))return r;
	if((r=ext_validate_mount_options(mount_options)))return r;
	fs->dev=disk->dev;
	if(unlikely(!(sb=zalloc(sizeof(*sb)))))RET(ENOMEM);
	sb->disk=disk,sb->fs=fs;
	sb->media_generation=blk_disk_media_generation(disk);
	rw_option=ext_rw_option(fs->mount_options);
	sb->intrinsic_read_only=has_bit(fs->request_flags,MS_RDONLY)||
		has_bit(fs->mount_flags,MS_RDONLY)||disk->read_only;
	sb->write_requested=!sb->intrinsic_read_only&&rw_option>=0;
	sb->read_only=!sb->write_requested;
	if(sb->read_only){
		if(has_bit(fs->mount_flags,MS_RDONLY))
			sb->read_only_reason="mount flags request read-only";
		else if(sb->intrinsic_read_only)sb->read_only_reason="mount is read-only";
		else sb->read_only_reason="ro mount option";
	}
	if(sb->write_requested&&ext_option(fs->mount_options,"norecovery")){
		sb->read_only=true;
		sb->intrinsic_read_only=true;
		sb->read_only_reason="norecovery forces a read-only mount";
	}
	if(sb->write_requested&&(ext_option(fs->mount_options,"data=journal")||
		ext_option(fs->mount_options,"data=writeback"))){
		sb->read_only=true;
		sb->intrinsic_read_only=true;
		sb->read_only_reason="only data=ordered is supported";
	}
	/* Probe under a shared claim; make it exclusive only after validation. */
	sb->shared_claim=true;
	sb->claim_start=0;
	sb->claim_count=disk->capacity;
	mutex_init(&sb->lock,"ext4");
	if(!fs->probe_only){
		r=blk_claim_range_shared(disk,sb,sb->claim_start,sb->claim_count);
		if(unlikely(r!=0))goto fail;
		sb->claimed=true;
	}
	if(unlikely((r=ext_raw_read(sb,1024,sb->raw_super,sizeof(sb->raw_super)))!=0))goto fail;
	if(unlikely((r=ext_validate_super(sb))!=0))goto fail;
	if(!sb->read_only&&fs->write_gate_required&&(sb->ro_compat&EXT_RO_WRITE_REFUSED)){
		sb->read_only=true;
		sb->intrinsic_read_only=true;
		sb->read_only_reason="write support does not cover these features";
	}
	if(unlikely((r=ext_convert_claim(sb,sb->read_only))!=0))goto fail;
	if(unlikely((r=ext_checksum_init(sb))!=0))goto fail;
	if((r=buffer_writeback_init_limit(&sb->buffers,disk,&sb->lock,sb,
		sb->media_generation,dirty_limit)))goto fail;
	sb->buffers.read_only=&sb->read_only;
	sb->buffers.synchronous=true;
	sb->buffers.release_event=ext_release_retry_event;
	sb->buffers.release_context=fs;
	state=ext_get_le16(sb->raw_super+58);
	home_error=has_bit(state,EXT_ERROR_FS);
	sb->mounted_dirty=!(state&EXT_VALID_FS)||home_error;
	sb->error_pending=home_error;
	if(home_error)log_warn("ext4: filesystem has recorded errors");
	journal_dirty=sb->mounted_dirty||has_bit(sb->incompat,EXT_INCOMPAT_RECOVER);
	if(!sb->read_only&&sb->write_requested&&
		(sb->compat&EXT_COMPAT_HAS_JOURNAL)&&
		!blk_flush_supported(disk)){
		log_warn("ext4: block device stack lacks flush support; mounting read-only");
		sb->read_only=true;
		sb->intrinsic_read_only=true;
		sb->read_only_reason="block device cannot flush the journal";
			if(unlikely((r=ext_convert_claim(sb,true))!=0))goto fail;
		no_flush=true;
	}
	if(sb->mounted_dirty&&(!sb->write_requested||
		!(sb->compat&EXT_COMPAT_HAS_JOURNAL))){
		sb->read_only=true;
		sb->intrinsic_read_only=true;
		sb->read_only_reason="filesystem is marked unclean";
	}
	if(journal_dirty&&!sb->read_only){
		sb->recovering=true;
	}
	r=ext_read_groups(sb);
	sb->recovering=false;
	if(unlikely(r!=0))goto fail;
	if(sb->compat&EXT_COMPAT_HAS_JOURNAL){
		journal_inum=ext_get_le32(sb->raw_super+224);
		if(!journal_inum){
			sb->read_only=true;
			sb->intrinsic_read_only=true;
			sb->read_only_reason="external journal is not supported";
		}else if((r=ext_journal_open(sb,journal_inum))!=0){
			sb->read_only=true;
			sb->intrinsic_read_only=true;
			if(r==EFBIG)sb->read_only_reason="journal inode exceeds protection limit";
			else sb->read_only_reason=r==ENOTSUP?
				"journal uses unsupported features":"journal metadata is invalid";
			r=0;
		}else{
			if(sb->journal_errno){
				log_warn("ext4: journal recorded error %u",sb->journal_errno);
				sb->error_pending=true;
			}
			if(sb->error_pending&&!sb->read_only&&
				!has_bit(ext_get_le16(sb->raw_super+58),EXT_ERROR_FS)){
				uint16_t error_state=ext_get_le16(sb->raw_super+58)|EXT_ERROR_FS;
				ext_put_le16(sb->raw_super+58,error_state);
				ext_super_csum_set(sb);
				if(unlikely((r=ext_raw_write(sb,1024,sb->raw_super,
					sizeof(sb->raw_super)))!=0))goto fail;
				if(unlikely((r=ext_flush_media(sb))!=0))goto fail;
			}
			if(journal_dirty&&!sb->read_only){
				if(unlikely((r=ext_journal_replay(sb))!=0))goto fail;
				log_info("ext4 journal replay complete");
				if(unlikely((r=ext_raw_read(sb,1024,sb->raw_super,
					sizeof(sb->raw_super)))!=0))goto fail;
				if(unlikely((r=ext_validate_super(sb))!=0))goto fail;
					if(unlikely((r=ext_convert_claim(sb,sb->read_only))!=0))goto fail;
				if(unlikely((r=ext_checksum_init(sb))!=0))goto fail;
				sb->mounted_dirty=false;
				free(sb->groups);
				sb->groups=NULL;
				sb->recovering=true;
				r=ext_read_groups(sb);
				sb->recovering=false;
				if(unlikely(r!=0)){
					log_error("cannot read groups after journal replay: %s",
						strerror(r));
					goto fail;
				}
			}else if(journal_dirty){
				if(!no_flush){
					log_warn("ext4 journal needs replay; mounting read-only");
					sb->read_only_reason="journal needs replay";
				}
			}
		}
	}
	if(sb->error_pending){
		sb->intrinsic_read_only=true;
		if(!sb->read_only){
			if(!has_bit(ext_get_le16(sb->raw_super+58),EXT_ERROR_FS)){
				uint16_t error_state=ext_get_le16(sb->raw_super+58)|EXT_ERROR_FS;
				ext_put_le16(sb->raw_super+58,error_state);
				ext_super_csum_set(sb);
				if(unlikely((r=ext_raw_write(sb,1024,sb->raw_super,
					sizeof(sb->raw_super)))!=0))goto fail;
				if(unlikely((r=ext_flush_media(sb))!=0))goto fail;
			}
			if(sb->has_journal&&sb->journal_errno&&
				unlikely((r=ext_journal_clear_errno(sb))!=0))goto fail;
			sb->read_only=true;
			sb->intrinsic_read_only=true;
			sb->read_only_reason="filesystem has recorded errors";
			if(unlikely((r=ext_convert_claim(sb,true))!=0))goto fail;
		}
		sb->mounted_dirty=true;
	}
	if(unlikely((r=ext_convert_claim(sb,sb->read_only))!=0))goto fail;
	if(!sb->read_only&&sb->has_journal)sb->journal_active=true;
	if(unlikely((r=ext_quota_open(sb))!=0))goto fail;
	if(!sb->read_only&&!has_bit(ext_get_le16(sb->raw_super+58),EXT_ERROR_FS)&&
		ext_get_le32(sb->raw_super+232)){
		if(unlikely((r=ext_orphan_cleanup(sb))!=0)){
			log_warn("cannot clean ext orphan inodes: %s; mounting read-only",
				strerror(r));
			sb->read_only=true;
			sb->intrinsic_read_only=true;
			sb->read_only_reason="orphan cleanup failed";
				if(unlikely((r=ext_convert_claim(sb,true))!=0))goto fail;
			sb->journal_active=false;
			sb->txn_failed=false;
			if(unlikely((r=ext_raw_read(sb,1024,sb->raw_super,
				sizeof(sb->raw_super)))!=0)||
				unlikely((r=ext_validate_super(sb))!=0)||
				unlikely((r=ext_checksum_init(sb))!=0))goto fail;
			free(sb->groups);
			sb->groups=NULL;
			sb->recovering=true;
			r=ext_read_groups(sb);
			sb->recovering=false;
			if(unlikely(r!=0)){
				log_error("cannot reload groups after orphan cleanup failure: %s",
					strerror(r));
				goto fail;
			}
			sb->read_only=true;
			sb->read_only_reason="orphan cleanup failed";
			r=0;
		}
	}
	if(sb->read_only)fs->mount_flags|=MS_RDONLY;
	if(sb->intrinsic_read_only)fs->fixed_flags|=MS_RDONLY;
	if(unlikely((r=ext_node_get(sb,EXT_ROOT_INO,EXT_ROOT_INO,"",&sb->root))))goto fail;
	if(unlikely(!ext_node_is_dir(sb->root)||!sb->root->links||sb->root->size<sb->block_size)){
		r=EINVAL;
		goto fail;
	}
	if(sb->root->flags&EXT_ENCRYPT_FL){r=EUCLEAN;goto fail;}
	fs->userdata=sb;
	ext_attach(root,sb->root);
	root->type=FILE_FOLDER;
	if(!sb->read_only&&fs->write_gate_required){
		int gate=filesystem_write_gate_check(fs);
		if(gate){
			if(gate==EROFS&&!filesystem_write_required(fs)){
				sb->read_only=true;
				sb->intrinsic_read_only=true;
				fs->mount_flags|=MS_RDONLY;
				fs->fixed_flags|=MS_RDONLY;
			}else{
				r=gate;
				goto attached_fail;
			}
		}
	}
	if(!sb->read_only){
		if(unlikely((r=ext_super_sync(sb,false))!=0))goto attached_fail;
		if(unlikely((r=ext_flush_media(sb))!=0))goto attached_fail;
	}
	sb->buffers.synchronous=false;
	if(fs->anonymous)
		log_debug("opened direct %s ext volume %s%s",fs->drv->name,fs->source_name,sb->read_only?", read-only":"");
	else if(sb->read_only)log_info("mounted %s ext volume: %u byte blocks, "
		"%u groups (read-only: %s)",fs->name,sb->block_size,
		sb->group_count,sb->read_only_reason?: "unsupported state");
	else log_info("mounted %s ext volume: %u byte blocks, %u groups",
		fs->name,sb->block_size,sb->group_count);
	return 0;
attached_fail:
	root->userdata=NULL;
	ext_quota_release(sb);
	ext_journal_release(sb);
	ext_crypt_clear_nonces(sb);
	ext_node_unref_locked(sb->root);
	ext_node_unref_locked(sb->root);
	fs->userdata=NULL;
fail:
	log_error("cannot mount ext volume: %s",strerror(r));
	buffer_writeback_destroy(&sb->buffers);
	ext_release_claim(sb,fs);
	ext_quota_release(sb);
	ext_journal_release(sb);
	ext_crypt_clear_nonces(sb);
	ext_nodes_destroy(sb);
	free(sb->groups);
	free(sb);
	return r;
}

int ext_super_mount(filesystem*fs,file*root){
	ext_super*sb;
	if(unlikely(!fs||!root))RET(EINVAL);
	if(!(sb=fs->userdata))return ext_mount_initial(fs,root);
	mutex_lock_uninterruptible(&sb->lock);
	ext_attach(root,sb->root);
	root->type=FILE_FOLDER;
	mutex_unlock(&sb->lock);
	return 0;
}

int ext_super_shutdown(filesystem*fs,bool*finished){
	ext_super*sb=fs->userdata;
	bool retry_clean,was_read_only;
	int r=0,shutdown_error=0;
	mutex_lock_uninterruptible(&sb->lock);
	if(sb->buffers.shutdown){
		*finished=true;
		goto out;
	}
	/* A detected error is never converted back into a clean writable mount. */
	was_read_only=sb->read_only;
	retry_clean=sb->clean_retry&&!sb->error_seen&&!sb->intrinsic_read_only&&
		!sb->txn_failed;
	if(retry_clean)sb->read_only=false,sb->clean_retry=false;
	if(was_read_only&&!retry_clean&&!sb->intrinsic_read_only)sb->error_seen=true;
	if(retry_clean)was_read_only=false;
	if(__atomic_load_n(&fs->poisoned,__ATOMIC_ACQUIRE)){
		/* A poisoned volume is never written again, so teardown must finish. */
		sb->read_only=true;
		r=buffer_discard_dirty(&sb->buffers);
	}else if(sb->txn_failed&&sb->has_journal&&
		blk_disk_media_present(sb->disk)&&
		sb->media_generation==blk_disk_media_generation(sb->disk)){
		/* A failed journal transaction leaves only metadata to discard. */
		shutdown_error=EROFS;
		r=buffer_discard_dirty(&sb->buffers);
		if(r)shutdown_error=r;
		else r=0;
	}else if(sb->read_only){
		r=sync_mapping_buffers(&sb->buffers);
		if(r==EROFS&&sb->fallback_read_only&&!sb->error_seen)
			r=buffer_discard_dirty(&sb->buffers);
	}else r=ext_flush_media(sb);
	if(!r&&!sb->read_only){
		ext_node*n;
		bool unlinked=false;
		for(n=fs_node_first(&sb->nodes);n;n=fs_node_next(&sb->nodes,&n->index))
			if(n->unlinked){unlinked=true;break;}
		if(unlinked){
			r=ext_txn_begin(sb);
			if(!r){
				for(n=fs_node_first(&sb->nodes);n;n=fs_node_next(&sb->nodes,&n->index))if(n->unlinked){
					r=ext_inode_release(n);
					if(r){
						log_error("ext4: cannot release inode %u during unmount: %s",
							n->ino,strerror(r));
						break;
					}
					n->unlinked=false;
					if(S_ISREG(n->mode))filemap_destroy(&n->mapping);
				}
			}
			if(!r)r=ext_txn_commit(sb);
			else ext_txn_abort(sb,r);
		}
		if(!r){
			sb->buffers.closing=true;
			r=ext_super_sync(sb,true);
		}
		if(!r)r=ext_flush_media(sb);
	}
	r=buffer_shutdown_result(&sb->buffers,r,finished);
	if(!r&&shutdown_error)r=shutdown_error;
	if(r&&!sb->intrinsic_read_only)sb->read_only=true;
	if(sb->read_only&&sb->error_seen&&!sb->intrinsic_read_only&&
		(sb->corruption_seen||!sb->txn_failed)&&
		sb->claimed&&!sb->shared_claim&&
		blk_disk_media_present(sb->disk)&&
		sb->media_generation==blk_disk_media_generation(sb->disk)){
		bool retryable=true;
		int marker_r=ext_super_error_marker(sb,&retryable);
		if(!marker_r)marker_r=blk_flush(sb->disk);
		if(marker_r){
			if(!r)r=marker_r;
			if(retryable&&!sb->marker_retried){
				sb->marker_retried=true;
				sb->buffers.shutdown=false;
				*finished=false;
			}else log_error("ext4: cannot write the error marker: %s",strerror(marker_r));
		}
	}
	/* A transient I/O error may recover; earlier read-only state is damage. */
	if(r==EIO&&!was_read_only&&!sb->error_seen&&!sb->intrinsic_read_only&&!*finished)
		sb->clean_retry=true;
	if(*finished||sb->buffers.closing)sb->read_only=true;
	if(!*finished&&sb->buffers.closing)fs->mount_flags|=MS_RDONLY;
out:
	mutex_unlock(&sb->lock);
	return r;
}

int ext_super_umount(filesystem*fs){
	ext_super*sb=fs?fs->userdata:NULL;
	bool finished;
	int r;
	if(unlikely(!sb))RET(EINVAL);
	r=ext_super_shutdown(fs,&finished);
	if(!finished)return r;
	{
		int wb_r=writeback_global_clean(&fs->f_writeback);
		if(wb_r==EBUSY)return wb_r;
		if(wb_r&&!r)r=wb_r;
	}
	mutex_lock_uninterruptible(&sb->lock);
	ext_quota_release(sb);
	ext_journal_release(sb);
	if(sb->root){
		ext_node_unref_locked(sb->root);
		sb->root=NULL;
	}
	ext_nodes_destroy(sb);
	fscrypt_keyring_destroy(&sb->keys);
	ext_crypt_clear_nonces(sb);
	mutex_unlock(&sb->lock);
	buffer_writeback_destroy(&sb->buffers);
	ext_release_claim(sb,fs);
	free(sb->groups);
	free(sb);
	fs->userdata=NULL;
	return r;
}

int ext_mount(file*at,gendisk*disk,const char*name,filesystem**out){
	if(unlikely(!at||!disk))RET(EINVAL);
	return filesystem_mount(at,"ext4",name?:disk->name,disk,out);
}
