/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"fat-selftest/fat-selftest-private.h"
#undef TAG
#define TAG "fat-ro-firmware-test"
#include<kernel/firmware/firmware.h>
#include<kernel/storage/block-registry.h>
#include<kernel/fs/block-volume.h>
#include<kernel/tests/selftest.h>
#include<kernel/remoteproc/remoteproc.h>
#ifdef CONFIG_QCOM_SOC
#include<kernel/soc/qcom/firmware.h>
#include<kernel/core/board-serial.h>
#include<kernel/core/cmdline.h>
#include<stdio.h>
#include<kernel/core/log.h>
#include"../../drivers/gpu/adreno/platform.h"
#endif

typedef struct readonly_image{
	fat_test_disk backing;
	const block_device_operations*backend;
	unsigned reads,writes,flushes,fail_reads;
}readonly_image;

static unsigned passed,failed;

static bool check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
	return ok;
}

static int submit(gendisk*disk,bio*request){
	readonly_image*image=container_of((fat_test_disk*)disk->private,readonly_image,backing);
	if(request->op!=BIO_READ){image->writes++;return EROFS;}
	image->reads++;
	if(image->fail_reads){image->fail_reads--;return EIO;}
	return image->backend->submit(disk,request);
}

static int flush(gendisk*disk){
	readonly_image*image=container_of((fat_test_disk*)disk->private,readonly_image,backing);
	image->flushes++;
	return EROFS;
}

static const block_device_operations readonly_ops={.submit=submit,.flush=flush};

static int remove_disk(gendisk*disk){
	int r=EBUSY;
	selftest_wait_loop_state("read-only FAT disk removal leaves EBUSY","result=%d",r){
		if((r=del_disk(disk))!=EBUSY)return r;
		task_yield();
	}
}

static int partition_firmware(remoteproc*rproc,const firmware**fw,const char*name){
	return request_firmware_partition(fw,"fat-ro-firmware","image",name,rproc->dev);
}
static const remoteproc_ops partition_ops={.request_firmware=partition_firmware};

#ifdef CONFIG_QCOM_SOC
static void missing_vendor_partition(fat_test_disk*td){
	const char*names[]={"modem","vendor","vendor_a","vendor_b"};
	const firmware*fw=NULL;
	gendisk*partition=zalloc(sizeof(*partition));
	if(!check(partition!=NULL,"allocate modem partition fixture"))return;
	for(unsigned i=0;i<ARRAY_SIZE(names);i++){
		gendisk*existing=blk_disk_get_by_partlabel(names[i]);
		if(existing){blk_disk_put(existing);free(partition);return;}
	}
	strlcpy(partition->name,"fat-ro-modem",sizeof(partition->name));
	strlcpy(partition->part_label,"modem",sizeof(partition->part_label));
	partition->capacity=td->disk.capacity;
	partition->logical_block_size=td->disk.logical_block_size;
	partition->queue=&td->queue;partition->ops=&readonly_ops;
	partition->private=td;partition->parent=&td->disk;
	int error=add_disk(partition);
	if(check(!error,"register modem partition fixture")){
		error=qcom_request_firmware_partitions(&fw,"selftest-no-such-image.mbn",NULL);
		check(error==ENOENT&&!fw,"missing vendor and modem images are terminal after storage enumeration");
		if(fw)release_firmware(fw);
		if(!check(!remove_disk(partition),"remove modem partition fixture"))return;
	}
	free(partition);
}

static bool other_slot_capture(log_level level,const char*str,size_t length,void*data){
	unsigned*warnings=data;
	(void)length;
	if(level==LOG_WARNING&&strstr(str,"not the boot slot's vendor partition"))
		(*warnings)++;
	return true;
}

