/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"fat-selftest-private.h"

static int truncated_image(fat_kind kind){
	static const char payload[]="bounded-firmware-read";
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	file*fo=NULL;
	char data[sizeof(payload)];
	size_t done=0;
	int r=ENOMEM;
	if(!td)return r;
	if((r=fat_test_disk_init(td,kind)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	if((r=fat_test_create(mount.root,"firmware.bin",&fo)))goto out;
	if((r=file_write(fo,payload,sizeof(payload),&done)))goto out;
	if(done!=sizeof(payload)){r=EIO;goto out;}
	file_unref(fo),fo=NULL;
	if((r=fat_test_mount_close(&mount)))goto out;
	td->disk.capacity=kind==FAT_KIND_32?2048:1024;
	r=fat_test_mount_open(td,&mount);
	fat_test_check(r==EIO,"a truncated FAT volume cannot mount writable");
	if(!r)fat_test_mount_close(&mount);
	td->disk.read_only=true;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	fat_super*sb=mount.fs->userdata;
	fat_test_check(sb->kind==kind&&sb->read_only&&sb->max_cluster<4085,
		"a trimmed read-only volume preserves its original FAT entry width");
	if((r=file_lookup(mount.root,&fo,"firmware.bin",FILE_READ)))goto out;
	r=file_read(fo,data,sizeof(data),&done);
	fat_test_check(!r&&done==sizeof(data)&&!memcmp(data,payload,sizeof(data)),
		"firmware inside the surviving extent remains readable");
	file_unref(fo),fo=NULL;
	fat_test_check(fat_test_create(mount.root,"new.bin",&fo)==EROFS,
		"trimmed images reject file creation");
	if(fo)file_unref(fo),fo=NULL;
	fat_test_check(fat_raw_read(sb,td->disk.capacity*BLOCK_SECTOR_SIZE,data,1)==EIO&&
		!fat_cluster_valid(sb,sb->max_cluster+1),"reads and cluster chains stay inside the actual medium");
	if((r=fat_test_mount_close(&mount)))goto out;
	td->disk.capacity=16;
	r=fat_test_mount_open(td,&mount);
	fat_test_check(r==EIO,"a truncated FAT table is rejected even for read-only access");
	if(r==EIO)r=0;
out:
	if(fo)file_unref(fo);
	if(mount.fs)fat_test_mount_close(&mount);
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

int fat_test_truncated(void){
	int r=truncated_image(FAT_KIND_16);
	return r?:truncated_image(FAT_KIND_32);
}
