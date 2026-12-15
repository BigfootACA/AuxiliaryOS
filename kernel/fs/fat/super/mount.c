#include"../fat.h"

static void fat_release_retry_event(void*context){
	filesystem_release_retry(context);
}

/*
 * The options the mount may give the filesystem: the character set the
 * names are in, the kind of short names, and who owns the files on the
 * media. FAT keeps no owners of its own, so the mount names one; an
 * option nobody knows is refused rather than read as something else.
 */
/*
 * A number in an option is one or more digits and nothing else: no
 * spaces, no signs, no empty value. Anything else is not a number, and
 * an option that is not a number is refused rather than guessed at.
 */
static int fat_option_number(const char*option,const char*name,uint32_t*out){
	size_t length=strlen(name);
	const char*at;
	uint64_t value=0;
	if(strncmp(option,name,length)||option[length]!='=')return 0;
	at=option+length+1;
	if(!*at)return -1;
	for(;*at;at++){
		if(*at<'0'||*at>'9')return -1;
		value=value*10U+(uint64_t)(*at-'0');
		if(value>UINT32_MAX)return -1;
	}
	*out=(uint32_t)value;
	return 1;
}

/*
 * A mask in an option is written the way a shell writes it: the digits
 * are octal, so 0022 takes the write bits away from everybody else. A
 * digit that is not an octal one is not a mask.
 */
static int fat_option_mask(const char*option,const char*name,uint32_t*out){
	size_t length=strlen(name);
	const char*at;
	uint32_t value=0;
	if(strncmp(option,name,length)||option[length]!='=')return 0;
	at=option+length+1;
	if(!*at)return -1;
	for(;*at;at++){
		if(*at<'0'||*at>'7')return -1;
		value=(value<<3)|(uint32_t)(*at-'0');
		/* The bits below the media's own bits are the ones that count. */
		if(value>07777U)return -1;
	}
	*out=value&0777U;
	return 1;
}

static int fat_option_apply(fat_super*sb,const char*option){
	uint32_t number=0;
	int r;
	if(!strncmp(option,"mbuf_dirty_limit=",17)){
		const char*p=option+17;
		if(!*p)return EINVAL;
		for(;*p;p++)if(*p<'0'||*p>'9')return EINVAL;
		return 0;
	}
	if((r=fat_option_number(option,"uid",&number))!=0){
		if(r<0)return EINVAL;
		sb->uid=(uid_t)number;
		return 0;
	}
	if((r=fat_option_number(option,"gid",&number))!=0){
		if(r<0)return EINVAL;
		sb->gid=(gid_t)number;
		return 0;
	}
	/* The bits the media's own permissions are narrowed by. */
	if((r=fat_option_mask(option,"fmask",&number))!=0){
		if(r<0)return EINVAL;
		sb->fmask=number;
		return 0;
	}
	if((r=fat_option_mask(option,"dmask",&number))!=0){
		if(r<0)return EINVAL;
		sb->dmask=number;
		return 0;
	}
	/* The names are read as UTF-8, and matched regardless of case. */
	if(!strcmp(option,"utf8")||!strcmp(option,"utf8=1"))return 0;
	/* A writable mount of a dirty volume fails rather than repairing it. */
	if(!strcmp(option,"norecovery")){
		sb->no_recovery=true;
		return 0;
	}
	/* Generic mount policy; the core applies the write gate. */
	if(!strcmp(option,"rw")||!strcmp(option,"ro")||!strcmp(option,"force")||
		!strcmp(option,"volatile"))return 0;
	if(
		!strcmp(option,"shortname")||!strcmp(option,"shortname=win")||
		!strcmp(option,"shortname=unix")||!strcmp(option,"shortname=dos")
	)return 0;
	return EINVAL;
}

