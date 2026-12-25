/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/log.h>
#include<kernel/mm/vma.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/task-api.h>
#include<kernel/task/signal.h>
#include<kernel/time/timer.h>
#include<stdio.h>
#include"fat-selftest-private.h"

static bool check(bool ok,const char*what){
	if(!ok)log_error("FAIL: %s",what);
	return ok;
}

typedef struct crash_log_query{
	const char*want;
	size_t len;
	bool found;
}crash_log_query;

static int crash_log_cb(const log_record_info*record,void*priv){
	crash_log_query*query=priv;
	if(record->level!=LOG_WARNING||record->length<query->len)return 0;
	for(size_t i=0;i+query->len<=record->length;i++){
		if(memcmp(record->message+i,query->want,query->len)==0){
			query->found=true;
			return 1;
		}
	}
	return 0;
}

static uint64_t crash_log_position(void){
	log_state state;
	log_state_get(&state);
	return state.next_sequence;
}

static bool crash_log_has(uint64_t mark,const char*want){
	crash_log_query query={
		.want=want,
		.len=strlen(want),
	};
	log_state state;
	size_t count=0,lost=0;
	int r;
	log_state_get(&state);
	r=log_records_after(
		mark-1U,mark>1U,1024,crash_log_cb,&query,&count,&lost,&state
	);
	return r==0&&query.found;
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

static void crash_image_free(fat_test_sector*image){
	fat_test_sector*next;
	for(;image;image=next){
		next=image->next;
		free(image);
	}
}

/* Snapshot only sectors the sparse test medium has materialized. */
static int crash_image_copy(
	fat_test_disk*td,fat_test_sector**copy,size_t*count
){
	fat_test_sector*image=NULL;
	if(!td||!copy||!count)return EINVAL;
	*copy=NULL,*count=0;
	for(fat_test_sector*source=td->sectors;source;source=source->next){
		fat_test_sector*item=zalloc(sizeof(*item));
		if(!item){
			crash_image_free(image);
			return ENOMEM;
		}
		item->sector=source->sector;
		memcpy(item->data,source->data,sizeof(item->data));
		item->next=image,image=item;
		(*count)++;
	}
	*copy=image;
	return 0;
}

static bool crash_image_equal(
	fat_test_disk*td,const fat_test_sector*image,size_t count
){
	size_t seen=0;
	if(!td)return false;
	for(fat_test_sector*current=td->sectors;current;current=current->next){
		const fat_test_sector*saved=image;
		for(;saved&&saved->sector!=current->sector;saved=saved->next);
		if(!saved||memcmp(saved->data,current->data,sizeof(saved->data)))
			return false;
		seen++;
	}
	return seen==count;
}

static int crash_case_result(const char*name,int r){
	if(r)log_error("FAT crash case %s failed: %s (%d)",name,strerror(r),r);
	return r;
}

/* Cut the power once everything written so far has reached the media. */
static int crash_power_cut(fat_test_mount*mount){
	fat_super*sb=mount->fs->userdata;
	int r=writeback_global_sync_scope(mount->fs);
	if(!r)r=fat_flush_media(sb);
	if(r)return r;
	fat_mark_crashed(sb);
	return fat_test_mount_close(mount);
}

/* A volume which cannot be repaired safely still mounts, but nothing on it changes. */
static int crash_mount_unrepaired(
	fat_test_disk*td,fat_test_mount*mount,const char*reason
){
	unsigned writes=td->writes;
	uint64_t mark=crash_log_position();
	fat_super*sb;
	int r=fat_test_mount_open(td,mount);
	if(r)return r;
	sb=mount->fs->userdata;
	if(!check(
		sb->was_dirty&&sb->read_only&&!sb->failed&&
		has_bit(mount->fs->mount_flags,MS_RDONLY)&&td->writes==writes,
		"an unrepairable volume mounts read-only without a write"
	))return EIO;
	return check(
		crash_log_has(mark,"cannot be repaired safely")&&
		(!reason||crash_log_has(mark,reason)),
		"an unrepairable volume logs the reason"
	)?0:EIO;
}

static int crash_write_text(
	file*dir,const char*name,const char*data,file**out
){
	file*fo=NULL;
	size_t done=0,len=strlen(data);
	int r=file_create(dir,&fo,name,FILE_RW,0600);
	if(!r)r=file_write(fo,data,len,&done);
	if(!r&&done!=len)r=EIO;
	if(r){
		if(fo)file_unref(fo);
		return r;
	}
	*out=fo;
	return 0;
}

static int crash_read_text(
	file*dir,const char*name,char*data,size_t capacity
){
	file*fo=NULL;
	size_t done=0;
	int r=file_lookup(dir,&fo,name,FILE_READ);
	if(!r)r=file_read(fo,data,capacity-1,&done);
	if(!r){
		if(done>=capacity)r=EIO;
		else data[done]=0;
	}
	if(fo)file_unref(fo);
	return r;
}

static int fat_growth_crash_selftest(void){
	fat_test_disk*td=NULL;
	fat_test_mount mount={0};
	file*fo=NULL;
	fat_super*sb=NULL;
	uint8_t*pattern=NULL,*readback=NULL;
	uint8_t*cluster_data=NULL;
	size_t written=0,size=0,bytes;
	uint32_t cluster=0,value=0;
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
	if((r=file_sync(fo)))goto out;
	sb->write_crash_stage=1;
	r=file_write(fo,"Z",1,&written);
	sb->write_crash_stage=0;
	if(!check(r==ECANCELED&&written==0,"stop after linking before publishing the new size")){
		r=EIO;
		goto out;
	}
	file_unref(fo),fo=NULL;
	if((r=fat_test_image_entry_get(td,FAT_KIND_16,0,cluster,&value)))goto out;
	if(!check(value!=0,"the crash leaves a chain longer than the file")){r=EIO;goto out;}
	if((close_r=fat_test_mount_close(&mount))){r=close_r;goto out;}
	if((r=fat_test_mount_open(td,&mount))!=0)goto out;
	sb=mount.fs->userdata;
	if(!check(!sb->read_only&&fat_entry_get(sb,cluster,&value)==0&&!value,
		"recovery trims the chain and stays writable")){r=EIO;goto out;}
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
	}
	return 0;
}

