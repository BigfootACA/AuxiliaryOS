/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <ipcbus.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "bus.h"
#include "journal.h"
#include "manager.h"
#include "partition.h"

#define SECTORS_PER_FS_BLOCK 8U

struct resize_run {
	const char *disk_path, *partition_path, *mapping_path;
	struct partmgr_manager *manager;
	struct userdata_resize_intent intent;
	int bus, fd, dir;
	size_t index;
	uint64_t target, lease;
};

static bool read_u64(ipcbus_view view,const char *key,uint64_t *value){
	int64_t number;
	if(!ipcbus_view_int(ipcbus_view_get(view,key),&number)||number<0)return false;
	*value=(uint64_t)number;
	return true;
}

static int block_check(struct resize_run *run,const struct resize_partition *part,
	uint64_t *backing){
	ipcbus_result result={0};
	uint64_t start,bytes,number;
	int error=0;
	if(ipcbus_read_property(run->bus,run->partition_path,"Info",&result)<0)return errno;
	ipcbus_view view=result.value;
	const char *parent=ipcbus_view_string(ipcbus_view_get(view,"parent"),NULL);
	if(result.status<0)error=-result.status;
	else if(result.flags&IPCBUS_MSGF_ERROR)error=EIO;
	else if(!parent||strcmp(parent,run->disk_path)||
		!read_u64(view,"partition",&number)||number!=run->index+1||
		!read_u64(view,"start_bytes",&start)||start%512||start/512!=part->start_sector||
		!read_u64(view,"size_bytes",&bytes)||bytes%512||bytes/512!=part->sectors||
		!read_u64(view,"instance",backing)||!*backing)error=ESTALE;
	ipcbus_result_release(run->bus,&result);
	return error;
}

static int check_disk(struct resize_run *run){
	ipcbus_result result={0};
	struct stat st;
	uint64_t disk_major,disk_minor;
	if(fstat(run->fd,&st)<0)return errno;
	if(!S_ISBLK(st.st_mode))return ENOTBLK;
	if(ipcbus_read_property(run->bus,run->disk_path,"Info",&result)<0)return errno;
	int error=0;
	if(result.status<0)error=-result.status;
	else if(result.flags&IPCBUS_MSGF_ERROR)error=EIO;
	else if(!read_u64(result.value,"major",&disk_major)||disk_major!=major(st.st_rdev)||
		!read_u64(result.value,"minor",&disk_minor)||disk_minor!=minor(st.st_rdev))error=ESTALE;
	ipcbus_result_release(run->bus,&result);
	return error;
}

static bool partition_matches(const struct userdata_resize_intent *intent,
	const struct resize_partition *part){
	if(part->sectors%SECTORS_PER_FS_BLOCK)return false;
	uint64_t blocks=part->sectors/SECTORS_PER_FS_BLOCK;
	const uint32_t *crc=blocks==intent->record.old_size?intent->old_gpt_crc:
		blocks==intent->record.new_size?intent->new_gpt_crc:NULL;
	return crc&&!memcmp(crc,part->crc,sizeof(part->crc))&&
		part->start_sector==intent->start_sector&&part->sector_size==intent->disk_sector_size&&
		!memcmp(part->disk_guid,intent->disk_guid,16)&&!memcmp(part->guid,intent->part_guid,16);
}

static int start_transaction(struct resize_run *run){
	struct resize_partition part;
	struct resize_mapping map;
	struct resize_filesystem fs;
	uint64_t backing;
	int error=resize_partition_read(run->manager,run->fd,run->index,
		run->target*SECTORS_PER_FS_BLOCK,&part);
	if(error)return error;
	if((error=block_check(run,&part,&backing))||
		(error=resize_dm_inspect(run->bus,run->mapping_path,&map)))return error;
	if(map.backing!=backing||map.start_sector!=part.start_sector||map.sectors!=part.sectors||
		map.sectors%SECTORS_PER_FS_BLOCK)return ESTALE;
	error=resize_fs_inspect(run->bus,map.instance,run->target,&fs);
	if(error)return error;
	if(fs.blocks!=map.sectors/SECTORS_PER_FS_BLOCK||fs.mapped_blocks!=fs.blocks)return EUCLEAN;
	if(run->target==fs.blocks)return EALREADY;
	error=resize_fs_apply(run->bus,map.instance,run->target,&fs,true);
	if(error)return error;
	run->intent=(struct userdata_resize_intent){
		.record={.old_size=fs.blocks,.new_size=run->target,.old_checkpoint=fs.checkpoint},
		.start_sector=part.start_sector,.iv_offset=map.iv_offset,.dun_start=map.dun_start,
		.disk_sector_size=part.sector_size,.dm_sector_size=map.sector_size,.dm_flags=map.flags,
	};
	memcpy(run->intent.disk_guid,part.disk_guid,16);
	memcpy(run->intent.part_guid,part.guid,16);
	memcpy(run->intent.fs_uuid,fs.uuid,16);
	memcpy(run->intent.old_gpt_crc,part.crc,sizeof(part.crc));
	memcpy(run->intent.new_gpt_crc,part.target_crc,sizeof(part.target_crc));
	return userdata_resize_intent_save(run->dir,&run->intent);
}