/* Booted from slot b with only slot a installed: vendor_b and vendor are absent. */
static void other_slot_vendor_partition(
	fat_test_disk*td,const char*payload,size_t expected
){
	const char*names[]={"vendor","vendor_a","vendor_b"};
	const firmware*fw=NULL;
	char saved[16],line[48];
	gendisk*partition=zalloc(sizeof(*partition));
	log_backend*backend;
	unsigned warnings=0;
	int error;
	if(!check(partition!=NULL,"allocate vendor_a partition fixture"))return;
	for(unsigned i=0;i<ARRAY_SIZE(names);i++){
		gendisk*existing=blk_disk_get_by_partlabel(names[i]);
		if(existing){blk_disk_put(existing);free(partition);return;}
	}
	strlcpy(partition->name,"fat-ro-vendor-a",sizeof(partition->name));
	strlcpy(partition->part_label,"vendor_a",sizeof(partition->part_label));
	partition->capacity=td->disk.capacity;
	partition->logical_block_size=td->disk.logical_block_size;
	partition->queue=&td->queue;partition->ops=&readonly_ops;
	partition->private=td;partition->parent=&td->disk;
	error=add_disk(partition);
	if(check(!error,"register vendor_a partition fixture")){
		strlcpy(saved,board_slot_suffix(),sizeof(saved));
		cmdline_apply_lines("androidboot.slot_suffix=_b",26,"androidboot.",INITDATA_CMDLINE);
		backend=log_register_flush_cb_no_replay("fat-ro-slot-test",LOG_DEBUG,
			other_slot_capture,&warnings);
		check(backend!=NULL,"capture the cross-slot firmware warning");
		error=qcom_request_firmware_partitions(&fw,"firmware.bin",NULL);
		if(backend)
			(void)log_unregister_flush_cb(backend);
		check(!error&&fw&&fw->size==expected,
			"slot b firmware falls back to the installed vendor_a partition");
		check(warnings==1,"a cross-slot vendor fallback is reported as a warning");
		if(fw)release_firmware(fw),fw=NULL;
		static adreno_platform gpu;
		static device gpu_dev;
		strlcpy(gpu_dev.id,"fat-ro-adreno",sizeof(gpu_dev.id));
		gpu.dev=&gpu_dev;
		error=adreno_firmware_get(&gpu,0,"firmware.bin");
		check(!error&&gpu.fw[0]&&gpu.fw[0]->size==expected&&
			!memcmp(gpu.fw[0]->data,payload,expected),
			"Adreno firmware loads through the shared vendor_a fallback");
		if(gpu.fw[0])release_firmware(gpu.fw[0]),gpu.fw[0]=NULL;
		snprintf(line,sizeof(line),"androidboot.slot_suffix=%s",saved);
		cmdline_apply_lines(line,strlen(line),"androidboot.",INITDATA_CMDLINE);
		check(!strcmp(board_slot_suffix(),saved),"restore the boot slot suffix");
		if(!check(!remove_disk(partition),"remove vendor_a partition fixture"))return;
	}
	free(partition);
}
#endif