static int crash_boot_write(fat_test_disk*td,fat_kind kind,bool dirty){
	uint8_t boot[BLOCK_SECTOR_SIZE];
	unsigned off=fat_boot_state_offset(kind);
	int r;
	if((r=fat_test_image_read(td,0,boot,sizeof(boot))))return r;
	if(dirty)boot[off]|=1;else boot[off]&=(uint8_t)~1;
	if((r=fat_test_image_write(td,0,boot,sizeof(boot))))return r;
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
		(kind!=FAT_KIND_32||!backup),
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
	uint8_t boot[BLOCK_SECTOR_SIZE],after[BLOCK_SECTOR_SIZE];
	file*fo=NULL;
	char data[32];
	int r=ENOMEM,close_r;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_12)))goto out;
	if((r=fat_test_image_read(td,0,boot,sizeof(boot))))goto out;
	boot[38]=0;
	if((r=fat_test_image_write(td,0,boot,sizeof(boot))))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	fat_super*sb=mount.fs->userdata;
	if(!check(
		!sb->read_only&&!sb->was_dirty&&
		!has_bit(mount.fs->mount_flags,MS_RDONLY),
		"FAT12 without a dirty marker stays writable"
	)){r=EIO;goto out;}
	if((r=crash_write_text(mount.root,"PLAIN.TXT","no marker",&fo)))goto out;
	file_unref(fo),fo=NULL;
	if((r=fat_test_mount_close(&mount)))goto out;
	if((r=fat_test_image_read(td,0,after,sizeof(after))))goto out;
	if(!check(
		!memcmp(boot,after,sizeof(boot)),
		"a boot sector without a marker field is left alone"
	)){r=EIO;goto out;}
	if((r=fat_test_mount_open(td,&mount)))goto out;
	if(!check(
		crash_read_text(mount.root,"PLAIN.TXT",data,sizeof(data))==0&&
		!strcmp(data,"no marker"),
		"FAT12 without a dirty marker keeps what was written"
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
	/* Far enough into the table that mounting has not cached its sector. */
	const uint32_t cluster=2048;
	uint32_t before[2]={0},after[2]={0};
	sector_t sector;
	int r=ENOMEM,close_r;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	sb->buffers.synchronous=true;
	sector=sb->reserved_sectors+sb->sectors_per_fat+cluster*4U/BLOCK_SECTOR_SIZE;
	if(fat_test_image_entry_get(td,FAT_KIND_32,0,cluster,&before[0])||
		fat_test_image_entry_get(td,FAT_KIND_32,1,cluster,&before[1])){r=EIO;goto out;}
	if(pread){
		td->fail_read=true;
		td->fail_read_sector=sector;
	}else{
		td->fail_write=td->fail_write_once=true;
		td->fail_write_sector=sector;
	}
	r=fat_entry_set(sb,cluster,0x0fffffff);
	td->fail_read=false;
	td->fail_write=td->fail_write_once=false;
	if(!check(
		r==EIO&&!sb->read_only&&!sb->failed&&
		fat_test_image_entry_get(td,FAT_KIND_32,0,cluster,&after[0])==0&&
		fat_test_image_entry_get(td,FAT_KIND_32,1,cluster,&after[1])==0&&
		after[0]==before[0]&&after[1]==before[1],
		pread?"a failed mirror pre-read restores written FAT copies":
			"a failed second FAT copy restores the first copy"
	)){r=EIO;goto out;}
	if(!check(
		fat_entry_set(sb,cluster,0x0fffffff)==0&&
		fat_test_image_entry_get(td,FAT_KIND_32,0,cluster,&after[0])==0&&
		fat_test_image_entry_get(td,FAT_KIND_32,1,cluster,&after[1])==0&&
		after[0]==0x0fffffff&&after[1]==0x0fffffff,
		"a rolled back FAT update can be retried"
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
	if(!check(value==7,"dirty recovery does not write FSInfo before sync")){
		r=EIO;
		goto out;
	}
	{
		uint32_t allocated=0;
		if((r=fat_cluster_alloc(sb,&allocated)))goto out;
		if((r=fat_test_image_fsinfo_get(td,&value)))goto out;
		if(!check(value==7,"cluster allocation does not write FSInfo")){
			r=EIO;
			goto out;
		}
	}
	if(!check(
		fat_driver.fs_sync&&fat_driver.fs_sync(mount.fs)==0,
		"fsync flushes FSInfo at the sync boundary"
	)){r=EIO;goto out;}
	if((r=fat_test_image_fsinfo_get(td,&value)))goto out;
	if((r=fat_recount_free(sb,&actual)))goto out;
	if((r=fat_test_image_read(td,sb->fsinfo_sector*sb->bytes_per_sector,info,sizeof(info))))goto out;
	if(!check(
		value==actual&&value==sb->free_clusters&&
		fat_get_le32(info)==0x41615252U&&
		fat_get_le32(info+484)==0x61417272U&&
		fat_get_le32(info+508)==0xaa550000U,
		"sync publishes the recounted FSInfo free count"
	)){r=EIO;goto out;}
	if((close_r=fat_test_mount_close(&mount))){r=close_r;goto out;}
	r=0;
out:
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int crash_alloc_failure(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	uint32_t cluster_free=0,allocated=0,value=0;
	sector_t sector;
	int r=ENOMEM,close_r;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if((r=fat_test_image_fsinfo_set(td,0x12345678U)))goto out;
	if((r=first_free_cluster(sb,&cluster_free)))goto out;
	sector=(sector_t)(
		sb->first_data_sector+
		(uint64_t)(cluster_free-2U)*sb->sectors_per_cluster
	);
	td->fail_write_from=sector;
	r=fat_cluster_alloc(sb,&allocated);
	td->fail_write_from=(sector_t)-1;
	if(!check(r==EIO,"a failed cluster allocation reports EIO")){goto out;}
	if(!check(
		sb->failed&&sb->read_only&&!sb->crashed,
		"a failed cluster allocation poisons the mount"
	)){r=EIO;goto out;}
	for(unsigned copy=0;copy<2U;copy++){
		if((r=fat_test_image_entry_get(
			td,FAT_KIND_32,copy,cluster_free,&value
		)))goto out;
		if(!check(value==0,"a failed allocation frees the reserved cluster")){
			r=EIO;
			goto out;
		}
	}
	if((r=fat_test_image_fsinfo_get(td,&value)))goto out;
	if(!check(
		value==0x12345678U,
		"a failed allocation leaves FSInfo untouched"
	)){r=EIO;goto out;}
	r=0;
out:
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int crash_read_enomem(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	file*fo=NULL;
	uint8_t payload[BLOCK_SECTOR_SIZE],readback[BLOCK_SECTOR_SIZE];
	size_t done=0;
	sector_t sector;
	int r=ENOMEM,close_r;
	if(!td)return r;
	memset(payload,0x5a,sizeof(payload));
	if((r=fat_test_disk_init(td,FAT_KIND_16)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if((r=fat_test_create(mount.root,"READERR.BIN",&fo)))goto out;
	if((r=file_write(fo,payload,sizeof(payload),&done))||done!=sizeof(payload)){
		r=r?:EIO;
		goto out;
	}
	sector=(sector_t)(
		sb->first_data_sector+
		(uint64_t)(fat_file_node(fo)->start-2U)*sb->sectors_per_cluster
	);
	if((r=file_set_pos(fo,0))!=0)goto out;
	td->fail_read=true,td->fail_read_sector=sector,td->fail_read_enomem=true;
	r=file_read(fo,readback,sizeof(readback),&done);
	td->fail_read=false,td->fail_read_enomem=false;
	if(!check(
		r==ENOMEM&&done==0&&!sb->failed&&!sb->read_only&&!sb->crashed,
		"a read allocation failure does not poison the volume"
	)){r=EIO;goto out;}
	td->fail_read=true;
	r=file_read(fo,readback,sizeof(readback),&done);
	td->fail_read=false;
	if(!check(
		r==EIO&&done==0&&!sb->failed&&!sb->read_only&&!sb->crashed,
		"an unreadable data sector fails only the read"
	)){r=EIO;goto out;}
	if((r=file_set_pos(fo,0))!=0)goto out;
	if((r=file_read(fo,readback,sizeof(readback),&done))||
		done!=sizeof(readback)||memcmp(payload,readback,sizeof(payload))){
		r=r?:EIO;
		goto out;
	}
	if(!check(
		file_write(fo,payload,sizeof(payload),&done)==0&&
		done==sizeof(payload)&&file_sync(fo)==0,
		"the volume is still written after a failed read"
	)){r=EIO;goto out;}
	r=0;
out:
	if(fo)file_unref(fo);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int crash_readonly_error(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	file*fo=NULL;
	uint8_t boot[BLOCK_SECTOR_SIZE],raw[32];
	uint16_t bps,reserved,root_entries,spf;
	uint8_t fats;
	uint64_t root_off;
	int r=ENOMEM,close_r;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_16)))goto out;
	if((r=fat_test_image_read(td,0,boot,sizeof(boot))))goto out;
	bps=fat_get_le16(boot+11);
	reserved=fat_get_le16(boot+14);
	fats=boot[16];
	root_entries=fat_get_le16(boot+17);
	spf=fat_get_le16(boot+22);
	if(!bps||!root_entries||!spf){r=EINVAL;goto out;}
	root_off=(uint64_t)(reserved+(uint32_t)fats*spf)*bps;
	memzero(raw,sizeof(raw));
	memcpy(raw,"BAD     BIN",11);
	raw[11]=FAT_ATTR_ARCHIVE;
	fat_put_le16(raw+26,1);
	fat_put_le32(raw+28,512);
	if((r=fat_test_image_write(td,root_off,raw,sizeof(raw))))goto out;
	if((r=fat_test_mount_open_flags(td,&mount,MS_RDONLY)))goto out;
	sb=mount.fs->userdata;
	r=file_lookup(mount.root,&fo,"BAD.BIN",FILE_READ);
	if(!check(
		r==EIO&&!sb->failed&&sb->read_only&&!sb->crashed,
		"read-only bad metadata fails only the operation"
	)){r=EIO;goto out;}
	if(!check(
		fat_driver.fs_sync&&fat_driver.fs_sync(mount.fs)==0,
		"read-only fs_sync returns zero after a bad entry"
	)){r=EIO;goto out;}
	if(!check(
		file_sync(mount.root)==0,
		"read-only fsync succeeds after a bad entry"
	)){r=EIO;goto out;}
	r=0;
out:
	if(fo)file_unref(fo);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int crash_sticky_fsync(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	file*fo=NULL;
	uint8_t payload[BLOCK_SECTOR_SIZE];
	size_t done=0;
	uint64_t mark;
	int r=ENOMEM,close_r;
	if(!td)return r;
	memset(payload,0x5a,sizeof(payload));
	if((r=fat_test_disk_init(td,FAT_KIND_16)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if((r=fat_test_create(mount.root,"ERR.BIN",&fo)))goto out;
	td->fail_write_from=sb->first_data_sector;
	mark=crash_log_position();
	r=file_write(fo,payload,sizeof(payload),&done);
	td->fail_write_from=(sector_t)-1;
	if(!check(
		r==EIO&&done==0&&sb->failed&&sb->read_only&&!sb->crashed,
		"payload failure poisons a writable mount"
	)){r=EIO;goto out;}
	if(!check(
		crash_log_has(mark,"FAT I/O error:")&&
		crash_log_has(mark,"volume is read-only and remains dirty"),
		"the first failure transition logs a warning"
	)){r=EIO;goto out;}
	if(!check(
		fat_driver.fs_sync&&fat_driver.fs_sync(mount.fs)==EIO,
		"fs_sync reports the sticky write failure"
	)){r=EIO;goto out;}
	if(!check(
		file_sync(fo)==EIO,
		"fsync reports the sticky write failure"
	)){r=EIO;goto out;}
	if(fo)file_unref(fo),fo=NULL;
	mark=crash_log_position();
	close_r=fat_test_mount_close(&mount);
	mount.fs=NULL;
	if(close_r){r=close_r;goto out;}
	if(!check(
		crash_log_has(mark,"unmounting FAT volume after an error"),
		"unmounting a failed volume logs a warning"
	)){r=EIO;goto out;}
	r=0;
out:
	if(fo)file_unref(fo);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int crash_sync_retry(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	file*fo=NULL;
	uint8_t payload[BLOCK_SECTOR_SIZE],readback[BLOCK_SECTOR_SIZE];
	size_t done=0;
	sector_t sector;
	uint32_t start,value=0;
	unsigned writes_failed;
	int r=ENOMEM,close_r;
	if(!td)return r;
	memset(payload,0x37,sizeof(payload));
	if((r=fat_test_disk_init(td,FAT_KIND_16)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if((r=fat_test_create(mount.root,"RETRY.BIN",&fo)))goto out;
	if((r=file_write(fo,payload,sizeof(payload),&done))||done!=sizeof(payload)){
		r=r?:EIO;
		goto out;
	}
	start=fat_file_node(fo)->start;
	/* File data is written through, so the sync has the allocation table to write. */
	sector=sb->first_fat_sector+start*2U/BLOCK_SECTOR_SIZE;
	td->fail_write=true,td->fail_write_once=true,td->fail_write_sector=sector;
	r=fat_driver.fs_sync?fat_driver.fs_sync(mount.fs):ENOSYS;
	td->fail_write=false,td->fail_write_once=false;
	if(!check(r==EIO&&!sb->read_only,
		"the first sync EIO does not make the volume read-only")){
		r=EIO;
		goto out;
	}
	writes_failed=td->writes;
	if(!check(
		fat_driver.fs_sync&&fat_driver.fs_sync(mount.fs)==0&&
		!sb->read_only&&td->writes>writes_failed,
		"the second sync retries and writes the dirty data"
	)){r=EIO;goto out;}
	if((r=fat_test_image_read(td,fat_cluster_offset(sb,start),
		readback,sizeof(readback))))goto out;
	if(!check(!memcmp(readback,payload,sizeof(payload)),
		"the retried sync publishes the file payload")){r=EIO;goto out;}
	for(unsigned copy=0;copy<2U;copy++){
		if((r=fat_test_image_entry_get(td,FAT_KIND_16,copy,start,&value)))goto out;
		if(!check(value==0xffffU,"the retried sync publishes the file chain")){
			r=EIO;
			goto out;
		}
	}
	/* An append leaves metadata which has not been written back yet. */
	if((r=file_write(fo,payload,sizeof(payload),&done))||done!=sizeof(payload)){
		r=r?:EIO;
		goto out;
	}
	sb->read_only=true;
	r=file_sync(fo);
	sb->read_only=false;
	if(!check(r==EROFS,"fsync reports an error after the mount turns read-only")){
		r=EIO;
		goto out;
	}
	if(!check(file_sync(fo)==0,"fsync succeeds once the volume can be written"))r=EIO;
	else r=0;
out:
	if(fo)file_unref(fo);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int crash_ecanceled_semantics(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	uint32_t before=0,value=0;
	uint64_t mark;
	int r=ENOMEM,close_r;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	sb->buffers.synchronous=true;
	if((r=fat_test_image_entry_get(td,FAT_KIND_32,0,10,&before)))goto out;
	td->cancel_write_once=true;
	mark=crash_log_position();
	r=fat_entry_set(sb,10,0x0fffffffU);
	if(!check(
		r==ECANCELED&&sb->failed&&sb->read_only&&!sb->crashed,
		"ECANCELED without the test hook is a normal I/O failure"
	)){r=EIO;goto out;}
	if(!check(
		crash_log_has(mark,"FAT I/O error:")&&
		crash_log_has(mark,"volume is read-only and remains dirty"),
		"a normal I/O error logs the read-only transition"
	)){r=EIO;goto out;}
	for(unsigned copy=0;copy<2U;copy++){
		if((r=fat_test_image_entry_get(
			td,FAT_KIND_32,copy,10,&value
		)))goto out;
		if(!check(value==before,"a canceled FAT write rolls back both copies")){
			r=EIO;
			goto out;
		}
	}
	if((close_r=fat_test_mount_close(&mount))){r=close_r;goto out;}
	fat_test_disk_destroy(td);
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_mount_open_flags(
		td,&mount,FAT_MOUNT_TEST_CRASH
	)))goto out;
	sb=mount.fs->userdata;
	if(!check(sb->test_crash,"the test hook flag reaches the mount")){
		r=EIO;
		goto out;
	}
	sb->buffers.synchronous=true;
	if((r=fat_test_image_entry_get(td,FAT_KIND_32,0,10,&before)))goto out;
	td->cancel_write_once=true;
	mark=crash_log_position();
	r=fat_entry_set(sb,10,0x0fffffffU);
	if(!check(
		r==ECANCELED&&sb->crashed&&sb->read_only&&!sb->failed,
		"an ECANCELED with the test hook is a simulated crash"
	)){r=EIO;goto out;}
	if(!check(
		crash_log_has(mark,"FAT I/O canceled:")&&
		crash_log_has(mark,"volume is read-only and remains dirty"),
		"a simulated crash logs the read-only transition"
	)){r=EIO;goto out;}
	if((r=fat_test_image_entry_get(td,FAT_KIND_32,0,10,&value)))goto out;
	if(!check(
		value==0x0fffffffU&&before!=value,
		"a simulated crash leaves the unflushed write in place"
	)){r=EIO;goto out;}
	mark=crash_log_position();
	close_r=fat_test_mount_close(&mount);
	mount.fs=NULL;
	if(close_r){r=close_r;goto out;}
	if(!check(
		crash_log_has(mark,"unmounting FAT volume after an error"),
		"unmounting a crashed volume logs a warning"
	)){r=EIO;goto out;}
	r=0;
out:
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int crash_backup_boot_invalid(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	uint8_t boot[BLOCK_SECTOR_SIZE],backup[BLOCK_SECTOR_SIZE],after[BLOCK_SECTOR_SIZE];
	uint16_t backup_sector;
	unsigned state=fat_boot_state_offset(FAT_KIND_32);
	int r=ENOMEM,close_r;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_image_read(td,0,boot,sizeof(boot))))goto out;
	backup_sector=fat_get_le16(boot+50);
	if(!backup_sector){r=EIO;goto out;}
	if((r=fat_test_image_read(
		td,(uint64_t)backup_sector*BLOCK_SECTOR_SIZE,backup,sizeof(backup)
	)))goto out;
	memcpy(after,backup,sizeof(after));
	backup[510]=0;
	backup[511]=0;
	backup[100]=0xa5;
	if((r=fat_test_image_write(
		td,(uint64_t)backup_sector*BLOCK_SECTOR_SIZE,backup,sizeof(backup)
	)))goto out;
	memcpy(after,backup,sizeof(after));
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if(!check(
		sb->backup_boot==0,
		"an invalid backup boot signature is not trusted"
	)){r=EIO;goto out;}
	if((r=fat_test_image_read(
		td,(uint64_t)backup_sector*BLOCK_SECTOR_SIZE,backup,sizeof(backup)
	)))goto out;
	if(!check(
		!memcmp(backup,after,sizeof(backup)),
		"dirty mount leaves an invalid backup sector untouched"
	)){r=EIO;goto out;}
	if((r=fat_test_image_read(td,0,boot,sizeof(boot))))goto out;
	if(!check(
		(boot[state]&1)!=0,
		"the primary boot dirty state is still recorded"
	)){r=EIO;goto out;}
	if((close_r=fat_test_mount_close(&mount))){r=close_r;goto out;}
	if((r=fat_test_image_read(td,0,boot,sizeof(boot))))goto out;
	if(!check(
		!(boot[state]&1),
		"clean unmount clears the primary boot dirty state"
	)){r=EIO;goto out;}
	if((r=fat_test_image_read(
		td,(uint64_t)backup_sector*BLOCK_SECTOR_SIZE,backup,sizeof(backup)
	)))goto out;
	if(!check(
		!memcmp(backup,after,sizeof(backup)),
		"clean unmount leaves an invalid backup sector untouched"
	)){r=EIO;goto out;}
	r=0;
out:
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int crash_torn_chain(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	file*fo=NULL;
	uint8_t payload[1024],readback[1024],raw[32];
	size_t done=0;
	uint32_t value=0;
	int r=ENOMEM,close_r;
	if(!td)return r;
	for(size_t i=0;i<sizeof(payload);i++)
		payload[i]=(uint8_t)(i*43U+17U);
	if((r=fat_test_disk_init(td,FAT_KIND_12)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if((r=fat_test_create(mount.root,"TORN.BIN",&fo)))goto out;
	if((r=file_write(fo,payload,sizeof(payload),&done))||done!=sizeof(payload)){
		r=r?:EIO;
		goto out;
	}
	uint32_t index=fat_file_node(fo)->dir_index;
	if((r=fat_test_image_write(
		td,fat_cluster_offset(sb,340),payload,512
	)))goto out;
	if((r=fat_test_image_write(
		td,fat_cluster_offset(sb,341),payload+512,512
	)))goto out;
	if((r=fat_dir_slot_read(sb,sb->root,index,raw)))goto out;
	fat_put_le16(raw+20,0);
	fat_put_le16(raw+26,340);
	fat_put_le32(raw+28,1024);
	if((r=fat_dir_slot_write(sb,sb->root,index,raw)))goto out;
	file_unref(fo),fo=NULL;
	if((r=crash_power_cut(&mount)))goto out;
	if((r=fat_test_image_entry_set_copy(td,FAT_KIND_12,0,340,341)))goto out;
	if((r=fat_test_image_entry_set_copy(td,FAT_KIND_12,1,340,341)))goto out;
	if((r=fat_test_image_entry_set_copy(td,FAT_KIND_12,0,341,0x0ff5U)))goto out;
	if((r=fat_test_image_entry_set_copy(td,FAT_KIND_12,1,341,0x0fffU)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	for(unsigned copy=0;copy<2U;copy++){
		if((r=fat_test_image_entry_get(
			td,FAT_KIND_12,copy,341,&value
		)))goto out;
		if(!check(
			value==0x0fffU,
			"dirty recovery closes a torn FAT12 chain entry"
		)){r=EIO;goto out;}
	}
	if(!check(
		fat_mirror_validate(sb)==0,
		"repaired torn FAT12 entry matches in both copies"
	)){r=EIO;goto out;}
	if((r=file_lookup(mount.root,&fo,"TORN.BIN",FILE_READ)))goto out;
	if((r=file_read(fo,readback,sizeof(readback),&done))||
		done!=sizeof(readback)||memcmp(payload,readback,sizeof(payload))){
		r=r?:EIO;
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

static int crash_torn_dir_chain(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	fat_node dir;
	fat_dirent de,file;
	size_t found=0;
	uint32_t first=0,second=0,value=0;
	int r=ENOMEM,close_r;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_12)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if((r=fat_dir_create(sb->root,"TORNDIR",true,&de)))goto out;
	first=de.start;
	memzero(&dir,sizeof(dir));
	dir.sb=sb,dir.directory=true,dir.start=first;
	/* Two full clusters: no end marker hides the missing rest. */
	for(unsigned i=0;i<30U;i++){
		char name[16];
		snprintf(name,sizeof(name),"F%02u.TXT",i);
		if((r=fat_dir_create(&dir,name,false,&file)))goto out;
	}
	if((r=fat_entry_get(sb,first,&value)))goto out;
	if(fat_value_eoc(sb,value)){r=EIO;goto out;}
	second=value;
	if((r=crash_power_cut(&mount)))goto out;
	for(unsigned copy=0;copy<2U;copy++)
		if((r=fat_test_image_entry_set_copy(
			td,FAT_KIND_12,copy,second,0x0ff5U
		)))goto out;
	if((r=crash_mount_unrepaired(td,&mount,NULL)))goto out;
	sb=mount.fs->userdata;
	memzero(&dir,sizeof(dir));
	dir.sb=sb,dir.directory=true,dir.start=first;
	/* The rest of the directory is unknown, so its end is an error. */
	for(size_t i=0;;i++){
		r=fat_dir_nth(&dir,i,&file);
		if(r)break;
		found++;
	}
	if(!check(
		r==EIO&&found==30U&&!strcmp(file.name,"F29.TXT"),
		"a torn directory chain lists what is left and reports the loss"
	)){r=EIO;goto out;}
	r=0;
out:
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int crash_torn_split_dir_chain(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	fat_node dir;
	fat_dirent de,other;
	file*again=NULL,*missing=NULL;
	uint8_t raw[32],payload[512],readback[512];
	uint64_t off;
	uint32_t first=0,value=0,torn=0,mirror=0;
	size_t done=0;
	int r=ENOMEM,close_r;
	if(!td)return r;
	memset(payload,0x5a,sizeof(payload));
	/* 4050 data clusters: FAT[682] spans bytes 1023 and 1024. */
	if((r=fat_test_disk_init_geometry(
		td,FAT_KIND_12,4077,12,1,32,2
	)))goto out;
	if((r=fat_test_mount_open_flags(
		td,&mount,FAT_MOUNT_TEST_CRASH
	)))goto out;
	sb=mount.fs->userdata;
	if(!check(sb->max_cluster>=4011,"split fixture has 4050 data clusters")){
		r=EIO;
		goto out;
	}
	sb->free_hint=682;
	if((r=fat_dir_create(sb->root,"TARGET",true,&de)))goto out;
	first=de.start;
	if(!check(first==682,"directory occupies the split FAT entry cluster")){
		r=EIO;
		goto out;
	}
	memzero(&dir,sizeof(dir));
	dir.sb=sb,dir.directory=true,dir.start=first;
	for(unsigned i=0;i<14U;i++){
		char name[16];
		snprintf(name,sizeof(name),"F%02u.TXT",i);
		if((r=fat_dir_create(&dir,name,false,&de)))goto out;
	}
	if((r=fat_dir_create(sb->root,"OTHER.BIN",false,&other)))goto out;
	if((r=fat_dir_slot_read(sb,sb->root,other.index,raw)))goto out;
	memcpy(raw,"OTHER   BIN",11);
	raw[11]=FAT_ATTR_ARCHIVE;
	fat_put_le16(raw+20,0);
	fat_put_le16(raw+26,4011);
	fat_put_le32(raw+28,512);
	if((r=fat_dir_slot_write(sb,sb->root,other.index,raw)))goto out;
	if((r=fat_entry_set(sb,4011,0x0fff)))goto out;
	if((r=fat_raw_write(
		sb,fat_cluster_offset(sb,4011),payload,512
	)))goto out;
	if((r=fat_flush_media(sb)))goto out;
	off=(uint64_t)sb->first_fat_sector*sb->bytes_per_sector+1023;
	td->writes=0;
	td->crash_write_sector=(sector_t)(off/BLOCK_SECTOR_SIZE);
	td->crash_write_count=1;
	/* The new cluster is written before the link, which only the sync writes. */
	r=fat_dir_create(&dir,"GROW.BIN",false,&de)?EIO:fat_flush_media(sb);
	td->crash_write_sector=(sector_t)-1;
	td->crash_write_count=0;
	if(!check(
		r==ECANCELED,
		"split-link crash cuts between the two FAT sector writes"
	)){r=EIO;goto out;}
	if((r=fat_test_image_entry_get(
		td,FAT_KIND_12,0,682,&torn
	)))goto out;
	if((r=fat_test_image_entry_get(
		td,FAT_KIND_12,1,682,&mirror
	)))goto out;
	if(!check(
		torn==0x0fabU&&mirror==0x0fffU,
		"the first sector write leaves the active link pointing at 4011"
	)){r=EIO;goto out;}
	if((close_r=fat_test_mount_close(&mount))){r=close_r;goto out;}
	td->crashed=false;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	for(unsigned copy=0;copy<2U;copy++){
		if((r=fat_test_image_entry_get(
			td,FAT_KIND_12,copy,682,&value
		)))goto out;
		if(!check(
			value==0x0fffU,
			"recovery rolls back the torn directory split link"
		)){r=EIO;goto out;}
		if((r=fat_test_image_entry_get(
			td,FAT_KIND_12,copy,4011,&value
		)))goto out;
		if(!check(
			value==0x0fffU,
			"recovery keeps the other file's 4011 owner"
		)){r=EIO;goto out;}
		if((r=fat_test_image_entry_get(
			td,FAT_KIND_12,copy,683,&value
		)))goto out;
		if(!check(
			value==0,
			"recovery reclaims the unpublished directory extension"
		)){r=EIO;goto out;}
	}
	if(!check(
		fat_mirror_validate(sb)==0,
		"split-link recovery leaves both FAT copies equal"
	)){r=EIO;goto out;}
	if((r=file_lookup(mount.root,&again,"TARGET",FILE_READ)))goto out;
	if(!check(
		fat_file_node(again)->start==682&&
		fat_dir_find(fat_file_node(again),"F13.TXT",&de)==0,
		"recovery keeps the original directory owner and entries"
	)){r=EIO;goto out;}
	if(!check(
		file_lookup(again,&missing,"GROW.BIN",FILE_READ)==ENOENT,
		"the interrupted directory extension does not publish GROW.BIN"
	)){r=EIO;goto out;}
	file_unref(again),again=NULL;
	if((r=file_lookup(mount.root,&again,"OTHER.BIN",FILE_READ)))goto out;
	if((r=file_read(again,readback,sizeof(readback),&done))||
		done!=sizeof(readback)||memcmp(payload,readback,sizeof(payload))){
		r=r?:EIO;
		goto out;
	}
	r=0;
out:
	if(missing)file_unref(missing);
	if(again)file_unref(again);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int crash_fat12_single_fat(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	file*fo=NULL;
	char data[32];
	int r=ENOMEM,close_r;
	if(!td)return r;
	if((r=fat_test_disk_init_geometry(
		td,FAT_KIND_12,1024,3,1,32,1
	)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if(!check(!sb->read_only,"single-FAT FAT12 media mounts writable")){
		r=EIO;
		goto out;
	}
	if((r=crash_write_text(mount.root,"SINGLE.TXT","one table",&fo)))goto out;
	file_unref(fo),fo=NULL;
	if((r=crash_power_cut(&mount)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if(!check(
		sb->was_dirty&&!sb->read_only&&
		crash_read_text(mount.root,"SINGLE.TXT",data,sizeof(data))==0&&
		!strcmp(data,"one table"),
		"single-FAT FAT12 media recovers and stays writable"
	)){r=EIO;goto out;}
	r=0;
out:
	if(fo)file_unref(fo);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static task*crash_start_task(const char*name,runnable_t*entry,void*arg){
	task*t=task_create_kernel_ex(name,entry,arg,TASK_PRIORITY_DEFAULT,false);
	if(!t)return NULL;
	if(!(t->signals=signal_state_new())||task_start(t)){
		task_free(t);
		return NULL;
	}
	return t;
}

static bool crash_task_blocked(task*t,bool uninterruptible,bool any){
	uint64_t deadline=timer_read_milliseconds()+500;
	while(timer_read_milliseconds()<deadline){
		task_info_snapshot info;
		if(!task_info_get(task_get_pid(t),&info)){
			if(any&&(
				info.state==TASK_SLEEP||info.state==TASK_UNINTERRUPT
			))return true;
			if(!any&&info.state==(uninterruptible?
				TASK_UNINTERRUPT:TASK_SLEEP))return true;
			if(info.state==TASK_ZOMBIE||info.state==TASK_DEAD)return false;
		}
		task_msleep(1);
	}
	return false;
}

typedef struct crash_signal_writer{
	file*fo;
	const char*data;
	size_t len;
	volatile bool started;
	int result;
}crash_signal_writer;

static int crash_signal_writer_main(void*arg){
	crash_signal_writer*w=arg;
	size_t done=0;
	w->started=true;
	w->result=file_write(w->fo,w->data,w->len,&done);
	return 0;
}

typedef struct crash_signal_closer{
	file*fo;
	volatile bool started,done;
}crash_signal_closer;

static int crash_signal_closer_main(void*arg){
	crash_signal_closer*c=arg;
	c->started=true;
	file_unref(c->fo);
	c->done=true;
	return 0;
}

static int crash_mutex_signals(void){
	static const char grow_data[]="grow";
	static const char queued_data[]="queued writeback";
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	file*fo=NULL,*wb=NULL,*close_fo=NULL;
	task*writer_task=NULL,*close_task=NULL;
	crash_signal_writer writer={0};
	crash_signal_closer closer={0};
	task_info_snapshot info;
	uint64_t deadline;
	int r=ENOMEM,close_r,code=0;
	bool held=false,writer_blocked=false,close_blocked=false;
	size_t done=0;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if((r=fat_test_create(mount.root,"GROW.BIN",&fo)))goto out;
	if((r=crash_write_text(
		mount.root,"QUEUED.BIN",queued_data,&wb
	)))goto out;
	if((r=fat_test_create(mount.root,"CLOSE.BIN",&close_fo)))goto out;
	writer.fo=fo,writer.data=grow_data,writer.len=sizeof(grow_data)-1;
	mutex_lock_uninterruptible(&sb->lock);
	held=true;
	writer_task=crash_start_task(
		"fat-signal-writer",crash_signal_writer_main,&writer
	);
	if(!check(writer_task,"start the signalled FAT writer")){
		r=EIO;
		goto out;
	}
	deadline=timer_read_milliseconds()+500;
	while(
		!writer.started&&timer_read_milliseconds()<deadline
	)task_msleep(1);
	writer_blocked=crash_task_blocked(writer_task,false,true);
	if(!check(
		writer.started&&writer_blocked,
		"the FAT writer waits on the contended mutex"
	)){r=EIO;goto out;}
	if(!check(
		!signal_send(writer_task,SIGUSR1,SI_KERNEL,0),
		"signal the contended FAT writer"
	)){r=EIO;goto out;}
	selftest_task_join(writer_task,&code);
	writer_task=NULL;
	if(!check(
		writer.result==EINTR,
		"a signalled FAT writer returns EINTR without acquiring"
	)){r=EIO;goto out;}
	if(mutex_trylock(&sb->lock)==0){
		held=false;
		mutex_unlock(&sb->lock);
		if(!check(false,"the signalled writer did not unlock the held mutex")){
			r=EIO;
			goto out;
		}
	}
	closer.fo=close_fo;
	close_fo=NULL;
	close_task=crash_start_task(
		"fat-signal-close",crash_signal_closer_main,&closer
	);
	if(!check(close_task,"start the signalled FAT closer")){
		r=EIO;
		goto out;
	}
	deadline=timer_read_milliseconds()+500;
	while(
		!closer.started&&timer_read_milliseconds()<deadline
	)task_msleep(1);
	close_blocked=crash_task_blocked(close_task,false,true);
	if(!check(
		closer.started&&close_blocked,
		"the FAT release waits on the contended mutex"
	)){r=EIO;goto out;}
	if(!check(
		!signal_send(close_task,SIGUSR1,SI_KERNEL,0),
		"signal the contended FAT closer"
	)){r=EIO;goto out;}
	deadline=timer_read_milliseconds()+50;
	while(!closer.done&&timer_read_milliseconds()<deadline)task_msleep(1);
	if(!check(
		!closer.done&&!task_info_get(task_get_pid(close_task),&info)&&
		(info.state==TASK_SLEEP||info.state==TASK_UNINTERRUPT),
		"the FAT release ignores the signal and keeps waiting"
	)){r=EIO;goto out;}
	mutex_unlock(&sb->lock);
	held=false;
	selftest_task_join(close_task,&code);
	close_task=NULL;
	if(!check(closer.done,"the signalled FAT release completes after unlock")){
		r=EIO;
		goto out;
	}
	if(!check(
		file_set_pos(fo,0)==0&&
		file_write(fo,grow_data,sizeof(grow_data)-1,&done)==0&&
		done==sizeof(grow_data)-1,
		"the FAT writer retries after the mutex is released"
	)){r=EIO;goto out;}
	if(!check(
		writeback_global_sync_scope(mount.fs)==0,
		"the delayed writeback drains after the signal test"
	)){r=EIO;goto out;}
	r=0;
out:
	if(held)mutex_unlock(&sb->lock);
	if(writer_task)selftest_task_join(writer_task,&code);
	if(close_task)selftest_task_join(close_task,&code);
	if(close_fo)file_unref(close_fo);
	if(wb)file_unref(wb);
	if(fo)file_unref(fo);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

typedef struct crash_mapped_reader{
	mm_struct*mm;
	uintn_t address;
	char data[16];
	volatile bool started;
	int result;
}crash_mapped_reader;

static int crash_mapped_reader_main(void*arg){
	crash_mapped_reader*reader=arg;
	reader->started=true;
	reader->result=mm_copy_from_user(
		reader->mm,reader->data,reader->address,sizeof(reader->data)
	);
	return 0;
}

/* A signal while the volume is busy must not make a page of a mapped file unreadable. */
static int crash_mapped_read_signal(uint64_t flags){
	static const char content[]="mapped FAT file";
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	crash_mapped_reader reader={.address=0x3b200000U};
	fat_super*sb=NULL;
	file*fo=NULL;
	task*t=NULL;
	uint64_t deadline;
	int r=ENOMEM,close_r,code=0;
	bool held=false;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	if((r=crash_write_text(mount.root,"MAPPED.TXT",content,&fo)))goto out;
	file_unref(fo),fo=NULL;
	/* Mounted afresh, the page is not in memory. */
	if((close_r=fat_test_mount_close(&mount))){r=close_r;goto out;}
	if((r=fat_test_mount_open_flags(td,&mount,flags)))goto out;
	sb=mount.fs->userdata;
	if((r=file_lookup(mount.root,&fo,"MAPPED.TXT",FILE_READ)))goto out;
	if(!(reader.mm=mm_new())){r=ENOMEM;goto out;}
	if((r=mm_map_area(
		reader.mm,reader.address,PAGE_SIZE,VM_READ,VM_PRIVATE,fo,0
	)))goto out;
	r=EIO;
	mutex_lock_uninterruptible(&sb->lock);
	held=true;
	t=crash_start_task("fat-mapped-read",crash_mapped_reader_main,&reader);
	if(!check(t,"start the reader of a mapped FAT file"))goto out;
	deadline=timer_read_milliseconds()+500;
	while(!reader.started&&timer_read_milliseconds()<deadline)task_msleep(1);
	if(!check(reader.started&&crash_task_blocked(t,false,true),
		"the mapped read waits for the busy volume"))goto out;
	if(!check(!signal_send(t,SIGUSR1,SI_KERNEL,0),
		"signal the waiting mapped read"))goto out;
	task_msleep(50);
	(void)check(crash_task_blocked(t,false,true),
		"the mapped read goes on waiting after the signal");
	mutex_unlock(&sb->lock);
	held=false;
	selftest_task_join(t,&code);
	t=NULL;
	if(!check(!reader.result&&!memcmp(reader.data,content,sizeof(reader.data)),
		"the signalled mapped read gets the content of the file"))goto out;
	r=0;
out:
	if(held)mutex_unlock(&sb->lock);
	if(t)selftest_task_join(t,&code);
	if(reader.mm)mm_unref(reader.mm);
	if(fo)file_unref(fo);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int crash_release_chain_error(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	file*gone=NULL,*other=NULL,*again=NULL;
	uint8_t payload[1024],other_data[512],readback[512];
	size_t done=0;
	uint32_t start=0,next=0,value=0,actual=0;
	uint64_t off;
	bool dirty=false;
	int r=ENOMEM,close_r;
	if(!td)return r;
	for(size_t i=0;i<sizeof(payload);i++)payload[i]=(uint8_t)(i*23U+7U);
	for(size_t i=0;i<sizeof(other_data);i++)
		other_data[i]=(uint8_t)(i*41U+3U);
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if((r=fat_test_create(mount.root,"OTHER.BIN",&other)))goto out;
	if((r=file_write(
		other,other_data,sizeof(other_data),&done
	))||done!=sizeof(other_data)){r=r?:EIO;goto out;}
	if((r=file_sync(other)))goto out;
	if((r=fat_test_create(mount.root,"GONE.BIN",&gone)))goto out;
	if((r=file_write(gone,payload,sizeof(payload),&done))||
		done!=sizeof(payload)){r=r?:EIO;goto out;}
	start=fat_file_node(gone)->start;
	if(!check(start>=2,"final release fixture owns a chain")){
		r=EIO;
		goto out;
	}
	if((r=file_remove(gone)))goto out;
	/* The release has to read the table again. */
	if((r=fat_flush_media(sb)))goto out;
	if((r=buffer_invalidate_buffers(&sb->buffers)))goto out;
	off=((uint64_t)sb->first_fat_sector+
		(uint64_t)sb->active_fat*sb->sectors_per_fat)*
		sb->bytes_per_sector+(uint64_t)start*4;
	td->fail_read=true;
	td->fail_read_sector=(sector_t)(off/BLOCK_SECTOR_SIZE);
	file_unref(gone),gone=NULL;
	td->fail_read=false;
	if(!check(
		sb->failed&&sb->read_only&&sb->last_error==EIO,
		"a failed final chain release poisons the mount"
	)){r=EIO;goto out;}
	if(!check(
		file_sync(other)==EIO,
		"fsync reports the sticky final-release error"
	)){r=EIO;goto out;}
	if((r=fat_test_image_entry_get(
		td,FAT_KIND_32,0,start,&value
	)))goto out;
	next=value;
	if(!check(
		value&&fat_cluster_valid(sb,value),
		"failed final release leaves the allocated suffix orphaned"
	)){r=EIO;goto out;}
	if((r=crash_boot_read(td,FAT_KIND_32,NULL,&dirty)))goto out;
	if(!check(dirty,"failed final release leaves the volume dirty")){
		r=EIO;
		goto out;
	}
	file_unref(other),other=NULL;
	if((close_r=fat_test_mount_close(&mount))){r=close_r;goto out;}
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if(!check(
		sb->was_dirty&&fat_entry_get(sb,start,&value)==0&&
		fat_entry_get(sb,next,&value)==0,
		"dirty recovery reclaims the orphaned final-release suffix"
	)){r=EIO;goto out;}
	if((r=fat_recount_free(sb,&actual))||sb->free_clusters!=actual){
		r=r?:EIO;
		goto out;
	}
	if(!check(
		file_lookup(mount.root,&again,"GONE.BIN",FILE_READ)==ENOENT,
		"the unlinked file stays removed after recovery"
	)){r=EIO;goto out;}
	if(again)file_unref(again),again=NULL;
	if((r=file_lookup(mount.root,&again,"OTHER.BIN",FILE_READ)))goto out;
	if((r=file_read(again,readback,sizeof(readback),&done))||
		done!=sizeof(readback)||memcmp(other_data,readback,sizeof(readback))){
		r=r?:EIO;
		goto out;
	}
	r=0;
out:
	if(again)file_unref(again);
	if(gone)file_unref(gone);
	if(other)file_unref(other);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

typedef struct crash_vfs_unmount_fixture{
	fat_test_disk*td;
	file*mountpoint;
	filesystem*fs;
	fat_super*sb;
	fat_node*pending_node;
	file*real;
	file*fake;
	bool mounted;
}crash_vfs_unmount_fixture;

static int crash_vfs_unmount_retry(void){
	static const char payload[]="pending-fat-writeback";
	crash_vfs_unmount_fixture fix={0};
	filesystem*found=NULL;
	uint8_t boot[BLOCK_SECTOR_SIZE];
	unsigned baseline=writeback_global_dirty_pages();
	uint64_t mark;
	size_t done=0;
	int r=ENOMEM,umount_r=0,second_r=0;
	bool dirty=false;
	if(!(fix.td=zalloc(sizeof(*fix.td))))return r;
	if((r=fat_test_disk_init(fix.td,FAT_KIND_16)))goto out;
	if((r=file_open(NULL,&fix.mountpoint,"/usr/lib",FILE_READ))){
		fix.mountpoint=NULL;
		goto out;
	}
	if((r=filesystem_mount_ex(
		fix.mountpoint,"fat","fat-vfs-unmount",&fix.td->disk,0,"rw",&fix.fs
	)))goto out;
	fix.mounted=true;
	fix.sb=fix.fs->userdata;
	if(!check(
		fix.sb&&!fix.sb->read_only,
		"VFS unmount fixture mounts FAT writable"
	)){r=EIO;goto out;}
	if((r=fat_test_create(
		fix.mountpoint,"PENDING.BIN",&fix.real
	)))goto out;
	fix.pending_node=fat_node_ref(fat_file_node(fix.real));
	file_unref(fix.real),fix.real=NULL;
	if(!(fix.fake=file_new())){r=ENOMEM;goto out;}
	fix.fake->fs=fix.fs;
	fix.fake->fs_borrowed=true;
	fix.fake->userdata=fat_node_ref(fix.pending_node);
	fix.fake->type=FILE_NORMAL;
	fix.fake->mode=0600;
	fix.fake->flags=FILE_RW;
	strlcpy(fix.fake->name,"PENDING.BIN",sizeof(fix.fake->name));
	if((r=fat_driver.fs_write(
		fix.fake,payload,sizeof(payload),&done,NULL
	))||done!=sizeof(payload)){r=r?:EIO;goto out;}
	if((r=file_mark_writeback(fix.fake,done)))goto out;
	fix.fake->pos=0;
	fix.td->fail_write_from=fix.sb->first_data_sector;
	r=fat_driver.fs_write(fix.fake,payload,sizeof(payload),&done,NULL);
	fix.td->fail_write_from=(sector_t)-1;
	if(!check(
		r==EIO&&fix.sb->failed&&fix.sb->read_only,
		"the VFS unmount fixture records a sticky write error"
	)){r=EIO;goto out;}
	file_unref(fix.fake),fix.fake=NULL;
	umount_r=filesystem_umount(fix.mountpoint);
	if(!check(
		umount_r==EIO&&
		filesystem_lookup_mount_checked("/usr/lib",&found)==0&&
		found==fix.fs&&writeback_global_dirty_pages()==baseline,
		"VFS unmount reports the sticky writeback error and stays mounted"
	)){r=EIO;goto out;}
	if(found)filesystem_unref(found),found=NULL;
	if(fix.pending_node){
		mutex_lock_uninterruptible(&fix.sb->lock);
		(void)fat_node_unref_locked(fix.pending_node);
		mutex_unlock(&fix.sb->lock);
		fix.pending_node=NULL;
	}
	mark=crash_log_position();
	second_r=filesystem_umount(fix.mountpoint);
	if(!check(
		second_r==0,
		"VFS unmount retries after terminal writeback release"
	)){r=EIO;goto out;}
	fix.mounted=false;
	file_unref(fix.mountpoint),fix.mountpoint=NULL;
	if(!check(
		crash_log_has(mark,"unmounting FAT volume after an error"),
		"the retried VFS unmount reports the failed FAT volume"
	)){r=EIO;goto out;}
	if((r=fat_test_image_read(fix.td,0,boot,sizeof(boot))))goto out;
	dirty=!!(boot[fat_boot_state_offset(FAT_KIND_16)]&1);
	if(!check(
		dirty,
		"the failed VFS unmount leaves the FAT volume dirty"
	)){r=EIO;goto out;}
	r=0;
out:
	if(found)filesystem_unref(found);
	if(fix.fake){
		file_unref(fix.fake);
		fix.fake=NULL;
	}
	if(fix.real)file_unref(fix.real);
	if(fix.pending_node&&fix.sb){
		mutex_lock_uninterruptible(&fix.sb->lock);
		(void)fat_node_unref_locked(fix.pending_node);
		mutex_unlock(&fix.sb->lock);
	}
	if(fix.mounted){
		(void)writeback_global_sync_scope(fix.fs);
		(void)filesystem_umount(fix.mountpoint);
	}
	if(fix.mountpoint)file_unref(fix.mountpoint);
	if(fix.td){
		fat_test_disk_destroy(fix.td);
		free(fix.td);
	}
	return r;
}

/* One I/O error while closing the volume: the next unmount finishes, and cleanly. */
static int crash_unmount_flush_retry(bool marker){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	file*fo=NULL;
	char data[32];
	bool finished=true,dirty=true;
	int r=ENOMEM,close_r;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_16)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if((r=crash_write_text(mount.root,"LAST.TXT","last write",&fo)))goto out;
	/* The marker is the last write of an unmount, after all other metadata. */
	if(marker&&(r=file_sync(fo)))goto out;
	file_unref(fo),fo=NULL;
	td->fail_write_sector=marker?0:sb->first_fat_sector;
	td->fail_write=td->fail_write_once=true;
	r=fat_super_shutdown(mount.fs,&finished);
	if(!check(
		r==EIO&&!finished&&!td->fail_write,
		"an I/O error stops the unmount and keeps the volume"
	)){r=EIO;goto out;}
	td->fail_write_once=false;
	if(!check(
		fat_super_shutdown(mount.fs,&finished)==0&&finished,
		"the next unmount succeeds after a transient error"
	)){r=EIO;goto out;}
	if((r=fat_test_mount_close(&mount)))goto out;
	if((r=crash_boot_read(td,FAT_KIND_16,NULL,&dirty)))goto out;
	if(!check(
		!dirty&&crash_fat1_clean(td,FAT_KIND_16,0)&&
		crash_fat1_clean(td,FAT_KIND_16,1),
		"the retried unmount leaves the volume clean"
	)){r=EIO;goto out;}
	if((r=fat_test_mount_open(td,&mount)))goto out;
	if(!check(
		!((fat_super*)mount.fs->userdata)->was_dirty&&
		crash_read_text(mount.root,"LAST.TXT",data,sizeof(data))==0&&
		!strcmp(data,"last write"),
		"the retried unmount keeps the last write"
	)){r=EIO;goto out;}
	r=0;
out:
	if(fo)file_unref(fo);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int crash_depth_find(
	fat_super*sb,unsigned levels,fat_dirent*out
){
	fat_node parent;
	fat_dirent de;
	char name[16];
	int r;
	memzero(&parent,sizeof(parent));
	parent.sb=sb,parent.directory=true,parent.root=true;
	parent.start=sb->root_cluster;
	memzero(&de,sizeof(de));
	for(unsigned i=0;i<levels;i++){
		snprintf(name,sizeof(name),"D%03u",i);
		if((r=fat_dir_find(&parent,name,&de)))return r;
		parent.root=false,parent.start=de.start;
	}
	if(out)*out=de;
	return 0;
}

static int crash_depth_add(fat_super*sb,unsigned levels){
	fat_node parent;
	fat_dirent de;
	char name[16];
	int r;
	memzero(&parent,sizeof(parent));
	parent.sb=sb,parent.directory=true;
	if(levels){
		if((r=crash_depth_find(sb,levels,&de)))return r;
		parent.start=de.start;
	}else{
		parent.root=true;
		parent.start=sb->root_cluster;
	}
	snprintf(name,sizeof(name),"D%03u",levels);
	return fat_dir_create(&parent,name,true,&de);
}

static int crash_recovery_depth(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	int r=ENOMEM,close_r;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	for(unsigned i=0;i<127U;i++)
		if((r=crash_depth_add(sb,i)))goto out;
	if((r=crash_power_cut(&mount)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if(!check(
		sb->was_dirty&&!sb->read_only,
		"dirty recovery accepts 127 nested directories"
	)){r=EIO;goto out;}
	if((r=crash_depth_add(sb,127U)))goto out;
	if((r=crash_power_cut(&mount)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if(!check(
		sb->was_dirty&&!sb->read_only,
		"dirty recovery accepts 128 nested directories"
	)){r=EIO;goto out;}
	if((r=crash_depth_add(sb,128U)))goto out;
	if((r=crash_power_cut(&mount)))goto out;
	if((r=crash_mount_unrepaired(td,&mount,"directory depth exceeds 128")))goto out;
	if(!check(
		crash_depth_find(mount.fs->userdata,129U,NULL)==0,
		"a directory too deep to recover is still reachable"
	))r=EIO;
out:
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int crash_dir_cycle(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	fat_dirent de;
	file*fo=NULL;
	uint32_t first=0,second=0;
	char name[FILE_NAME_MAX];
	file_dirent_info info;
	unsigned reads;
	int r=ENOMEM,close_r;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if((r=fat_dir_create(sb->root,"CYCLE",true,&de)))goto out;
	first=de.start;
	if((r=first_free_cluster(sb,&second))||second==first){
		r=r?:EIO;
		goto out;
	}
	if((r=fat_entry_set(sb,first,second)))goto out;
	if((r=fat_entry_set(sb,second,first)))goto out;
	if((r=file_lookup(mount.root,&fo,"CYCLE",FILE_READ)))goto out;
	reads=td->reads;
	r=file_readdir_info(fo,0,name,sizeof(name),&info);
	if(!check(
		r==ELOOP&&td->reads-reads<64U,
		"directory chain cycles are detected before a full scan"
	)){r=EIO;goto out;}
	r=0;
out:
	if(fo)file_unref(fo);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int crash_dir_chain(fat_super*sb,uint32_t first,uint32_t clusters){
	uint32_t eoc=sb->kind==FAT_KIND_32?0x0fffffffU:
		sb->kind==FAT_KIND_16?0xffffU:0x0fffU;
	if(!clusters||first+clusters-1U>sb->max_cluster)RET(ENOSPC);
	for(uint32_t i=0;i<clusters;i++){
		uint32_t next=i+1U<clusters?first+i+1U:eoc;
		int r=fat_entry_set(sb,first+i,next);
		if(r)return r;
	}
	return 0;
}

static int crash_dir_limit(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	fat_dirent de;
	file*fo=NULL;
	fat_node*dir;
	uint8_t raw[32];
	uint32_t first=0,per,count;
	int r=ENOMEM,close_r;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if((r=fat_dir_create(sb->root,"LONGDIR",true,&de)))goto out;
	first=de.start;
	per=(uint32_t)sb->bytes_per_sector*sb->sectors_per_cluster/FAT_DIRENT_SIZE;
	if(!per){r=EINVAL;goto out;}
	count=FAT_DIRECTORY_ENTRIES_MAX/per+1U;
	if((r=crash_dir_chain(sb,first,count)))goto out;
	if((r=file_lookup(mount.root,&fo,"LONGDIR",FILE_READ)))goto out;
	dir=fat_file_node(fo);
	if(!check(
		fat_dir_nth(dir,0,&de)==ENOENT&&
		fat_dir_slot_read(sb,dir,FAT_DIRECTORY_ENTRIES_MAX-1U,raw)==0&&
		fat_dir_slot_read(sb,dir,FAT_DIRECTORY_ENTRIES_MAX,raw)==ENOENT,
		"a directory chain is read up to 65536 entries"
	)){r=EIO;goto out;}
	r=0;
out:
	if(fo)file_unref(fo);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int crash_alias_linux(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	int r=ENOMEM,close_r;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	if((r=fat_test_aliases(mount.root)))goto out;
	r=0;
out:
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static void crash_plain_dirent(uint8_t raw[32],uint32_t id){
	char name[9];
	memzero(raw,32);
	memset(raw,' ',11);
	snprintf(name,sizeof(name),"N%07X",id);
	memcpy(raw,name,8);
	raw[11]=FAT_ATTR_ARCHIVE;
}

static int crash_fill_dir_slots(
	fat_super*sb,uint32_t first,uint32_t clusters
){
	uint8_t buffer[BLOCK_SECTOR_SIZE];
	uint32_t id=0;
	int r;
	if(test_cluster_bytes(sb)!=BLOCK_SECTOR_SIZE)RET(EINVAL);
	for(uint32_t cluster=0;cluster<clusters;cluster++){
		memzero(buffer,sizeof(buffer));
		if(!cluster){
			for(uint32_t slot=0;slot<14U;slot++)
				crash_plain_dirent(buffer+slot*32U,id++);
			r=fat_raw_write(
				sb,fat_cluster_offset(sb,first)+64U,
				buffer,14U*32U
			);
		}else{
			for(uint32_t slot=0;slot<16U;slot++)
				crash_plain_dirent(buffer+slot*32U,id++);
			r=fat_raw_write(
				sb,fat_cluster_offset(sb,first+cluster),
				buffer,BLOCK_SECTOR_SIZE
			);
		}
		if(r)return r;
	}
	return 0;
}

static int crash_dir_boundary(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	fat_dirent de;
	file*fo=NULL;
	uint32_t first=0,value=0,eoc=0x0fffffffU;
	int r=ENOMEM,close_r;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if((r=fat_dir_create(sb->root,"BIGDIR",true,&de)))goto out;
	first=de.start;
	if((r=fat_test_create(mount.root,"A.BIN",&fo)))goto out;
	file_unref(fo),fo=NULL;
	if((r=fat_test_create(mount.root,"B.BIN",&fo)))goto out;
	file_unref(fo),fo=NULL;
	if((r=crash_dir_chain(sb,first,4096U)))goto out;
	if((r=crash_fill_dir_slots(sb,first,4096U)))goto out;
	if((r=crash_power_cut(&mount)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if(!check(
		sb->was_dirty&&!sb->read_only,
		"dirty recovery accepts a full 4096-cluster directory"
	)){r=EIO;goto out;}
	if(!check(
		fat_dir_find(sb->root,"A.BIN",&de)==0&&
		fat_dir_find(sb->root,"BIGDIR",&de)==0,
		"recovery keeps root entries beside the 4096-cluster directory"
	)){r=EIO;goto out;}
	if(first+4096U>sb->max_cluster){r=ENOSPC;goto out;}
	if((r=fat_entry_get(sb,first+4096U,&value)))goto out;
	if(value){r=EIO;goto out;}
	if((r=fat_entry_set(sb,first+4095U,first+4096U)))goto out;
	if((r=fat_entry_set(sb,first+4096U,eoc)))goto out;
	if((r=crash_power_cut(&mount)))goto out;
	if((r=crash_mount_unrepaired(td,&mount,NULL)))goto out;
	r=0;
out:
	if(fo)file_unref(fo);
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

static int crash_recovery_node_limit(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	uint8_t buffer[BLOCK_SECTOR_SIZE],raw[32];
	uint64_t root_off;
	uint32_t first=2,clusters,id=0;
	int r=ENOMEM,close_r;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_12)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if(test_cluster_bytes(sb)!=BLOCK_SECTOR_SIZE){r=EINVAL;goto out;}
	clusters=sb->max_cluster-first;
	if(clusters<5U){r=EIO;goto out;}
	if((r=crash_dir_chain(sb,first,clusters)))goto out;
	for(uint32_t cluster=0;cluster<clusters;cluster++){
		memzero(buffer,sizeof(buffer));
		for(uint32_t slot=0;slot<16U;slot++)
			crash_plain_dirent(buffer+slot*32U,id++);
		if((r=fat_raw_write(
			sb,fat_cluster_offset(sb,first+cluster),
			buffer,BLOCK_SECTOR_SIZE
		)))goto out;
	}
	root_off=(uint64_t)sb->first_root_sector*sb->bytes_per_sector;
	for(unsigned i=0;i<5U;i++){
		memzero(raw,sizeof(raw));
		memset(raw,' ',11);
		raw[0]='D',raw[1]=(uint8_t)('0'+i);
		raw[11]=FAT_ATTR_DIRECTORY;
		fat_put_le16(raw+20,0);
		fat_put_le16(raw+26,(uint16_t)(first+i));
		if((r=fat_raw_write(sb,root_off+i*32U,raw,32U)))goto out;
	}
	if((r=crash_power_cut(&mount)))goto out;
	if((r=crash_mount_unrepaired(td,&mount,"node count exceeds 65536")))goto out;
	r=0;
out:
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

static int crash_recovery_conflicts(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	file*fo=NULL,*again=NULL;
	fat_dirent de;
	uint8_t payload[BLOCK_SECTOR_SIZE],readback[BLOCK_SECTOR_SIZE],raw[32],copy[32];
	size_t done=0,owners=0;
	uint32_t start=0,index=0;
	int r=ENOMEM,close_r;
	if(!td)return r;
	for(size_t i=0;i<sizeof(payload);i++)payload[i]=(uint8_t)(i*29U+3U);
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if((r=fat_test_create(mount.root,"CONFLICT.BIN",&fo)))goto out;
	if((r=file_write(fo,payload,sizeof(payload),&done))||done!=sizeof(payload)){
		r=r?:EIO;
		goto out;
	}
	start=fat_file_node(fo)->start;
	file_unref(fo),fo=NULL;
	if((r=fat_test_create(mount.root,"MIDDLE.BIN",&fo)))goto out;
	if((r=file_write(fo,payload,sizeof(payload),&done))||done!=sizeof(payload)){
		r=r?:EIO;
		goto out;
	}
	file_unref(fo),fo=NULL;
	if((r=fat_dir_find(sb->root,"CONFLICT.BIN",&de)))goto out;
	if((r=fat_dir_slot_read(sb,sb->root,de.index,copy)))goto out;
	copy[11]|=0x40;
	for(index=0;;index++){
		if((r=fat_dir_slot_read(sb,sb->root,index,raw)))goto out;
		if(!raw[0])break;
	}
	if((r=fat_dir_slot_write(sb,sb->root,index,copy)))goto out;
	if((r=crash_power_cut(&mount)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	for(size_t i=0;;i++){
		int nr=fat_dir_nth(sb->root,i,&de);
		if(nr==ENOENT)break;
		if(nr){r=nr;goto out;}
		if(de.start==start)owners++;
	}
	if(!check(owners==1,"recovery removes interleaved duplicate owners")){
		r=EIO;
		goto out;
	}
	if((r=file_lookup(mount.root,&again,"CONFLICT.BIN",FILE_READ)))goto out;
	if((r=file_read(again,readback,sizeof(readback),&done))||
		done!=sizeof(readback)||memcmp(readback,payload,sizeof(payload))){
		r=r?:EIO;
		goto out;
	}
	r=0;
out:
	if(again)file_unref(again);
	if(fo)file_unref(fo);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

/* A chain which ends early or runs into itself, beside a rename to finish. */
static int crash_recovery_validation(bool loop){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	file*fo=NULL;
	fat_dirent keep,broken;
	uint8_t payload[BLOCK_SECTOR_SIZE],readback[BLOCK_SECTOR_SIZE],raw[32];
	fat_test_sector*before=NULL;
	uint32_t empty=0;
	size_t done=0,before_count=0;
	int r=ENOMEM,close_r;
	if(!td)return r;
	memset(payload,0x5a,sizeof(payload));
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if((r=fat_test_create(mount.root,"KEEP.BIN",&fo)))goto out;
	if((r=file_write(fo,payload,sizeof(payload),&done))||done!=sizeof(payload)){
		r=r?:EIO;
		goto out;
	}
	file_unref(fo),fo=NULL;
	if((r=fat_test_create(mount.root,"BROKEN.BIN",&fo)))goto out;
	for(unsigned i=0;i<2U;i++)
		if((r=file_write(fo,payload,sizeof(payload),&done))||done!=sizeof(payload)){
			r=r?:EIO;
			goto out;
		}
	file_unref(fo),fo=NULL;
	if((r=fat_dir_find(sb->root,"KEEP.BIN",&keep)))goto out;
	if((r=fat_dir_find(sb->root,"BROKEN.BIN",&broken)))goto out;
	if((r=fat_dir_slot_read(sb,sb->root,keep.index,raw)))goto out;
	r=0;
	for(;r==0;empty++){
		r=fat_dir_slot_read(sb,sb->root,empty,raw);
		if(r==ENOENT){r=0;break;}
		if(r)goto out;
		if(!raw[0])break;
	}
	if((r=fat_dir_slot_read(sb,sb->root,keep.index,raw)))goto out;
	r=0;
	raw[11]|=FAT_ATTR_TRANSACTION;
	if((r=fat_dir_slot_write(sb,sb->root,empty,raw)))goto out;
	if((r=crash_power_cut(&mount)))goto out;
	if((r=fat_test_image_entry(
		td,FAT_KIND_32,broken.start,loop?broken.start:0x0fffffffU
	)))goto out;
	if((r=crash_image_copy(td,&before,&before_count)))goto out;
	if((r=crash_mount_unrepaired(td,&mount,NULL)))goto out;
	if((r=file_lookup(mount.root,&fo,"KEEP.BIN",FILE_READ)))goto out;
	if(!check(
		file_read(fo,readback,sizeof(readback),&done)==0&&
		done==sizeof(readback)&&!memcmp(payload,readback,sizeof(payload)),
		"files beside a broken chain stay readable"
	)){r=EIO;goto out;}
	file_unref(fo),fo=NULL;
	if((r=fat_test_mount_close(&mount)))goto out;
	if(!check(
		crash_image_equal(td,before,before_count),
		"a broken chain is found before the image is changed"
	)){r=EIO;goto out;}
	r=0;
out:
	if(fo)file_unref(fo);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	crash_image_free(before);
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
	if((r=file_sync(fo)))goto out;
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

static int crash_rename_replace_stage(uint8_t stage){
	static const char source_name[]="SRC8.TXT";
	static const char victim_name[]="VICT8.TXT";
	static const char source_data[]="replacement source";
	static const char victim_data[]="replacement victim";
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	file*src=NULL,*victim=NULL,*again=NULL;
	char data[64];
	fat_dirent de;
	size_t owners=0;
	int r=ENOMEM,close_r;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_16)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if((r=crash_write_text(
		mount.root,source_name,source_data,&src
	)))goto out;
	if((r=file_sync(src)))goto out;
	if((r=crash_write_text(
		mount.root,victim_name,victim_data,&victim
	)))goto out;
	if((r=file_sync(victim)))goto out;
	sb->rename_crash_stage=stage;
	r=fat_dir_relocate(
		fat_file_node(src),fat_file_node(mount.root),victim_name,true
	);
	sb->rename_crash_stage=0;
	if(!check(
		r==ECANCELED,"replacement stops at the requested crash stage"
	)){r=EIO;goto out;}
	sb->read_only=true;
	file_unref(src),src=NULL;
	file_unref(victim),victim=NULL;
	if((close_r=fat_test_mount_close(&mount))){r=close_r;goto out;}
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if(stage==1){
		if(!check(
			file_lookup(
				mount.root,&again,source_name,FILE_READ
			)==0&&
			crash_read_text(
				mount.root,source_name,data,sizeof(data)
			)==0&&!strcmp(data,source_data)&&
			crash_read_text(
				mount.root,victim_name,data,sizeof(data)
			)==0&&!strcmp(data,victim_data),
			"replacement stage-one recovery keeps source and victim"
		)){r=EIO;goto out;}
	}else{
		if(!check(
			file_lookup(
				mount.root,&again,source_name,FILE_READ
			)==ENOENT&&
			crash_read_text(
				mount.root,victim_name,data,sizeof(data)
			)==0&&!strcmp(data,source_data),
			"replacement stage-two recovery keeps the new destination"
		)){r=EIO;goto out;}
	}
	if(again)file_unref(again),again=NULL;
	for(size_t i=0;;i++){
		int nr=fat_dir_nth(fat_file_node(mount.root),i,&de);
		if(nr==ENOENT)break;
		if(nr){r=nr;goto out;}
		if(de.attr&FAT_ATTR_TRANSACTION){r=EIO;goto out;}
		if(!memcmp(de.short_name,"VICT8   TXT",11))owners++;
	}
	if(!check(
		owners==1,"replacement recovery keeps one destination alias"
	)){r=EIO;goto out;}
	if((close_r=fat_test_mount_close(&mount))){r=close_r;goto out;}
	r=0;
out:
	if(again)file_unref(again);
	if(victim)file_unref(victim);
	if(src)file_unref(src);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int crash_empty_owner_scan(
	fat_node*root,const uint8_t short_name[11],
	const char*expect_name,const char*forbid_name,
	size_t*owners,size_t*expect_hits,size_t*forbid_hits
){
	fat_dirent de;
	*owners=*expect_hits=*forbid_hits=0;
	for(size_t i=0;;i++){
		int r=fat_dir_nth(root,i,&de);
		if(r==ENOENT)return 0;
		if(r)return r;
		if(de.attr&FAT_ATTR_TRANSACTION)return EIO;
		if(!(de.attr&FAT_ATTR_DIRECTORY)){
			if(de.start||de.size)return EIO;
		}
		if(short_name&&!memcmp(de.short_name,short_name,11))(*owners)++;
		if(expect_name&&!strcmp(de.name,expect_name))(*expect_hits)++;
		if(forbid_name&&!strcmp(de.name,forbid_name))(*forbid_hits)++;
	}
}

static int crash_empty_rename_stage(uint8_t stage,unsigned mode){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	file*fo=NULL,*other=NULL,*again=NULL;
	fat_node*node;
	uint8_t short_name[11];
	size_t owners=0,expect_hits=0,forbid_hits=0;
	const char*old_name,*new_name,*expect_name;
	/* An empty file has no chain to tell the source by, so the old name is kept. */
	bool replace=false,both=stage==1&&mode!=0;
	int r=ENOMEM,close_r;
	if(!td)return r;
	if(mode==0){
		old_name="foo.txt",new_name="FOO.TXT";
		memcpy(short_name,"FOO     TXT",11);
	}else if(mode==1){
		old_name="source-empty.txt",new_name="target-empty.txt";
		memcpy(short_name,"TARGET~1TXT",11);
	}else{
		old_name="source-empty.txt",new_name="aliasx-victim.txt";
		/* The victim is second, and the replacement takes the freed first alias. */
		memcpy(short_name,stage==1?"ALIASX~2TXT":"ALIASX~1TXT",11);
		replace=true;
	}
	if((r=fat_test_disk_init(td,FAT_KIND_16)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if(mode==2){
		if((r=fat_test_create(mount.root,"aliasx-other.txt",&other)))
			goto out;
		file_unref(other),other=NULL;
		if((r=fat_test_create(mount.root,"aliasx-victim.txt",&other)))
			goto out;
		file_unref(other),other=NULL;
		if((r=fat_test_create(mount.root,old_name,&fo)))goto out;
		if((r=file_lookup(
			mount.root,&other,"aliasx-other.txt",FILE_RW
		)))goto out;
		if((r=file_remove(other)))goto out;
		file_unref(other),other=NULL;
	}else if((r=fat_test_create(mount.root,old_name,&fo)))goto out;
	node=fat_file_node(fo);
	sb->rename_crash_stage=stage;
	r=fat_dir_relocate(node,fat_file_node(mount.root),new_name,replace);
	sb->rename_crash_stage=0;
	if(!check(
		r==ECANCELED,"empty rename stops at the requested crash stage"
	)){r=EIO;goto out;}
	sb->read_only=true;
	file_unref(fo),fo=NULL;
	if((close_r=fat_test_mount_close(&mount))){r=close_r;goto out;}
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if(!check(sb->was_dirty,"empty rename crash leaves the volume dirty")){
		r=EIO;
		goto out;
	}
	expect_name=mode==0&&stage==1?old_name:new_name;
	if(!check(
		file_lookup(mount.root,&again,expect_name,FILE_READ)==0,
		"empty rename recovery keeps exactly the intended owner"
	)){r=EIO;goto out;}
	file_unref(again),again=NULL;
	if(mode!=0){
		if(!check(
			file_lookup(mount.root,&again,old_name,FILE_READ)==(both?0:ENOENT),
			"empty move recovery drops the source only after its removal"
		)){r=EIO;goto out;}
		if(again)file_unref(again),again=NULL;
	}
	if(mode==2){
		if(!check(
			file_lookup(
				mount.root,&again,"aliasx-victim.txt",FILE_READ
			)==0,
			"empty overwrite recovery leaves one victim-name owner"
		)){r=EIO;goto out;}
		if(again)file_unref(again),again=NULL;
	}
	if((r=crash_empty_owner_scan(
		fat_file_node(mount.root),short_name,expect_name,
		mode==0&&stage==1?new_name:old_name,
		&owners,&expect_hits,&forbid_hits
	)))goto out;
	if(!check(owners==1,"empty rename recovery keeps one short alias")){
		r=EIO;
		goto out;
	}
	if(!check(
		expect_hits==1&&forbid_hits==(both?1U:0U),
		"empty rename recovery keeps exactly the intended name"
	)){r=EIO;goto out;}
	if(!check(
		fat_mirror_validate(sb)==0,
		"empty rename recovery leaves both FAT copies equal"
	)){r=EIO;goto out;}
	if((close_r=fat_test_mount_close(&mount))){r=close_r;goto out;}
	if((r=fat_test_mount_open_flags(
		td,&mount,FAT_MOUNT_NO_RECOVERY
	)))goto out;
	if((close_r=fat_test_mount_close(&mount))){r=close_r;goto out;}
	r=0;
out:
	if(again)file_unref(again);
	if(other)file_unref(other);
	if(fo)file_unref(fo);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

/* Zero names the root of a FAT32 volume, but some systems store its cluster. */
static int crash_subdir_recovery(bool by_cluster){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	file*dir=NULL,*fo=NULL;
	uint8_t raw[32];
	uint64_t off;
	char data[32];
	int r=ENOMEM,close_r;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if((r=file_mkdir(mount.root,&dir,"SUB",0700)))goto out;
	if((r=crash_write_text(dir,"IN.TXT","inside",&fo)))goto out;
	off=fat_cluster_offset(sb,fat_file_node(dir)->start)+32U;
	file_unref(fo),fo=NULL;
	file_unref(dir),dir=NULL;
	if((r=crash_power_cut(&mount)))goto out;
	if((r=fat_test_image_read(td,off,raw,sizeof(raw))))goto out;
	if(!check(
		!memcmp(raw,"..         ",11)&&!fat_get_le16(raw+26),
		"a directory below the root names it by zero"
	)){r=EIO;goto out;}
	if(by_cluster){
		fat_put_le16(raw+26,2);
		if((r=fat_test_image_write(td,off,raw,sizeof(raw))))goto out;
	}
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if(!check(
		sb->was_dirty&&!sb->read_only,
		"a dirty FAT32 volume with a subdirectory stays writable"
	)){r=EIO;goto out;}
	if((r=file_lookup(mount.root,&dir,"SUB",FILE_READ)))goto out;
	if(!check(
		crash_read_text(dir,"IN.TXT",data,sizeof(data))==0&&
		!strcmp(data,"inside"),
		"recovery keeps the contents of the subdirectory"
	)){r=EIO;goto out;}
	r=0;
out:
	if(fo)file_unref(fo);
	if(dir)file_unref(dir);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

/* Mounting a clean volume writes its dirty marker and nothing else. */
static int crash_mount_writes(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	uint32_t value=0;
	int r=ENOMEM,close_r;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	/* An orphan on a clean volume is not looked for. */
	if((r=fat_test_image_entry(td,FAT_KIND_32,10,0x0fffffffU)))goto out;
	for(unsigned dirty=0;dirty<2U;dirty++){
		if((r=crash_boot_write(td,FAT_KIND_32,dirty!=0)))goto out;
		if((r=fat_test_mount_open_flags(td,&mount,MS_RDONLY)))goto out;
		sb=mount.fs->userdata;
		if(!check(sb->was_dirty==(dirty!=0),"a read-only mount sees the marker")){
			r=EIO;
			goto out;
		}
		if((r=fat_test_mount_close(&mount)))goto out;
		if(!check(td->writes==0,"a read-only mount never writes")){
			r=EIO;
			goto out;
		}
	}
	if((r=crash_boot_write(td,FAT_KIND_32,false)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if(!check(
		!sb->read_only&&!sb->was_dirty&&td->writes==3U,
		"a clean writable mount writes both FAT markers and the boot marker"
	)){r=EIO;goto out;}
	if(!check(
		fat_test_image_entry_get(td,FAT_KIND_32,0,10,&value)==0&&
		value==0x0fffffffU,
		"a clean mount leaves the allocation table alone"
	)){r=EIO;goto out;}
	r=0;
out:
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

/* Truncating 1300 bytes to 600 writes the entry, two pieces of tail and both tables. */
static int crash_truncate_cut(unsigned point){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	file*fo=NULL;
	uint8_t payload[1300],readback[1300];
	uint32_t first=0,second=0,third=0,value=0;
	size_t done=0,size=0;
	int r=ENOMEM,close_r;
	if(!td)return r;
	for(size_t i=0;i<sizeof(payload);i++)payload[i]=(uint8_t)(i*31U+5U);
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_mount_open_flags(td,&mount,FAT_MOUNT_TEST_CRASH)))goto out;
	sb=mount.fs->userdata;
	if((r=fat_test_create(mount.root,"TRUNC.BIN",&fo)))goto out;
	if((r=file_write(fo,payload,sizeof(payload),&done))||done!=sizeof(payload)){
		r=r?:EIO;
		goto out;
	}
	if((r=file_sync(fo)))goto out;
	first=fat_file_node(fo)->start;
	if((r=fat_entry_get(sb,first,&second))||(r=fat_entry_get(sb,second,&third)))goto out;
	td->writes=0,td->crash_after=point;
	r=file_truncate(fo,600);
	td->crash_after=0;
	if(!check(
		r==ECANCELED&&td->crashed&&td->writes==point,
		"the truncation stops at the requested write"
	)){r=EIO;goto out;}
	file_unref(fo),fo=NULL;
	if((r=fat_test_mount_close(&mount)))goto out;
	td->crashed=false;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if(!check(
		sb->was_dirty&&!sb->read_only&&
		fat_entry_get(sb,second,&value)==0&&fat_value_eoc(sb,value)&&
		fat_entry_get(sb,third,&value)==0&&!value&&
		fat_mirror_validate(sb)==0,
		"recovery finishes an interrupted truncation"
	)){r=EIO;goto out;}
	if((r=file_lookup(mount.root,&fo,"TRUNC.BIN",FILE_READ)))goto out;
	if(!check(
		file_get_size(fo,&size)==0&&size==600U&&
		file_read(fo,readback,sizeof(readback),&done)==0&&
		done==600U&&!memcmp(payload,readback,600),
		"an interrupted truncation keeps the remaining data"
	)){r=EIO;goto out;}
	r=0;
out:
	if(fo)file_unref(fo);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

/*
 * Cut a directory move after the new entry (1), after the parent link (3) or
 * after the removal (2). A point also cuts the recovery at that write, and
 * *cut tells whether the recovery got so far.
 */
static int crash_move_dir_stage(uint8_t stage,bool to_root,unsigned point,bool*cut){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	file*from=NULL,*into=NULL,*moved=NULL,*fo=NULL;
	fat_node*dest;
	fat_dirent de;
	uint8_t raw[32];
	char data[32];
	int r=ENOMEM,close_r;
	*cut=false;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_mount_open_flags(td,&mount,FAT_MOUNT_TEST_CRASH)))goto out;
	sb=mount.fs->userdata;
	if((r=file_mkdir(mount.root,&from,"FROM",0700)))goto out;
	if((r=file_mkdir(mount.root,&into,"INTO",0700)))goto out;
	if((r=file_mkdir(from,&moved,"MOVED",0700)))goto out;
	if((r=crash_write_text(moved,"IN.TXT","inside",&fo)))goto out;
	if((r=file_sync(fo)))goto out;
	file_unref(fo),fo=NULL;
	dest=fat_file_node(to_root?mount.root:into);
	if(stage==3){
		td->crash_write_sector=(sector_t)(
			fat_cluster_offset(sb,fat_file_node(moved)->start)/BLOCK_SECTOR_SIZE
		);
		td->crash_write_count=1;
	}else sb->rename_crash_stage=stage;
	r=fat_dir_relocate(fat_file_node(moved),dest,"MOVED",false);
	sb->rename_crash_stage=0;
	if(!check(
		r==ECANCELED&&sb->crashed,
		"a directory move stops at the requested stage"
	)){r=EIO;goto out;}
	file_unref(moved),moved=NULL;
	file_unref(into),into=NULL;
	file_unref(from),from=NULL;
	if((r=fat_test_mount_close(&mount)))goto out;
	td->crashed=false;
	td->writes=0,td->crash_after=point;
	r=fat_test_mount_open_flags(td,&mount,FAT_MOUNT_TEST_CRASH);
	td->crash_after=0;
	if(point&&r==ECANCELED&&td->crashed){
		*cut=true;
		td->crashed=false;
		r=fat_test_mount_open(td,&mount);
	}
	if(r)goto out;
	sb=mount.fs->userdata;
	if(!check(
		sb->was_dirty&&!sb->read_only&&fat_mirror_validate(sb)==0,
		"a volume with an interrupted directory move stays writable"
	)){r=EIO;goto out;}
	if((r=file_lookup(mount.root,&from,"FROM",FILE_READ)))goto out;
	if((r=file_lookup(mount.root,&into,"INTO",FILE_READ)))goto out;
	if(!check(
		file_lookup(from,&fo,"MOVED",FILE_READ)==ENOENT,
		"recovery removes the moved directory from its old parent"
	)){r=EIO;goto out;}
	dest=fat_file_node(to_root?mount.root:into);
	if((r=file_lookup(to_root?mount.root:into,&moved,"MOVED",FILE_READ)))goto out;
	if((r=fat_dir_slot_read(sb,fat_file_node(moved),1,raw)))goto out;
	if(!check(
		fat_dir_find(dest,"MOVED",&de)==0&&!(de.attr&FAT_ATTR_TRANSACTION)&&
		fat_dirent_start(sb,raw)==(to_root?0U:dest->start)&&
		crash_read_text(moved,"IN.TXT",data,sizeof(data))==0&&
		!strcmp(data,"inside"),
		"recovery settles the moved directory in its new parent"
	)){r=EIO;goto out;}
	r=0;
out:
	if(fo)file_unref(fo);
	if(moved)file_unref(moved);
	if(into)file_unref(into);
	if(from)file_unref(from);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int crash_move_dir(uint8_t stage,bool to_root){
	bool cut=true;
	int r;
	if((r=crash_move_dir_stage(stage,to_root,0,&cut)))return r;
	cut=true;
	for(unsigned point=1;cut;point++){
		if(!check(point<=64U,"a recovery ends after a bounded number of writes"))return EIO;
		if((r=crash_move_dir_stage(stage,to_root,point,&cut)))return r;
		/* The marker alone is one write; a cut before the removal leaves more. */
		if(!check(cut||point>(stage==2?1U:2U),"the recovery is cut at each of its writes"))return EIO;
	}
	return 0;
}

static int fat_write_crash_selftest(void){
	char name[64];
	int r;
	#define RUN_CRASH_CASE(_name,_call) \
		do{if((r=crash_case_result((_name),(_call))))return r;}while(0)
	RUN_CRASH_CASE("growth",fat_growth_crash_selftest());
	RUN_CRASH_CASE("dirty-fat12",crash_dirty_cycle(FAT_KIND_12));
	RUN_CRASH_CASE("dirty-fat16",crash_dirty_cycle(FAT_KIND_16));
	RUN_CRASH_CASE("dirty-fat32",crash_dirty_cycle(FAT_KIND_32));
	RUN_CRASH_CASE("fat12-no-marker",crash_fat12_no_marker());
	RUN_CRASH_CASE("read-enomem",crash_read_enomem());
	RUN_CRASH_CASE("readonly-error",crash_readonly_error());
	RUN_CRASH_CASE("sync-retry",crash_sync_retry());
	RUN_CRASH_CASE("sticky-fsync",crash_sticky_fsync());
	RUN_CRASH_CASE("ecanceled-semantics",crash_ecanceled_semantics());
	RUN_CRASH_CASE("backup-boot-invalid",crash_backup_boot_invalid());
	RUN_CRASH_CASE("torn-chain",crash_torn_chain());
	RUN_CRASH_CASE("torn-dir-chain",crash_torn_dir_chain());
	RUN_CRASH_CASE("torn-split-dir-chain",crash_torn_split_dir_chain());
	RUN_CRASH_CASE("fat12-single-fat",crash_fat12_single_fat());
	RUN_CRASH_CASE("mutex-signals",crash_mutex_signals());
	RUN_CRASH_CASE("mapped-read-signal",crash_mapped_read_signal(0));
	RUN_CRASH_CASE("mapped-read-signal-readonly",crash_mapped_read_signal(MS_RDONLY));
	RUN_CRASH_CASE("release-chain-error",crash_release_chain_error());
	RUN_CRASH_CASE("vfs-unmount-retry",crash_vfs_unmount_retry());
	RUN_CRASH_CASE("unmount-flush-retry-fat16",crash_unmount_flush_retry(false));
	RUN_CRASH_CASE("unmount-flush-retry-marker",crash_unmount_flush_retry(true));
	RUN_CRASH_CASE("recovery-depth",crash_recovery_depth());
	RUN_CRASH_CASE("dir-cycle",crash_dir_cycle());
	RUN_CRASH_CASE("dir-limit",crash_dir_limit());
	RUN_CRASH_CASE("dir-boundary",crash_dir_boundary());
	RUN_CRASH_CASE("recovery-node-limit",crash_recovery_node_limit());
	RUN_CRASH_CASE("alias-linux",crash_alias_linux());
	RUN_CRASH_CASE("mirror-repair-fat12",crash_mirror_repair(FAT_KIND_12));
	RUN_CRASH_CASE("mirror-repair-fat32",crash_mirror_repair(FAT_KIND_32));
	RUN_CRASH_CASE("mirror-rollback-write",crash_mirror_rollback(false));
	RUN_CRASH_CASE("mirror-rollback-read",crash_mirror_rollback(true));
	RUN_CRASH_CASE("fsinfo-recovery",crash_fsinfo_recovery());
	RUN_CRASH_CASE("allocation-failure",crash_alloc_failure());
	RUN_CRASH_CASE("payload-rollback-write",crash_payload_rollback(false));
	RUN_CRASH_CASE("payload-rollback-grow",crash_payload_rollback(true));
	RUN_CRASH_CASE("recovery-imprint-fat12",crash_recovery_imprint(FAT_KIND_12));
	RUN_CRASH_CASE("recovery-imprint-fat16",crash_recovery_imprint(FAT_KIND_16));
	RUN_CRASH_CASE("recovery-imprint-fat32",crash_recovery_imprint(FAT_KIND_32));
	RUN_CRASH_CASE("recovery-conflicts",crash_recovery_conflicts());
	RUN_CRASH_CASE("recovery-validation-early",crash_recovery_validation(false));
	RUN_CRASH_CASE("recovery-validation-loop",crash_recovery_validation(true));
	RUN_CRASH_CASE("subdir-recovery-zero",crash_subdir_recovery(false));
	RUN_CRASH_CASE("subdir-recovery-cluster",crash_subdir_recovery(true));
	RUN_CRASH_CASE("mount-writes",crash_mount_writes());
	for(unsigned point=1;point<=5U;point++){
		snprintf(name,sizeof(name),"truncate-cut-%u",point);
		RUN_CRASH_CASE(name,crash_truncate_cut(point));
	}
	for(uint8_t stage=1;stage<=3U;stage++){
		snprintf(name,sizeof(name),"move-dir-%u-subdir",stage);
		RUN_CRASH_CASE(name,crash_move_dir(stage,false));
		snprintf(name,sizeof(name),"move-dir-%u-root",stage);
		RUN_CRASH_CASE(name,crash_move_dir(stage,true));
	}
	RUN_CRASH_CASE("rename-stage-one",crash_rename_stage(1));
	RUN_CRASH_CASE("rename-stage-two",crash_rename_stage(2));
	RUN_CRASH_CASE("rename-replace-stage-one",crash_rename_replace_stage(1));
	RUN_CRASH_CASE("rename-replace-stage-two",crash_rename_replace_stage(2));
	RUN_CRASH_CASE("empty-rename-stage-one-case-zero",crash_empty_rename_stage(1,0));
	RUN_CRASH_CASE("empty-rename-stage-two-case-zero",crash_empty_rename_stage(2,0));
	RUN_CRASH_CASE("empty-rename-stage-one-case-one",crash_empty_rename_stage(1,1));
	RUN_CRASH_CASE("empty-rename-stage-two-case-one",crash_empty_rename_stage(2,1));
	RUN_CRASH_CASE("empty-rename-stage-one-case-two",crash_empty_rename_stage(1,2));
	RUN_CRASH_CASE("empty-rename-stage-two-case-two",crash_empty_rename_stage(2,2));
	#undef RUN_CRASH_CASE
	return 0;
}

REGISTER_DRIVER_SELFTEST(
	fat_write_crash,"fat-write-crash","FAT growth does not publish stale cluster data",
	fat_write_crash_selftest,SELFTEST_EXPLICIT
);