static int run_resize(struct resize_run *run){
	int error=userdata_resize_intent_load(run->dir,&run->intent);
	if(error==ENOENT)error=start_transaction(run);
	if(error)return error;
	struct userdata_resize_intent *intent=&run->intent;
	if(run->target!=intent->record.new_size)return ESTALE;
	uint64_t target_sectors=run->target*SECTORS_PER_FS_BLOCK;
	for(unsigned step=0;step<16;step++){
		struct resize_partition part;
		struct resize_mapping map={0};
		struct resize_filesystem fs={0};
		uint64_t backing;
		enum userdata_resize_action action;
		error=resize_partition_read(run->manager,run->fd,run->index,0,&part);
		if(error)return error;
		if(!partition_matches(intent,&part))return EUCLEAN;
		if((error=block_check(run,&part,&backing)))return error;
		struct userdata_resize_observation observed={
			.gpt_size=part.sectors/SECTORS_PER_FS_BLOCK,.gpt_coherent=true,
			.identity_matches=true,.mapping=USERDATA_DM_DETACHED,
		};
		if(!run->lease){
			if((error=resize_dm_inspect(run->bus,run->mapping_path,&map)))return error;
			if(map.backing!=backing||map.start_sector!=intent->start_sector||
				map.iv_offset!=intent->iv_offset||map.dun_start!=intent->dun_start||
				map.sector_size!=intent->dm_sector_size||map.flags!=intent->dm_flags||
				map.sectors%SECTORS_PER_FS_BLOCK)return EUCLEAN;
			error=resize_fs_inspect(run->bus,map.instance,run->target,&fs);
			if(error)return error;
			if(memcmp(fs.uuid,intent->fs_uuid,16)||fs.mapped_blocks!=map.sectors/SECTORS_PER_FS_BLOCK)
				return EUCLEAN;
			observed.mapping=USERDATA_DM_ATTACHED;
			observed.dm_size=fs.mapped_blocks;
			observed.fs_size=fs.blocks;
			observed.checkpoint=fs.checkpoint;
			observed.fs_clean=true;
		}
		if((error=userdata_resize_next(&intent->record,&observed,&action)))return error;
		switch(action){
		case USERDATA_DETACH_DM:
			error=resize_dm_detach(run->bus,run->mapping_path,map.instance,&run->lease);
			break;
		case USERDATA_GROW_GPT:
		case USERDATA_SHRINK_GPT:
			error=resize_partition_read(run->manager,run->fd,run->index,target_sectors,&part);
			if(!error&&(!partition_matches(intent,&part)||
				memcmp(part.target_crc,intent->new_gpt_crc,sizeof(part.target_crc))))error=EUCLEAN;
			if(!error)error=resize_partition_commit(run->manager);
			break;
		case USERDATA_RECORD_GPT_GROWN:
			intent->record.stage=USERDATA_GPT_GROWN;
			error=userdata_resize_intent_save(run->dir,intent);
			break;
		case USERDATA_REBIND_DM:
			if(!run->lease)return ENOKEY;
			error=resize_dm_rebind(run->bus,run->mapping_path,run->lease,backing,target_sectors);
			if(!error)run->lease=0;
			break;
		case USERDATA_SET_DM_LENGTH:
			error=resize_dm_length(run->bus,run->mapping_path,map.instance,target_sectors);
			break;
		case USERDATA_RESIZE_FS:
			error=resize_fs_apply(run->bus,map.instance,run->target,&fs,false);
			break;
		case USERDATA_CHECK_FS:
			intent->record.resized_checkpoint=fs.checkpoint;
			intent->record.stage=USERDATA_FS_RESIZED;
			error=userdata_resize_intent_save(run->dir,intent);
			break;
		case USERDATA_VERIFY:
			intent->record.stage=USERDATA_VERIFIED;
			error=userdata_resize_intent_save(run->dir,intent);
			break;
		case USERDATA_DONE:
			return 0;
		}
		if(error)return error;
	}
	return ELOOP;
}

static bool parse_index(const char *text,uint64_t *out){
	uint64_t value=0;
	if(!*text)return false;
	for(;*text;text++){
		if(*text<'0'||*text>'9'||value>(UINT32_MAX-(unsigned)(*text-'0'))/10U)return false;
		value=value*10+(unsigned)(*text-'0');
	}
	*out=value;
	return value!=0;
}

int main(int argc,char **argv){
	struct resize_run run={.fd=-1,.bus=-1,.dir=-1};
	uint64_t number;
	if(argc!=8||!parse_index(argv[6],&number)||!parse_index(argv[7],&run.target)){
		fprintf(stderr,"usage: userdata-resize DISK DISK-OBJECT PARTITION-OBJECT DM-OBJECT JOURNAL-DIR GPT-NUMBER BLOCKS\n");
		return 2;
	}
	run.index=(size_t)(number-1);
	run.disk_path=argv[2];
	run.partition_path=argv[3];
	run.mapping_path=argv[4];
	int error=EACCES;
	if(geteuid())goto out;
	run.dir=open(argv[5],O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	if(run.dir<0){error=errno;goto out;}
	if((error=partmgr_manager_open(argv[1],run.disk_path,&run.manager)))goto out;
	run.fd=open(argv[1],O_RDONLY|O_CLOEXEC);
	if(run.fd<0){error=errno;goto out;}
	run.bus=ipcbus_create();
	if(run.bus<0){error=errno;goto out;}
	if((error=check_disk(&run)))goto out;
	error=run_resize(&run);
out:
	if(run.bus>=0)ipcbus_destroy(run.bus);
	if(run.fd>=0)close(run.fd);
	partmgr_manager_close(run.manager);
	if(run.dir>=0)close(run.dir);
	if(error){fprintf(stderr,"userdata-resize: %s\n",strerror(error));return 1;}
	printf("Verified userdata size: %llu blocks\n",(unsigned long long)run.target);
	return 0;
}