static int read_image(fat_kind kind,bool hardware){
	static const char payload[]="read-only-partition-firmware";
	readonly_image*image=zalloc(sizeof(*image));
	gendisk*partition=zalloc(sizeof(*partition));
	fat_test_disk*td=image?&image->backing:NULL;
	fat_test_mount mount={0};
	const firmware*fw=NULL;
	file*folder=NULL,*fo=NULL,*denied=NULL,*alias=NULL,*unflagged=NULL;
	char data[sizeof(payload)];
	size_t done=0;
	bool disk_added=false,partition_added=false;
	int r=ENOMEM,close_r;
	if(!image||!partition)goto out;
	if((r=fat_test_disk_init(td,kind)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	if((r=file_mkdir(mount.root,&folder,"image",0700)))goto out;
	if((r=fat_test_create(folder,"firmware.bin",&fo)))goto out;
	if((r=file_write(fo,payload,sizeof(payload),&done))||done!=sizeof(payload)){r=r?:EIO;goto out;}
	file_unref(fo),fo=NULL;
	if((r=fat_test_create(folder,"firmware.mdt",&fo)))goto out;
	if((r=file_write(fo,payload,sizeof(payload),&done))||done!=sizeof(payload)){r=r?:EIO;goto out;}
	file_unref(fo),fo=NULL;file_unref(folder),folder=NULL;
	if((r=file_mkdir(mount.root,&folder,"firmware",0700)))goto out;
	if((r=fat_test_create(folder,"firmware.bin",&fo)))goto out;
	if((r=file_write(fo,payload,sizeof(payload),&done))||done!=sizeof(payload)){r=r?:EIO;goto out;}
	file_unref(fo);
	fo=NULL;
	file_unref(folder);
	folder=NULL;
	if((r=fat_test_mount_close(&mount)))goto out;
	image->backend=td->disk.ops;td->disk.ops=&readonly_ops;
	td->disk.read_only=!hardware;td->disk.hardware_read_only=hardware;
	if(!check(!(r=fat_test_mount_open(td,&mount)),"mount an effectively read-only FAT image"))goto out;
	fat_super*sb=mount.fs->userdata;
	check(sb&&sb->read_only&&!sb->dirty&&(mount.fs->mount_flags&MS_RDONLY),
		"effective device state forces a clean read-only mount");
	if(!check(!(r=file_open(mount.root,&fo,"image/firmware.bin",FILE_READ)),"open firmware without write access"))goto out;
	check(!file_read(fo,data,sizeof(data),&done)&&done==sizeof(data)&&!memcmp(data,payload,sizeof(data)),
		"read the existing firmware bytes on read-only storage");
	check(!file_sync(fo)&&!file_sync(mount.root),"read-only file and volume sync avoid media flushes");
	check(fat_test_create(mount.root,"denied.bin",&denied)==EROFS&&!denied,
		"read-only mount refuses creation without a backend request");
	file_unref(fo),fo=NULL;
	if(!check(!(r=fat_test_mount_close(&mount)),"unmount without dirty-bit or FSINFO writes"))goto out;
	td->disk.registered=false;
	memcpy(td->disk.name,"fat-ro-image",sizeof("fat-ro-image"));
	if((r=add_disk(&td->disk)))goto out;
	disk_added=true;
	memcpy(partition->name,"fat-ro-volume",sizeof("fat-ro-volume"));
	memcpy(partition->part_label,"fat-ro-firmware",sizeof("fat-ro-firmware"));
	partition->capacity=td->disk.capacity;partition->logical_block_size=td->disk.logical_block_size;
	partition->queue=&td->queue;partition->ops=&readonly_ops;partition->private=td;partition->parent=&td->disk;
	if((r=add_disk(partition)))goto out;
	partition_added=true;
#ifdef CONFIG_QCOM_SOC
	if(kind==FAT_KIND_12&&!hardware)missing_vendor_partition(td);
	if(kind==FAT_KIND_12&&!hardware)
		other_slot_vendor_partition(td,payload,sizeof(payload));
#endif
	check(blk_disk_read_only(partition),"firmware partition inherits read-only device state");
	r=file_open(NULL,&unflagged,
		"vfat://[block:partlabel:fat-ro-firmware]/image/firmware.bin",FILE_READ);
	check(r==ENOENT&&!unflagged,"unflagged kernel URL opens remain disabled");
	r=file_open(NULL,&alias,
		"vfat://[block:partlabel:fat-ro-firmware]/image/firmware.bin",
		FILE_READ|FILE_URL);
	if(!check(!r&&alias,"flagged in-kernel URL opens remain available"))goto out;
	check(!file_read(alias,data,sizeof(data),&done)&&done==sizeof(data)&&
		!memcmp(data,payload,sizeof(data)),"read through a flagged in-kernel URL");
	file_unref(alias);
	alias=NULL;
	r=request_firmware(&fw,"vfat://[block:partlabel:fat-ro-firmware]/image/firmware.bin",NULL);
	if(!check(!r&&fw&&fw->size==sizeof(payload)&&!memcmp(fw->data,payload,sizeof(payload)),
		"load firmware through the read-only partition URL"))goto out;
	check(!file_sync(fw->source),"sync the firmware source without flushing storage");
	r=file_open_mode(NULL,&alias,
		"msdos://[block:partlabel:fat-ro-firmware]/image/firmware.bin",
		FILE_READ|FILE_URL,0);
	check(!r&&alias&&alias->fs==fw->source->fs,"FAT URL aliases reuse one anonymous superblock");
	if(alias)file_unref(alias),alias=NULL;
	r=file_open_block_volume(&fat_driver,partition->registry_id,true,&alias);
	check(!r&&alias&&alias->fs==fw->source->fs,"firmware and URL roots reuse one anonymous superblock");
	check(!r&&alias&&has_bit(alias->fs->request_flags,MS_RDONLY),
		"a read-only block-volume open reaches the FAT mount request");
	if(alias)file_unref(alias),alias=NULL;
	release_firmware(fw),fw=NULL;
	r=request_firmware_in(&fw,"vfat://[block:partlabel:fat-ro-firmware]/image","path/firmware.bin",NULL);
	check(!r&&fw&&fw->size==sizeof(payload)&&!memcmp(fw->data,payload,sizeof(payload)),
		"reload firmware after syncing and closing a read-only source");
	release_firmware(fw),fw=NULL;
	r=request_firmware_partition(&fw,"fat-ro-firmware","image","firmware.bin",NULL);
	check(!r&&fw&&fw->size==sizeof(payload)&&!memcmp(fw->data,payload,sizeof(payload))&&
		fw->source->fs->mount_flags&MS_RDONLY,
		"detect the partition filesystem and load firmware through a read-only URL");
	release_firmware(fw),fw=NULL;
	image->fail_reads=1U;
	r=request_firmware_partition(&fw,"fat-ro-firmware","image","firmware.bin",NULL);
	check(!image->fail_reads&&!r&&fw&&fw->size==sizeof(payload)&&
		!memcmp(fw->data,payload,sizeof(payload)),
		"continue filesystem detection after an earlier probe read fails");
	if(fw)release_firmware(fw),fw=NULL;
	check(request_firmware_partition(&fw,"fat-ro-firmware","image","missing.bin",NULL)==ENOENT&&!fw,
		"missing firmware on an available partition remains a terminal file error");
	check(request_firmware_partition(&fw,"never-present-firmware","image","firmware.bin",NULL)==ENXIO&&!fw,
		"an unavailable firmware partition remains distinct from a missing image");
	remoteproc rproc={.ops=&partition_ops};
	r=remoteproc_request_firmware(&rproc,&fw,"/missing-partition-firmware.mbn","firmware.mbn");
	check(!r&&fw&&fw->size==sizeof(payload)&&!memcmp(fw->data,payload,sizeof(payload))&&
		strstr(fw->name,"firmware.mdt"),
		"remoteproc partition lookup preserves the split MDT fallback and source URL");
out:
	if(alias)file_unref(alias);
	if(unflagged)file_unref(unflagged);
	if(fw)release_firmware(fw);
	if(denied)file_unref(denied);
	if(fo)file_unref(fo);
	if(folder)file_unref(folder);
	if(mount.fs){close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	if(partition_added&&(close_r=remove_disk(partition)))return r?:close_r;
	if(disk_added&&(close_r=remove_disk(&td->disk)))return r?:close_r;
	if(image&&image->backend){
		check(image->reads&&!image->writes&&!image->flushes,
			"mount read sync and teardown issue only reads to the backend");
		log_debug("FAT%u hardware=%u reads=%u writes=%u flushes=%u",kind,hardware,image->reads,image->writes,image->flushes);
	}
	if(td)fat_test_disk_destroy(td);
	free(partition);free(image);
	return r;
}

static int readonly_firmware_selftest(void){
	static const fat_kind kinds[]={FAT_KIND_12,FAT_KIND_16,FAT_KIND_32};
	passed=failed=0;
	for(unsigned i=0;i<ARRAY_SIZE(kinds);i++)for(unsigned hardware=0;hardware<2;hardware++)
		check(!read_image(kinds[i],hardware),"complete read-only firmware image lifecycle");
	log_info("=== FAT read-only firmware self test: %u passed, %u failed ===",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(fat_ro_firmware,"fat-ro-firmware","Read-only FAT firmware lifecycle",readonly_firmware_selftest,SELFTEST_DEFAULT);
