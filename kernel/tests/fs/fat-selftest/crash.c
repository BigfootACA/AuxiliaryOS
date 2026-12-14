/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"fat-selftest-private.h"

static bool check(bool ok,const char*what){
	if(!ok)log_error("FAIL: %s",what);
	return ok;
}

static size_t test_cluster_bytes(fat_super*sb){
	return (size_t)sb->bytes_per_sector*sb->sectors_per_cluster;
}

static int first_free_cluster(fat_super*sb,uint32_t*out){
	uint32_t cluster=sb->free_hint,value;
	if(!fat_cluster_valid(sb,cluster))cluster=2;
	for(uint32_t attempts=0;attempts<sb->data_clusters;attempts++){
		if(fat_entry_get(sb,cluster,&value)!=0)return EIO;
		if(!value){*out=cluster;return 0;}
		cluster=cluster==sb->max_cluster?2:cluster+1;
	}
	return ENOSPC;
}

static int fill_cluster(fat_test_disk*td,fat_super*sb,uint32_t cluster,uint8_t value){
	uint8_t fill[256];
	uint64_t off=fat_cluster_offset(sb,cluster);
	size_t left=test_cluster_bytes(sb),part;
	memset(fill,value,sizeof(fill));
	while(left){
		part=MIN(left,sizeof(fill));
		if(fat_test_image_write(td,off,fill,part)!=0)return EIO;
		off+=part,left-=part;
	}
	return 0;
}

static int fat_growth_crash_selftest(void){
	fat_test_disk*td=NULL;
	fat_test_mount mount={0};
	file*fo=NULL;
	fat_super*sb=NULL;
	uint8_t*pattern=NULL,*readback=NULL;
	uint8_t*cluster_data=NULL;
	size_t written=0,size=0,bytes;
	uint32_t cluster=0;
	uint64_t off;
	int r=0,close_r;
	if(!(td=zalloc(sizeof(*td))))return ENOMEM;
	if(!(pattern=malloc(BLOCK_SECTOR_SIZE))||!(readback=malloc(BLOCK_SECTOR_SIZE))){
		r=ENOMEM;
		goto out;
	}
	if((r=fat_test_disk_init(td,FAT_KIND_16))!=0)goto out;
	if((r=fat_test_mount_open(td,&mount))!=0)goto out;
	sb=mount.fs->userdata;
	if(!check(sb&&file_create(mount.root,&fo,"CRASH.TXT",FILE_RW,0600)==0,
		"create the growth crash fixture")){r=EIO;goto out;}
	for(size_t i=0;i<BLOCK_SECTOR_SIZE;i++)pattern[i]=(uint8_t)i;
	if(!check(file_write(fo,pattern,BLOCK_SECTOR_SIZE,&written)==0&&
		written==BLOCK_SECTOR_SIZE,"fill the first cluster")){r=EIO;goto out;}
	if((r=first_free_cluster(sb,&cluster))!=0){check(false,"find a free growth cluster");goto out;}
	if(!check(fill_cluster(td,sb,cluster,0x5a)==0,"seed stale bytes in the next free cluster")){
		r=EIO;
		goto out;
	}
	bytes=test_cluster_bytes(sb);
	sb->write_crash_stage=1;
	r=file_write(fo,"Z",1,&written);
	sb->write_crash_stage=0;
	if(!check(r==EIO&&written==0,"stop after linking before publishing the new size")){
		r=EIO;
		goto out;
	}
	file_unref(fo),fo=NULL;
	close_r=fat_test_mount_close(&mount);
	if(close_r){r=close_r;goto out;}
	if((r=fat_test_mount_open(td,&mount))!=0)goto out;
	if(!check(file_lookup(mount.root,&fo,"CRASH.TXT",FILE_READ)==0,
		"reopen the file after the crash point")){r=EIO;goto out;}
	if(!check(file_get_size(fo,&size)==0&&size==BLOCK_SECTOR_SIZE,
		"crash leaves the old file size visible")){r=EIO;goto out;}
	if(!check(file_read(fo,readback,BLOCK_SECTOR_SIZE,&written)==0&&
		written==BLOCK_SECTOR_SIZE&&!memcmp(readback,pattern,BLOCK_SECTOR_SIZE),
		"crash leaves the old file contents intact")){r=EIO;goto out;}
	if(!(cluster_data=malloc(bytes))){r=ENOMEM;goto out;}
	off=fat_cluster_offset(fat_file_super(fo),cluster);
	if(!check(fat_test_image_read(td,off,cluster_data,bytes)==0,
		"read the unpublished cluster after recovery")){r=EIO;goto out;}
	bool zero_tail=true;
	for(size_t i=1;i<bytes;i++)if(cluster_data[i]){zero_tail=false;break;}
	if(!check(cluster_data[0]=='Z'&&zero_tail,
		"unpublished cluster tail is zero, not stale file data"))r=EIO;
out:
	if(fo)file_unref(fo);
	if(mount.fs){
		close_r=fat_test_mount_close(&mount);
		if(!r)r=close_r;
	}
	fat_test_disk_destroy(td);
	free(td);
	free(cluster_data);
	free(readback);
	free(pattern);
	return r;
}