static int fat_parse_options(fat_super*sb,const char*options){
	const char*at;
	if(!sb)return EINVAL;
	sb->uid=0;
	sb->gid=0;
	/* The media is not everybody's to write unless the mount says so. */
	sb->fmask=0022U;
	sb->dmask=0022U;
	if(!options||!options[0])return 0;
	for(at=options;;){
		const char*comma=strchr(at,',');
		size_t length=comma?(size_t)(comma-at):strlen(at);
		char option[64];
		int r;
		if(length>=sizeof(option))return EINVAL;
		memcpy(option,at,length);
		option[length]=0;
		if((r=fat_option_apply(sb,option))!=0)return r;
		if(!comma)break;
		at=comma+1;
	}
	return 0;
}

static void fat_release_claim(fat_super*sb,filesystem*fs){
	if(unlikely(!sb||!sb->claimed))return;
	if(sb->claim_count)blk_release_holder(sb->disk,sb);
	else if(sb->shared_claim)blk_release_shared(sb->disk);
	else blk_release(sb->disk,fs);
	sb->claimed=false;
}

int fat_mount_cb(filesystem*fs,file*root){
	uint8_t boot[512];
	uint64_t disk_bytes,fat_bytes,entries;
	uint32_t total,spf,root_secs,data_secs,clusters,root_cluster=0,usable_max;
	uint32_t state=0;
	uint16_t bps,reserved,root_entries,fsinfo=0,ext_flags=0;
	uint8_t spc,fats;
	fat_super*sb;
	gendisk*disk;
	char mount_options[sizeof(fs->mount_options)];
	unsigned dirty_limit;
	int r;
	if(unlikely(!fs||!root))RET(EINVAL);
	if((sb=fs->userdata)){
		if(unlikely((r=mutex_lock(&sb->lock))!=0))return r;
		fat_attach(root,sb->root);
		mutex_unlock(&sb->lock);
		return 0;
	}
	if(unlikely(!(disk=fs->source)))RET(ENODEV);
	fs->dev=disk->dev;
	if((r=buffer_parse_mount_options(fs->mount_options,mount_options,
		sizeof(mount_options),&dirty_limit)))return r;
	if(unlikely(disk->capacity>UINT64_MAX/BLOCK_SECTOR_SIZE))RET(EOVERFLOW);
	if(unlikely(!(sb=zalloc(sizeof(*sb)))))RET(ENOMEM);
	/* The options are read before the media is touched at all. */
	if(unlikely((r=fat_parse_options(sb,mount_options))!=0))goto fail;
	sb->disk=disk;
	sb->test_crash=has_bit(fs->mount_flags,FAT_MOUNT_TEST_CRASH);
	sb->media_generation=blk_disk_media_generation(disk);
	bool media_read_only=blk_disk_read_only(disk);
	sb->intrinsic_read_only=media_read_only||has_bit(fs->request_flags,MS_RDONLY);
	sb->read_only=sb->intrinsic_read_only;
	if(media_read_only)fs->fixed_flags|=MS_RDONLY;
	sb->shared_claim=sb->read_only;
	sb->claim_start=0;
	sb->claim_count=disk->capacity;
	r=sb->shared_claim?blk_claim_range_shared(disk,sb,sb->claim_start,sb->claim_count):
		blk_claim_range(disk,sb,sb->claim_start,sb->claim_count);
	if(unlikely(r!=0))goto fail;
	sb->claimed=true;
	mutex_init(&sb->lock,"fat");
	if((r=buffer_writeback_init_limit(&sb->buffers,disk,&sb->lock,sb,
		sb->media_generation,dirty_limit)))goto fail;
	sb->buffers.read_only=&sb->read_only;
	sb->buffers.synchronous=true;
	sb->buffers.release_event=fat_release_retry_event;
	sb->buffers.release_context=fs;
	if(unlikely((r=fat_raw_read(sb,0,boot,sizeof(boot)))!=0))goto fail;
	if(unlikely(boot[510]!=0x55||boot[511]!=0xaa)){
		r=EINVAL;
		goto fail;
	}
	bps=fat_get_le16(boot+11),spc=boot[13],reserved=fat_get_le16(boot+14);
	fats=boot[16],root_entries=fat_get_le16(boot+17);
	total=fat_get_le16(boot+19)?:fat_get_le32(boot+32);
	spf=fat_get_le16(boot+22)?:fat_get_le32(boot+36);
	if(
		unlikely(
			bps<512||bps>4096||(bps&(bps-1))||
			!spc||(spc&(spc-1))||spc>128||!reserved||!fats||fats>4||!total||!spf
		)
	){
		r=EINVAL;
		goto fail;
	}
	root_secs=((uint32_t)root_entries*32U+(bps-1))/bps;
	if(unlikely((uint64_t)reserved+(uint64_t)fats*spf+root_secs>=total)){
		r=EINVAL;
		goto fail;
	}
	data_secs=total-(reserved+(uint32_t)fats*spf+root_secs);
	clusters=data_secs/spc;
	if(unlikely(clusters<1)){
		r=EINVAL;
		goto fail;
	}
	if(clusters<4085)sb->kind=FAT_KIND_12;
	else if(clusters<65525)sb->kind=FAT_KIND_16;
	else sb->kind=FAT_KIND_32;
	usable_max=clusters+1;
	if(sb->kind==FAT_KIND_12)usable_max=MIN(usable_max,0x0fefU);
	else if(sb->kind==FAT_KIND_16)usable_max=MIN(usable_max,0xffefU);
	else usable_max=MIN(usable_max,0x0fffffefU);
	if(sb->kind==FAT_KIND_32){
		if(unlikely(root_entries||fat_get_le16(boot+22))){
			r=EINVAL;
			goto fail;
		}
		root_cluster=fat_get_le32(boot+44)&0x0fffffff;
		fsinfo=fat_get_le16(boot+48);
		ext_flags=fat_get_le16(boot+40);
		if(unlikely(root_cluster<2||root_cluster>usable_max)){
			r=EINVAL;
			goto fail;
		}
	}else if(unlikely(!root_entries||!fat_get_le16(boot+22))){
		r=EINVAL;
		goto fail;
	}
	fat_bytes=(uint64_t)spf*bps;
	entries=sb->kind==FAT_KIND_12?(fat_bytes*2)/3:fat_bytes/(sb->kind==FAT_KIND_16?2:4);
	if(unlikely(entries<clusters+2)){
		r=EINVAL;
		goto fail;
	}
	disk_bytes=disk->capacity*BLOCK_SECTOR_SIZE;
	if(unlikely((uint64_t)total*bps>disk_bytes)){
		uint64_t present=disk_bytes/bps;
		uint64_t metadata=(uint64_t)reserved+(uint64_t)fats*spf+root_secs;
		/* Trimmed read-only images may omit unused clusters, never metadata. */
		if(!sb->read_only||present<=metadata||(present-metadata)/spc<1){
			r=EIO;
			goto fail;
		}
		usable_max=MIN(usable_max,(present-metadata)/spc+1);
		if(sb->kind==FAT_KIND_32&&root_cluster>usable_max){
			r=EIO;
			goto fail;
		}
		total=present;
	}
	sb->mirror_fats=sb->kind!=FAT_KIND_32||!(ext_flags&0x0080);
	sb->active_fat=sb->mirror_fats?0:(uint8_t)(ext_flags&0x000f);
	if(unlikely(sb->active_fat>=fats)){
		r=EINVAL;
		goto fail;
	}
	sb->bytes_per_sector=bps,sb->sectors_per_cluster=spc;
	sb->fat_count=fats,sb->reserved_sectors=reserved;
	sb->root_entries=root_entries,sb->total_sectors=total;
	sb->sectors_per_fat=spf,sb->root_dir_sectors=root_secs;
	sb->first_fat_sector=reserved;
	sb->first_root_sector=reserved+(uint32_t)fats*spf;
	sb->buffers.split=(uint64_t)sb->first_root_sector*bps/BLOCK_SECTOR_SIZE;
	sb->first_data_sector=sb->first_root_sector+root_secs;
	sb->max_cluster=usable_max,sb->data_clusters=usable_max-1;
	sb->root_cluster=root_cluster,sb->free_hint=2,sb->fsinfo_sector=fsinfo;
	sb->volume_bytes=(uint64_t)total*bps;
	bool backup_dirty=false;
	if(sb->kind==FAT_KIND_32){
		uint16_t backup=fat_get_le16(boot+50);
		if(backup&&backup<reserved&&backup!=fsinfo){
			uint8_t saved[BLOCK_SECTOR_SIZE];
			if(unlikely((r=fat_raw_read(
				sb,(uint64_t)backup*bps,saved,sizeof(saved)
			))!=0))goto fail;
			if(
				saved[510]==0x55&&saved[511]==0xaa&&
				fat_boot_state_valid(saved,sb->kind)
			){
				sb->backup_boot=backup;
				backup_dirty=!!(saved[fat_boot_state_offset(sb->kind)]&1);
			}
		}
	}
	sb->boot_state_valid=fat_boot_state_valid(boot,sb->kind);
	if(sb->kind==FAT_KIND_12&&!sb->boot_state_valid){
		sb->read_only=true;
		fs->fixed_flags|=MS_RDONLY;
		log_warn("FAT12 volume has no dirty marker; mounting read-only");
		if(!sb->shared_claim){
			if(unlikely((r=blk_convert_range(
				disk,sb,sb->claim_start,sb->claim_count,true
			))!=0))goto fail;
			sb->shared_claim=true;
		}
	}else if(sb->kind==FAT_KIND_12&&fats<2&&!sb->read_only){
		sb->read_only=true;
		fs->fixed_flags|=MS_RDONLY;
		log_warn(
			"single-FAT FAT12 volume cannot publish split entries "
			"safely; mounting read-only"
		);
		if(!sb->shared_claim){
			if(unlikely((r=blk_convert_range(
				disk,sb,sb->claim_start,sb->claim_count,true
			))!=0))goto fail;
			sb->shared_claim=true;
		}
	}
	if(sb->read_only)fs->mount_flags|=MS_RDONLY;
	if(sb->kind==FAT_KIND_32&&fsinfo&&fsinfo<reserved){
		uint8_t info[512];
		if(
			fat_raw_read(sb,(uint64_t)fsinfo*bps,info,sizeof(info))==0&&
			fat_get_le32(info)==0x41615252&&fat_get_le32(info+484)==0x61417272&&
			fat_get_le32(info+508)==0xaa550000
		){
			uint32_t hint=fat_get_le32(info+492);
			if(fat_cluster_valid(sb,hint))sb->free_hint=hint;
		}
	}
	{
		unsigned off=fat_boot_state_offset(sb->kind);
		sb->was_dirty=(sb->boot_state_valid&&(boot[off]&1))||backup_dirty;
	}
	if(sb->kind!=FAT_KIND_12){
		uint32_t clean=sb->kind==FAT_KIND_16?0x8000U:0x08000000U;
		if(unlikely((r=fat_entry_get(sb,1,&state))!=0))goto fail;
		if(!(state&clean))sb->was_dirty=true;
	}
	if(has_bit(fs->mount_flags,FAT_MOUNT_NO_RECOVERY)){
		if(sb->was_dirty){r=EUCLEAN;goto fail;}
		/* Refuse inconsistent allocation tables before any on-media change. */
		if((r=fat_mirror_validate(sb))!=0)goto fail;
	}
	/*
	 * Mounting repairs only a dirty volume, so the option looks at that
	 * alone and does not read every allocation table of a large medium.
	 */
	if(sb->no_recovery&&!sb->read_only&&sb->was_dirty){r=EUCLEAN;goto fail;}
	fs->userdata=sb;
	if(!sb->read_only&&fs->write_gate_required){
		r=filesystem_write_gate_check(fs);
		if(r){
			if(r!=EROFS||filesystem_write_required(fs)||!fs->drv->write_gate||
				!fs->drv->write_gate->fallback)goto fail;
			r=filesystem_write_fallback_driver(fs);
			if(r)goto fail;
		}
	}
	if(unlikely(!(sb->root=zalloc(sizeof(*sb->root))))){
		r=ENOMEM;
		goto fail;
	}
	sb->root->sb=sb,sb->root->refs=1,sb->root->root=true;
	sb->root->directory=true,sb->root->attr=FAT_ATTR_DIRECTORY;
	sb->root->ino=1,sb->next_ino=1ULL<<63;
	sb->root->start=root_cluster;
	sb->root->next=sb->nodes,sb->nodes=sb->root;
	if(!sb->read_only){
		if(unlikely((r=fat_state_mark(sb,true))!=0))goto fail_nodes;
		sb->dirty=true;
		if(unlikely((r=fat_flush_media(sb))!=0)){
			fat_io_error(sb,r);
			goto fail_nodes;
		}
		if(sb->was_dirty){
			if(unlikely((r=fat_mirror_repair(sb))!=0)){
				log_warn("FAT mirror repair refused: %s",strerror(r));
				goto fail_nodes;
			}
			if(unlikely((r=fat_recover_dirty(sb))!=0)){
				log_warn("FAT dirty recovery refused: %s",strerror(r));
				goto fail_nodes;
			}
		}
	}
	mutex_lock_uninterruptible(&sb->lock);
	fat_attach(root,sb->root);
	mutex_unlock(&sb->lock);
	sb->buffers.synchronous=false;
	if(fs->anonymous)
		log_debug("opened direct FAT%u volume %s%s",(unsigned)sb->kind,fs->source_name,sb->read_only?", read-only":"");
	else log_info("mounted FAT%u volume: %u sectors, %u bytes/sector, %u sectors/cluster%s",(unsigned)sb->kind,total,bps,spc,sb->read_only?", read-only":"");
	return 0;
fail_nodes:
	while(sb->nodes){
		fat_node*n=sb->nodes;
		sb->nodes=n->next;
		free(n);
	}
fail:
	if(fs->userdata==sb)fs->userdata=NULL;
	buffer_writeback_destroy(&sb->buffers);
	fat_release_claim(sb,fs);
	free(sb->location_index);
	free(sb->inode_index);
	free(sb->dir_window);
	free(sb);
	return r;
}

