/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"fat-selftest/fat-selftest-private.h"
#undef TAG
#define TAG "fat-firmware-parity"
#include<kernel/firmware/firmware.h>
#include<kernel/tests/selftest.h>
#include<kernel/tests/fs-release.h>
#include<stdio.h>
#ifdef CONFIG_QCOM_SOC
#include<elf.h>
#include<kernel/core/driver.h>
#include<kernel/soc/qcom/mdt-loader.h>
#endif

static unsigned passed,failed,files;

static bool check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
	return ok;
}

#ifdef CONFIG_QCOM_SOC
static int compare_mdt(const firmware*source,const firmware*loaded){
	qcom_mdt_info info;
	device dev={0};
	void*expected=NULL,*actual=NULL,*a=NULL,*b=NULL;
	size_t length=0,a_size=0,b_size=0;
	uint64_t relocation;
	int r=qcom_mdt_get_info(source,&info);
	if(r)return r;
	if((r=qcom_mdt_get_size(source,&length)))return r;
	if((r=qcom_mdt_read_metadata(&dev,source,source->name,&a,&a_size)))goto out;
	if((r=qcom_mdt_read_metadata(&dev,loaded,loaded->name,&b,&b_size)))goto out;
	if(!check(a_size==b_size&&!memcmp(a,b,a_size),"MDT metadata and hash bytes equal source")){r=EIO;goto out;}
	expected=malloc(length),actual=malloc(length);
	if(!expected||!actual){r=ENOMEM;goto out;}
	memset(expected,0xa5,length);memset(actual,0xa5,length);
	r=qcom_mdt_load_no_init(&dev,source,source->name,expected,info.minimum,length,&relocation);
	if(r)goto out;
	r=qcom_mdt_load_no_init(&dev,loaded,loaded->name,actual,info.minimum,length,&relocation);
	if(r)goto out;
	if(!check(!memcmp(expected,actual,length),"MDT split segments, BSS and gaps equal source image")){r=EIO;goto out;}
	const Elf32_Ehdr*header=(const Elf32_Ehdr*)source->data;
	const Elf32_Phdr*program=(const Elf32_Phdr*)(source->data+header->e_phoff);
	for(unsigned i=0;i<header->e_phnum;i++){
		if(program[i].p_type!=PT_LOAD||!program[i].p_memsz||
			(program[i].p_flags&QCOM_MDT_TYPE_MASK)==QCOM_MDT_TYPE_HASH)continue;
		size_t start=program[i].p_paddr-relocation+program[i].p_filesz;
		size_t zero=program[i].p_memsz-program[i].p_filesz;
		bool clean=true;
		for(size_t j=0;j<zero;j++)if(((uint8_t*)actual)[start+j]){clean=false;break;}
		if(!check(clean,"MDT BSS is explicitly zero rather than copied from media")){r=EIO;goto out;}
	}
	log_debug("MDT %s metadata=%zu segments=%u span=%zu byte parity passed",
		loaded->name,a_size,info.loadable_segments,length);
out:
	free(expected);free(actual);free(a);free(b);
	return r;
}
#endif

static int mount_image(gendisk*disk,fat_test_mount*mount){
	int r;
	memzero(mount,sizeof(*mount));
	if(!(mount->fs=filesystem_new()))return ENOMEM;
	mount->fs->drv=&fat_driver,mount->fs->source=disk;
	mount->fs->anonymous=true;
	if(!(mount->root=file_new())){
		if(!selftest_filesystem_release(mount->fs))return EBUSY;
		mount->fs=NULL;
		return ENOMEM;
	}
	mount->root->fs=filesystem_ref(mount->fs);
	mount->root->type=FILE_FOLDER,mount->root->flags=FILE_RW;
	if((r=fat_super_mount(mount->fs,mount->root))){
		file_unref(mount->root),mount->root=NULL;
		if(!selftest_filesystem_release(mount->fs))return EBUSY;
		mount->fs=NULL;
	}
	return r;
}