static int crash_boot_read(
	fat_test_disk*td,fat_kind kind,bool*backup_dirty,bool*dirty
){
	uint8_t boot[BLOCK_SECTOR_SIZE];
	unsigned off=fat_boot_state_offset(kind);
	int r;
	if((r=fat_test_image_read(td,0,boot,sizeof(boot))))return r;
	*dirty=!!(boot[off]&1);
	if(backup_dirty){
		*backup_dirty=false;
		if(kind==FAT_KIND_32){
			uint16_t backup=fat_get_le16(boot+50);
			if(backup){
				if((r=fat_test_image_read(
					td,(uint64_t)backup*BLOCK_SECTOR_SIZE,boot,sizeof(boot)
				)))return r;
				*backup_dirty=!!(boot[off]&1);
			}
		}
	}
	return 0;
}

static int crash_boot_write(fat_test_disk*td,fat_kind kind,bool dirty){
	uint8_t boot[BLOCK_SECTOR_SIZE];
	unsigned off=fat_boot_state_offset(kind);
	uint16_t backup=0;
	int r;
	if((r=fat_test_image_read(td,0,boot,sizeof(boot))))return r;
	if(dirty)boot[off]|=1;else boot[off]&=(uint8_t)~1;
	if(kind==FAT_KIND_32)backup=fat_get_le16(boot+50);
	if((r=fat_test_image_write(td,0,boot,sizeof(boot))))return r;
	if(backup){
		if((r=fat_test_image_read(
			td,(uint64_t)backup*BLOCK_SECTOR_SIZE,boot,sizeof(boot)
		)))return r;
		if(dirty)boot[off]|=1;else boot[off]&=(uint8_t)~1;
		if((r=fat_test_image_write(
			td,(uint64_t)backup*BLOCK_SECTOR_SIZE,boot,sizeof(boot)
		)))return r;
	}
	return 0;
}

static int crash_fat1_write(fat_test_disk*td,fat_kind kind,bool clean){
	uint32_t bit,value;
	if(kind==FAT_KIND_12)return 0;
	bit=kind==FAT_KIND_16?0x8000U:0x08000000U;
	if(fat_test_image_entry_get(td,kind,0,1,&value))return EIO;
	value=clean?(value|bit):(value&~bit);
	return fat_test_image_entry(td,kind,1,value);
}

static bool crash_fat1_clean(
	fat_test_disk*td,fat_kind kind,unsigned copy
){
	uint32_t bit,value;
	if(kind==FAT_KIND_12)return false;
	bit=kind==FAT_KIND_16?0x8000U:0x08000000U;
	if(fat_test_image_entry_get(td,kind,copy,1,&value))return false;
	return !!(value&bit);
}

