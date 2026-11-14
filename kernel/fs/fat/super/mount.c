#include"../fat.h"

static void fat_release_claim(fat_super*sb,filesystem*fs){
	if(unlikely(!sb||!sb->claimed))return;
	if(sb->claim_count)blk_release_range(sb->disk,sb,sb->claim_start,sb->claim_count);
	else if(sb->shared_claim)blk_release_shared(sb->disk);
	else blk_release(sb->disk,fs);
	sb->claimed=false;
}

int fat_mount_cb(filesystem*fs,file*root){
	uint8_t boot[512];
	uint64_t disk_bytes,fat_bytes,entries;
	uint32_t total,spf,root_secs,data_secs,clusters,root_cluster=0,usable_max;
	uint16_t bps,reserved,root_entries,fsinfo=0,ext_flags=0;
	uint8_t spc,fats;
	fat_super*sb;
	gendisk*disk;
	int r;
	if(unlikely(!fs||!root))RET(EINVAL);
	if((sb=fs->userdata)){
		mutex_lock(&sb->lock);
		fat_attach(root,sb->root);
		mutex_unlock(&sb->lock);
		return 0;
	}
	if(unlikely(!(disk=fs->source)))RET(ENODEV);
	fs->dev=disk->dev;
	if(unlikely(disk->capacity>UINT64_MAX/BLOCK_SECTOR_SIZE))RET(EOVERFLOW);
	if(unlikely(!(sb=zalloc(sizeof(*sb)))))RET(ENOMEM);
	sb->disk=disk;
	sb->media_generation=blk_disk_media_generation(disk);
	sb->read_only=blk_disk_read_only(disk)||has_bit(fs->mount_flags,MS_RDONLY);
	sb->shared_claim=sb->read_only;
	sb->claim_start=0;
	sb->claim_count=disk->capacity;
	r=sb->shared_claim?blk_claim_range_shared(disk,sb,sb->claim_start,sb->claim_count):
		blk_claim_range(disk,sb,sb->claim_start,sb->claim_count);
	if(unlikely(r!=0))goto fail;
	sb->claimed=true;
	mutex_init(&sb->lock,"fat");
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
			!spc||(spc&(spc-1))||spc>128||!reserved||!fats||!total||!spf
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
	if(sb->read_only)fs->mount_flags|=MS_RDONLY;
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
	sb->first_data_sector=sb->first_root_sector+root_secs;
	sb->max_cluster=usable_max,sb->data_clusters=usable_max-1;
	sb->root_cluster=root_cluster,sb->free_hint=2,sb->fsinfo_sector=fsinfo;
	sb->volume_bytes=(uint64_t)total*bps;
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
	if(!sb->read_only&&sb->kind!=FAT_KIND_12){
		uint32_t state,clean=sb->kind==FAT_KIND_16?0x8000:0x08000000;
		if(unlikely((r=fat_entry_get(sb,1,&state))!=0))goto fail;
		sb->was_dirty=!(state&clean);
		if(unlikely((r=fat_entry_set(sb,1,state&~clean))!=0))goto fail;
		sb->dirty=true;
		if(unlikely((r=fat_flush_media(sb))!=0))goto fail;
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
	fs->userdata=sb;
	mutex_lock(&sb->lock);
	fat_attach(root,sb->root);
	mutex_unlock(&sb->lock);
	if(fs->anonymous)
		log_debug("opened direct FAT%u volume %s%s",(unsigned)sb->kind,fs->source_name,sb->read_only?", read-only":"");
	else log_info("mounted FAT%u volume: %u sectors, %u bytes/sector, %u sectors/cluster%s",(unsigned)sb->kind,total,bps,spc,sb->read_only?", read-only":"");
	return 0;
fail:
	fat_release_claim(sb,fs);
	free(sb->location_index);
	free(sb->inode_index);
	free(sb->dir_window);
	free(sb);
	return r;
}

static int fat_umount_cb(filesystem*fs){
	fat_super*sb;
	int r=0,flush;
	if(unlikely(!fs||!(sb=fs->userdata)))RET(EINVAL);
	fs->userdata=NULL;
	mutex_lock(&sb->lock);
	if(!sb->read_only)r=fat_flush_media(sb);
	if(!r&&sb->dirty&&!sb->was_dirty&&!sb->read_only){
		uint32_t state,clean=sb->kind==FAT_KIND_16?0x8000:0x08000000;
		if((r=fat_entry_get(sb,1,&state))==0)
			r=fat_entry_set(sb,1,state|clean);
		if(!r&&(flush=fat_flush_media(sb))!=0)r=flush;
	}
	fat_node_unref_locked(sb->root);
	if(sb->nodes){
		fat_node*n=sb->nodes;
		while(n){
			fat_node*next=n->next;
			free(n);
			n=next;
		}
	}
	mutex_unlock(&sb->lock);
	fat_release_claim(sb,fs);
	free(sb->location_index);
	free(sb->inode_index);
	free(sb->dir_window);
	free(sb);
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