static int compare_file(file*root,const char*name,bool ro){
	static const size_t chunks[]={1,511,4093,16387,131071,262149};
	static const size_t positions[]={0,511,4095,16383,16384,131071,131072};
	const firmware*reference=NULL,*loaded=NULL;
	file*fo=NULL,*second=NULL;
	uint8_t*buffer=NULL;
	char source[FILE_PATH_MAX],path[FILE_PATH_MAX];
	size_t size=0,done=0,offset=0;
	int r;
	snprintf(source,sizeof(source),"/fat-parity/source/%s",name);
	snprintf(path,sizeof(path),"image/%s",name);
	if((r=request_firmware(&reference,source,NULL)))goto out;
	if((r=file_open(root,&fo,path,FILE_READ)))goto out;
	if((r=file_get_size(fo,&size)))goto out;
	if(!check(size==reference->size,"FAT file size equals source size")){r=EIO;goto out;}
	buffer=malloc(MAX(size,(size_t)262149));
	if(!buffer){r=ENOMEM;goto out;}
	for(unsigned i=0;offset<size;i++){
		size_t want=MIN(chunks[i%ARRAY_SIZE(chunks)],size-offset);
		r=file_read(fo,buffer,want,&done);
		if(r||done!=want||memcmp(buffer,reference->data+offset,want)){
			log_error("%s ro=%u offset=%zu wanted=%zu got=%zu r=%d",name,ro,offset,want,done,r);
			r=r?:EIO;
			goto out;
		}
		offset+=done;
	}
	check(!file_read(fo,buffer,1,&done)&&!done,"EOF returns zero bytes");
	if((r=file_open(root,&second,path,FILE_READ)))goto out;
	for(unsigned i=0;i<ARRAY_SIZE(positions)+1;i++){
		size_t at=i<ARRAY_SIZE(positions)?positions[i]:(size?size-1:0);
		if(at>=size)continue;
		size_t want=MIN(size-at,(size_t)262149);
		file*reader=i&1?fo:second;
		if((r=file_set_pos(reader,(off_t)at)))goto out;
		r=file_read(reader,buffer,want,&done);
		if(!check(!r&&done==want&&!memcmp(buffer,reference->data+at,want),
			"independent forward and backward reads equal source bytes")){r=r?:EIO;goto out;}
	}
	if(size){
		firmware context={.source=fo};
		r=request_firmware_into_buf_relative(&context,&loaded,path,NULL,buffer,size);
		if(!check(!r&&loaded&&loaded->size==size&&!memcmp(buffer,reference->data,size),
			"MDT-style direct firmware load equals every source byte"))r=r?:EIO;
#ifdef CONFIG_QCOM_SOC
		const char*extension=strrchr(name,'.');
		if(!r&&extension&&(!strcmp(extension,".mdt")||!strcmp(extension,".mbn")))
			r=compare_mdt(reference,loaded);
#endif
	}
out:
	if(loaded)release_firmware(loaded);
	if(second)file_unref(second);
	if(fo)file_unref(fo);
	if(reference)release_firmware(reference);
	free(buffer);
	return r;
}

static int read_manifest(file*root,bool ro){
	file*manifest=NULL;
	char name[FILE_NAME_MAX];
	size_t used=0,done;
	int r=file_open(NULL,&manifest,"/fat-parity/manifest",FILE_READ);
	if(r)return r;
	while(!(r=file_read(manifest,name+used,1,&done))&&done){
		if(name[used]=='\n'){
			name[used]=0;
			r=compare_file(root,name,ro);
			if(!check(!r,"complete firmware file matches its independent source"))break;
			files++;
			log_debug("file=%s ro=%u byte parity passed",name,ro);
			used=0;
		}else if(++used>=sizeof(name)-1){r=ENAMETOOLONG;break;}
	}
	if(!r&&used)r=EINVAL;
	file_unref(manifest);
	return r;
}

static int firmware_parity_selftest(void){
	file*manifest=NULL;
	int r=file_open(NULL,&manifest,"/fat-parity/manifest",FILE_READ);
	if(r)return r==ENOENT?ENODEV:r;
	file_unref(manifest);
	passed=failed=files=0;
	for(unsigned ro=0;ro<2;ro++){
		gendisk*disk=blk_disk_get_by_name("vda");
		fat_test_mount mount={0};
		if(disk&&blk_disk_read_only(disk)!=!!ro){
			blk_disk_put(disk);
			disk=blk_disk_get_by_name("vdb");
		}
		if(!disk)return ENODEV;
		r=mount_image(disk,&mount);
		if(check(!r,"mount the firmware fixture")){
			fat_super*sb=mount.fs->userdata;
			check(sb&&sb->read_only==!!ro,"RW and RO use their respective FAT read paths");
			log_debug("FAT%u sector=%u cluster=%u ro=%u",sb->kind,sb->bytes_per_sector,
				sb->bytes_per_sector*sb->sectors_per_cluster,ro);
			r=read_manifest(mount.root,ro);
			int close_r=fat_test_mount_close(&mount);
			if(!r)r=close_r;
		}
		blk_disk_put(disk);
		if(r)break;
	}
	log_debug("FAT firmware byte parity: files=%u passed=%u failed=%u r=%d",files,passed,failed,r);
	return r?:failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(fat_firmware_parity,"fat-firmware-parity","FAT firmware byte parity",firmware_parity_selftest,SELFTEST_ALLOW_ENODEV);