static int crash_dirty_cycle(fat_kind kind){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	file*fo=NULL;
	uint8_t data[32];
	size_t done=0;
	bool dirty=false,backup=false;
	uint32_t value;
	int r=ENOMEM,close_r;
	if(!td)return r;
	if((r=fat_test_disk_init(td,kind)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if(!check(!sb->read_only,"dirty cycle mounts FAT writable")){r=EIO;goto out;}
	if(!check(
		crash_boot_read(td,kind,&backup,&dirty)==0&&dirty&&
		(kind!=FAT_KIND_32||backup),
		"writable FAT mount records dirty boot state"
	)){r=EIO;goto out;}
	if(kind==FAT_KIND_12){
		if(!check(
			fat_entry_get(sb,1,&value)==0&&value==0x0fffU,
			"FAT12 keeps the reserved FAT[1] value"
		)){r=EIO;goto out;}
	}else if(!check(
		!crash_fat1_clean(td,kind,0)&&!crash_fat1_clean(td,kind,1),
		"writable FAT16/32 mount clears every FAT[1] clean bit"
	)){r=EIO;goto out;}
	if((r=fat_test_create(mount.root,"STATE.BIN",&fo)))goto out;
	memzero(data,sizeof(data));
	if((r=file_write(fo,data,sizeof(data),&done))||done!=sizeof(data)){r=r?:EIO;goto out;}
	file_unref(fo),fo=NULL;
	if((close_r=fat_test_mount_close(&mount))){r=close_r;goto out;}
	if(!check(
		crash_boot_read(td,kind,&backup,&dirty)==0&&!dirty&&!backup,
		"clean unmount clears primary and backup dirty state"
	)){r=EIO;goto out;}
	if(kind!=FAT_KIND_12&&!check(
		crash_fat1_clean(td,kind,0)&&crash_fat1_clean(td,kind,1),
		"clean unmount restores every FAT[1] clean bit"
	)){r=EIO;goto out;}
	if((r=fat_test_mount_open_flags(td,&mount,FAT_MOUNT_NO_RECOVERY)))goto out;
	if(!check(!mount.fs->userdata||!((fat_super*)mount.fs->userdata)->was_dirty,
		"clean FAT volume opens without recovery")){r=EIO;goto out;}
	if((close_r=fat_test_mount_close(&mount))){r=close_r;goto out;}
	if(kind!=FAT_KIND_12){
		if((r=crash_boot_write(td,kind,true)))goto out;
		if((r=fat_test_mount_open(td,&mount)))goto out;
		if(!check(((fat_super*)mount.fs->userdata)->was_dirty,
			"boot-sector dirty state alone triggers recovery")){r=EIO;goto out;}
		if((close_r=fat_test_mount_close(&mount))){r=close_r;goto out;}
		if((r=crash_boot_write(td,kind,false)))goto out;
		if((r=crash_fat1_write(td,kind,false)))goto out;
		if((r=fat_test_mount_open(td,&mount)))goto out;
		if(!check(((fat_super*)mount.fs->userdata)->was_dirty,
			"FAT[1] clean bit alone triggers recovery")){r=EIO;goto out;}
		if((close_r=fat_test_mount_close(&mount))){r=close_r;goto out;}
	}
	r=0;
out:
	if(fo)file_unref(fo);
	if(mount.fs)fat_test_mount_close(&mount);
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int crash_fat12_no_marker(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	uint8_t boot[BLOCK_SECTOR_SIZE];
	file*fo=NULL;
	int r=ENOMEM,close_r;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_12)))goto out;
	if((r=fat_test_image_read(td,0,boot,sizeof(boot))))goto out;
	boot[38]=0;
	if((r=fat_test_image_write(td,0,boot,sizeof(boot))))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	fat_super*sb=mount.fs->userdata;
	if(!check(
		sb->read_only&&has_bit(mount.fs->mount_flags,MS_RDONLY)&&
		has_bit(mount.fs->fixed_flags,MS_RDONLY),
		"FAT12 without a dirty marker stays read-only"
	)){r=EIO;goto out;}
	if(!check(
		fat_test_create(mount.root,"RO.BIN",&fo)==EROFS,
		"read-only FAT12 refuses creation"
	)){r=EIO;goto out;}
	r=0;
out:
	if(fo)file_unref(fo);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int crash_mirror_repair(fat_kind kind){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	file*fo=NULL;
	uint8_t payload[BLOCK_SECTOR_SIZE],readback[BLOCK_SECTOR_SIZE];
	size_t done=0;
	uint32_t cluster=0,left=0,right=0;
	int r=ENOMEM,close_r;
	if(!td)return r;
	for(size_t i=0;i<sizeof(payload);i++)payload[i]=(uint8_t)(i*29U+3U);
	if((r=fat_test_disk_init(td,kind)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if((r=fat_test_create(mount.root,"MIRROR.BIN",&fo)))goto out;
	if((r=file_write(fo,payload,sizeof(payload),&done))||done!=sizeof(payload)){r=r?:EIO;goto out;}
	cluster=fat_file_node(fo)->start;
	file_unref(fo),fo=NULL;
	if(!check(cluster>=2,"mirror fixture owns a cluster")){r=EIO;goto out;}
	if((close_r=fat_test_mount_close(&mount))){r=close_r;goto out;}
	if((r=fat_test_image_entry_set_copy(td,kind,1,cluster,0)))goto out;
	if((r=crash_boot_write(td,kind,true)))goto out;
	if((r=crash_fat1_write(td,kind,false)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if(!check(sb->was_dirty,"divergent FAT mirrors mount as dirty")){r=EIO;goto out;}
	if(fat_test_image_entry_get(td,kind,0,cluster,&left)||
		fat_test_image_entry_get(td,kind,1,cluster,&right)){r=EIO;goto out;}
	if(!check(left==right&&fat_value_eoc(sb,left),
		"dirty mount repairs divergent FAT mirrors")){r=EIO;goto out;}
	if((r=file_lookup(mount.root,&fo,"MIRROR.BIN",FILE_READ)))goto out;
	if((r=file_read(fo,readback,sizeof(readback),&done))||done!=sizeof(readback)||
		memcmp(payload,readback,sizeof(payload))){r=r?:EIO;goto out;}
	file_unref(fo),fo=NULL;
	if((close_r=fat_test_mount_close(&mount))){r=close_r;goto out;}
	r=0;
out:
	if(fo)file_unref(fo);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int crash_mirror_rollback(bool pread){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	uint32_t before[2]={0},after[2]={0};
	int r=ENOMEM,close_r;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if(fat_test_image_entry_get(td,FAT_KIND_32,0,10,&before[0])||
		fat_test_image_entry_get(td,FAT_KIND_32,1,10,&before[1])){r=EIO;goto out;}
	if(pread){
		td->fail_read=true;
		td->fail_read_sector=sb->reserved_sectors+sb->sectors_per_fat;
	}else{
		td->fail_write=true;
		td->fail_write_sector=sb->reserved_sectors+sb->sectors_per_fat;
	}
	r=fat_entry_set(sb,10,0x0fffffff);
	td->fail_read=false;
	td->fail_write=false;
	if(!check(
		r==EIO&&sb->read_only&&sb->failed&&
		fat_test_image_entry_get(td,FAT_KIND_32,0,10,&after[0])==0&&
		fat_test_image_entry_get(td,FAT_KIND_32,1,10,&after[1])==0&&
		after[0]==before[0]&&after[1]==before[1],
		pread?"a failed mirror pre-read restores written FAT copies":
			"a failed second FAT copy restores the first copy"
	)){r=EIO;goto out;}
	r=0;
out:
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int crash_fsinfo_recovery(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	uint32_t value=0,actual=0;
	uint8_t info[512];
	int r=ENOMEM,close_r;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_image_fsinfo_set(td,7)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	if((close_r=fat_test_mount_close(&mount))){r=close_r;goto out;}
	if((r=fat_test_image_fsinfo_get(td,&value)))goto out;
	if(!check(value==UINT32_MAX,"a clean mount writes unknown FSInfo rather than a stale count")){
		r=EIO;goto out;
	}
	fat_test_disk_destroy(td);
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_image_fsinfo_set(td,7)))goto out;
	if((r=fat_test_image_entry(td,FAT_KIND_32,10,0x0fffffff)))goto out;
	if((r=crash_boot_write(td,FAT_KIND_32,true)))goto out;
	if((r=crash_fat1_write(td,FAT_KIND_32,false)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if(!check(
		sb->was_dirty&&sb->free_count_valid&&
		fat_entry_get(sb,10,&value)==0&&value==0,
		"dirty recovery reclaims orphan clusters and recounts free space"
	)){r=EIO;goto out;}
	if((r=fat_recount_free(sb,&actual))||sb->free_clusters!=actual){r=r?:EIO;goto out;}
	if((r=fat_test_image_fsinfo_get(td,&value)))goto out;
	if((r=fat_test_image_read(td,sb->fsinfo_sector*sb->bytes_per_sector,info,sizeof(info))))goto out;
	if(!check(
		value==actual&&
		fat_get_le32(info)==0x41615252U&&
		fat_get_le32(info+484)==0x61417272U&&
		fat_get_le32(info+508)==0xaa550000U,
		"dirty recovery publishes the recounted FSInfo free count"
	)){r=EIO;goto out;}
	if((close_r=fat_test_mount_close(&mount))){r=close_r;goto out;}
	r=0;
out:
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int crash_payload_rollback(bool grow){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	fat_dirent de;
	file*fo=NULL;
	uint8_t payload[1300];
	size_t done=0,size=0;
	uint32_t first,next,value;
	int r=ENOMEM,close_r;
	if(!td)return r;
	for(size_t i=0;i<sizeof(payload);i++)payload[i]=(uint8_t)(i*37U+11U);
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if((r=fat_test_create(mount.root,"PAYLOAD.BIN",&fo)))goto out;
	if(grow&&((r=file_write(fo,payload,1024,&done))||done!=1024)){r=r?:EIO;goto out;}
	first=grow?fat_file_node(fo)->start:sb->free_hint;
	next=sb->free_hint;
	if(grow)first=fat_file_node(fo)->start;
	if(!first||next<3||next>sb->max_cluster){r=EIO;goto out;}
	done=0;
	td->fail_write_from=sb->first_data_sector+(grow?2U:1U);
	r=grow?file_truncate(fo,5000):file_write(fo,payload,sizeof(payload),&done);
	td->fail_write_from=(sector_t)-1;
	if(!check(r==EIO,"a data-area write failure fails the FAT operation")){goto out;}
	if(!grow&&done!=0){r=EIO;goto out;}
	if(!check(
		file_get_size(fo,&size)==0&&size==(grow?1024U:0U)&&sb->failed&&sb->read_only,
		"a failed payload write poisons the mount and keeps the old size"
	)){r=EIO;goto out;}
	if(!check(
		fat_dir_find(fat_file_node(mount.root),"PAYLOAD.BIN",&de)==0&&
		de.size==size&&de.start==(grow?first:0U),
		"a failed payload write keeps the old directory extent"
	)){r=EIO;goto out;}
	bool chain_clean=true;
	for(uint32_t cluster=first+(grow?2U:0U);cluster<next+8U&&chain_clean;cluster++)
		for(unsigned copy=0;copy<2U;copy++)
			if(fat_test_image_entry_get(td,FAT_KIND_32,copy,cluster,&value)!=0||value)
				chain_clean=false;
	if(!check(chain_clean,"a failed allocation leaves no unpublished FAT chain")){
		r=EIO;
		goto out;
	}
	r=0;
out:
	if(fo)file_unref(fo);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int crash_recovery_imprint(fat_kind kind){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	file*fo=NULL;
	uint8_t boot[BLOCK_SECTOR_SIZE],raw[32],data[512],readback[512];
	size_t done=0;
	uint16_t bps,reserved,root_entries,spf16;
	uint8_t fats,spc;
	uint32_t spf,root_secs,first_root,first_data,root_off,slots,empty=UINT32_MAX;
	uint32_t first,orphan,value,eoc;
	int r=ENOMEM,close_r;
	if(!td)return r;
	for(size_t i=0;i<sizeof(data);i++)data[i]=(uint8_t)(i*13U+7U);
	if((r=fat_test_disk_init(td,kind)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if((r=fat_test_create(mount.root,"TRIM.BIN",&fo)))goto out;
	if((r=file_write(fo,data,sizeof(data),&done))||done!=sizeof(data)){r=r?:EIO;goto out;}
	first=fat_file_node(fo)->start;
	orphan=sb->max_cluster;
	if((r=fat_entry_get(sb,orphan,&value))||value){r=EIO;goto out;}
	file_unref(fo),fo=NULL;
	if((close_r=fat_test_mount_close(&mount))){r=close_r;goto out;}
	if((r=fat_test_image_read(td,0,boot,sizeof(boot))))goto out;
	bps=fat_get_le16(boot+11),spc=boot[13],reserved=fat_get_le16(boot+14);
	fats=boot[16],root_entries=fat_get_le16(boot+17);
	spf16=fat_get_le16(boot+22),spf=spf16?:fat_get_le32(boot+36);
	root_secs=((uint32_t)root_entries*32U+bps-1U)/bps;
	first_root=reserved+(uint32_t)fats*spf;
	first_data=first_root+root_secs;
	if(kind==FAT_KIND_32){
		uint32_t root_cluster=fat_get_le32(boot+44)&0x0fffffffU;
		root_off=(first_data+(root_cluster-2U)*spc)*bps;
		slots=(uint32_t)bps*spc/32U;
	}else{
		root_off=(uint64_t)first_root*bps;
		slots=root_entries;
	}
	for(uint32_t i=0;i+2U<slots;i++){
		if(fat_test_image_read(td,(uint64_t)root_off+i*32U,raw,sizeof(raw))){r=EIO;goto out;}
		if(!raw[0]){empty=i;break;}
	}
	if(empty==UINT32_MAX){r=ENOSPC;goto out;}
	memzero(raw,sizeof(raw));
	raw[0]=0x42,raw[11]=FAT_ATTR_LFN,raw[13]=0x5a;
	if(fat_test_image_write(td,(uint64_t)root_off+empty*32U,raw,32)){r=EIO;goto out;}
	memzero(raw,sizeof(raw));
	raw[0]=0x01,raw[11]=FAT_ATTR_LFN,raw[13]=0x5a;
	if(fat_test_image_write(td,(uint64_t)root_off+(empty+1U)*32U,raw,32)){r=EIO;goto out;}
	memzero(raw,sizeof(raw));
	if(fat_test_image_write(td,(uint64_t)root_off+(empty+2U)*32U,raw,32)){r=EIO;goto out;}
	if((r=fat_test_image_entry(td,kind,first,orphan)))goto out;
	eoc=kind==FAT_KIND_12?0x0fffU:kind==FAT_KIND_16?0xffffU:0x0fffffffU;
	if((r=fat_test_image_entry(td,kind,orphan,eoc)))goto out;
	if((r=crash_boot_write(td,kind,true)))goto out;
	if((r=crash_fat1_write(td,kind,false)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if(!check(
		sb->was_dirty&&fat_entry_get(sb,first,&value)==0&&fat_value_eoc(sb,value)&&
		fat_entry_get(sb,orphan,&value)==0&&value==0,
		"dirty recovery trims an overlong file chain and frees its tail"
	)){r=EIO;goto out;}
	if(!check(
		fat_test_image_read(td,(uint64_t)root_off+empty*32U,raw,32)==0&&raw[0]==0xe5,
		"dirty recovery removes orphaned LFN slots"
	)){r=EIO;goto out;}
	if((r=file_lookup(mount.root,&fo,"TRIM.BIN",FILE_READ)))goto out;
	memzero(readback,sizeof(readback));
	if(!check(
		file_read(fo,readback,sizeof(readback),&done)==0&&
		done==sizeof(readback)&&!memcmp(data,readback,sizeof(data)),
		"dirty recovery keeps the committed file readable"
	)){r=EIO;goto out;}
	file_unref(fo),fo=NULL;
	if((close_r=fat_test_mount_close(&mount))){r=close_r;goto out;}
	r=0;
out:
	if(fo)file_unref(fo);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int crash_rename_stage(uint8_t stage){
	static const char old_name[]="A long VFAT source filename spanning several slots.txt";
	static const char new_name[]="A renamed VFAT target filename spanning many more slots.txt";
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	file*fo=NULL,*again=NULL;
	fat_dirent de;
	uint8_t payload[1300],readback[1300];
	size_t done=0,owners=0;
	uint32_t start=0;
	int r=ENOMEM,close_r;
	if(!td)return r;
	for(size_t i=0;i<sizeof(payload);i++)payload[i]=(uint8_t)(i*41U+9U);
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if((r=fat_test_create(mount.root,old_name,&fo)))goto out;
	if((r=file_write(fo,payload,sizeof(payload),&done))||done!=sizeof(payload)){r=r?:EIO;goto out;}
	start=fat_file_node(fo)->start;
	sb->rename_crash_stage=stage;
	r=fat_dir_relocate(fat_file_node(fo),fat_file_node(mount.root),new_name,false);
	sb->rename_crash_stage=0;
	if(!check(r==ECANCELED,"rename stops at the requested crash stage")){r=EIO;goto out;}
	sb->read_only=true;
	file_unref(fo),fo=NULL;
	if((close_r=fat_test_mount_close(&mount))){r=close_r;goto out;}
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if(!check(sb->was_dirty,"rename crash leaves the volume dirty")){r=EIO;goto out;}
	if((r=file_lookup(mount.root,&again,new_name,FILE_READ)))goto out;
	memzero(readback,sizeof(readback));
	if((r=file_read(again,readback,sizeof(readback),&done))||
		done!=sizeof(readback)||memcmp(payload,readback,sizeof(payload))){r=r?:EIO;goto out;}
	file_unref(again),again=NULL;
	if(file_lookup(mount.root,&again,old_name,FILE_READ)!=ENOENT){r=EIO;goto out;}
	for(size_t i=0;;i++){
		int nr=fat_dir_nth(fat_file_node(mount.root),i,&de);
		if(nr==ENOENT)break;
		if(nr){r=nr;goto out;}
		if(de.start==start)owners++;
	}
	if(!check(owners==1,"rename recovery leaves exactly one chain owner")){r=EIO;goto out;}
	if(!check(
		fat_dir_find(fat_file_node(mount.root),new_name,&de)==0&&
		!strcmp(de.name,new_name)&&de.lfn_count>=3&&!(de.attr&0x40),
		"rename recovery keeps the multi-slot LFN without a marker"
	)){r=EIO;goto out;}
	if((close_r=fat_test_mount_close(&mount))){r=close_r;goto out;}
	r=0;
out:
	if(again)file_unref(again);
	if(fo)file_unref(fo);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int fat_write_crash_selftest(void){
	int r;
	if((r=fat_growth_crash_selftest())!=0)return r;
	if((r=crash_dirty_cycle(FAT_KIND_12)))return r;
	if((r=crash_dirty_cycle(FAT_KIND_16)))return r;
	if((r=crash_dirty_cycle(FAT_KIND_32)))return r;
	if((r=crash_fat12_no_marker()))return r;
	if((r=crash_mirror_repair(FAT_KIND_12)))return r;
	if((r=crash_mirror_repair(FAT_KIND_32)))return r;
	if((r=crash_mirror_rollback(false)))return r;
	if((r=crash_mirror_rollback(true)))return r;
	if((r=crash_fsinfo_recovery()))return r;
	if((r=crash_payload_rollback(false)))return r;
	if((r=crash_payload_rollback(true)))return r;
	if((r=crash_recovery_imprint(FAT_KIND_12)))return r;
	if((r=crash_recovery_imprint(FAT_KIND_16)))return r;
	if((r=crash_recovery_imprint(FAT_KIND_32)))return r;
	if((r=crash_rename_stage(1)))return r;
	if((r=crash_rename_stage(2)))return r;
	return 0;
}

REGISTER_DRIVER_SELFTEST(
	fat_write_crash,"fat-write-crash","FAT growth does not publish stale cluster data",
	fat_write_crash_selftest,SELFTEST_EXPLICIT
);
