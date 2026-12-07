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

static int fat_write_crash_selftest(void){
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
	if(!check(r==ECANCELED&&written==0,"stop after linking before publishing the new size")){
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

REGISTER_DRIVER_SELFTEST(
	fat_write_crash,"fat-write-crash","FAT growth does not publish stale cluster data",
	fat_write_crash_selftest,SELFTEST_EXPLICIT
);