static int fat_mark_clean(fat_super*sb){
	int r=0;
	if(sb->dirty){
		r=fat_state_mark(sb,false);
		if(!r)r=fat_flush_media(sb);
	}
	return r;
}

static int fat_mark_dirty(fat_super*sb){
	int r=fat_state_mark(sb,true);
	if(!r)r=fat_flush_media(sb);
	return r;
}

static int fat_close_write_session(fat_super*sb){
	int r=0;
	if(!sb)return 0;
	if(sb->read_only)return sync_mapping_buffers(&sb->buffers);
	if((r=fat_fsinfo_sync(sb))==0)r=fat_flush_media(sb);
	if(!r)r=fat_mark_clean(sb);
	if(!r)sb->dirty=false;
	return r;
}

int fat_super_shutdown(filesystem*fs,bool*finished){
	fat_super*sb=fs->userdata;
	bool retry_clean,was_read_only;
	int r=0;
	mutex_lock_uninterruptible(&sb->lock);
	if(sb->crashed)
		log_warn(
			"unmounting crashed FAT volume (%s); volume remains dirty",
			strerror(sb->last_error?:ECANCELED)
		);
	else if(sb->failed)
		log_warn(
			"unmounting failed FAT volume (%s); volume remains dirty",
			strerror(sb->last_error?:EIO)
		);
	if(sb->buffers.shutdown){
		*finished=true;
		goto out;
	}
	/* A detected error is never converted back into a clean writable mount. */
	was_read_only=sb->read_only;
	retry_clean=sb->clean_retry&&!sb->error_seen&&!sb->intrinsic_read_only;
	if(retry_clean)sb->read_only=false,sb->clean_retry=false;
	if(was_read_only&&!retry_clean&&!sb->intrinsic_read_only)sb->error_seen=true;
	if(retry_clean)was_read_only=false;
	if(__atomic_load_n(&fs->poisoned,__ATOMIC_ACQUIRE)){
		/* A poisoned volume is never written again, so teardown must finish. */
		sb->read_only=true;
		r=buffer_discard_dirty(&sb->buffers);
	}else if(sb->read_only){
		r=sync_mapping_buffers(&sb->buffers);
		if(r==EROFS&&sb->fallback_read_only&&!sb->error_seen)
			r=buffer_discard_dirty(&sb->buffers);
	}else r=fat_flush_media(sb);
	if(!r&&!sb->read_only&&sb->kind==FAT_KIND_32){
		r=fat_fsinfo_sync(sb);
		if(!r)r=fat_flush_media(sb);
	}
	if(!r&&sb->dirty&&!sb->read_only){
		sb->buffers.closing=true;
		r=fat_mark_clean(sb);
	}
	r=buffer_shutdown_result(&sb->buffers,r,finished);
	if(r)fat_io_error(sb,r);
	if(r&&!sb->intrinsic_read_only)sb->read_only=true;
	/* A transient I/O error may recover; earlier read-only state is damage. */
	if(r==EIO&&!was_read_only&&!sb->error_seen&&!sb->intrinsic_read_only&&!*finished)
		sb->clean_retry=true;
	if(*finished||sb->buffers.closing)sb->read_only=true;
	if(!*finished&&sb->buffers.closing)fs->mount_flags|=MS_RDONLY;
out:
	mutex_unlock(&sb->lock);
	return r;
}

static int fat_umount_cb(filesystem*fs){
	fat_super*sb=fs?fs->userdata:NULL;
	bool finished;
	if(!sb)return EINVAL;
	int r=fat_super_shutdown(fs,&finished);
	if(!finished)return r;
	mutex_lock_uninterruptible(&sb->lock);
	fat_node_unref_locked(sb->root);
	fat_nodes_destroy(sb);
	mutex_unlock(&sb->lock);
	buffer_writeback_destroy(&sb->buffers);
	fat_release_claim(sb,fs);
	free(sb->location_index);
	free(sb->inode_index);
	free(sb->dir_window);
	fs->userdata=NULL;
	free(sb);
	return r;
}

int fat_remount_readonly(filesystem*fs){
	fat_super*sb=fs?fs->userdata:NULL;
	bool dirty;
	int r;
	if(!sb)RET(EINVAL);
	mutex_lock(&sb->lock);
	dirty=sb->dirty&&!sb->read_only;
	r=fat_close_write_session(sb);
	if(!r&&sb->claimed&&!sb->shared_claim){
		r=blk_convert_range(sb->disk,sb,sb->claim_start,sb->claim_count,true);
		if(!r)sb->shared_claim=true;
	}
	if(r){
		int close_error=r;
		if(dirty){
			sb->dirty=true;
			int restore_error=fat_mark_dirty(sb);
			if(restore_error)close_error=restore_error;
		}
		sb->read_only=true;
		fs->mount_flags|=MS_RDONLY;
		fs->fixed_flags|=MS_RDONLY;
		r=close_error;
	}else{
		sb->dirty=false;
		sb->read_only=true;
		fs->mount_flags|=MS_RDONLY;
		fs->fixed_flags|=MS_RDONLY;
	}
	mutex_unlock(&sb->lock);
	return r;
}

int fat_mount(file*at,gendisk*disk,const char*name,filesystem**out){
	if(unlikely(!disk))RET(EINVAL);
	return filesystem_mount(at,"fat",name?:disk->name,disk,out);
}

/* Callbacks are installed in driver.c without exporting implementation detail. */
int fat_super_mount(filesystem*fs,file*root){
	return fat_mount_cb(fs,root);
}

int fat_super_umount(filesystem*fs){
	return fat_umount_cb(fs);
}
