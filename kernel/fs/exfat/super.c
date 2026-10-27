/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "exfat"
#include"exfat.h"
#include<kernel/core/log.h>

static uint32_t exfat_checksum32(const void*data,size_t length,uint32_t checksum,bool boot){
	const uint8_t*bytes=data;
	for(size_t i=0;i<length;i++){
		if(boot&&(i==106||i==107||i==112))continue;
		checksum=(checksum<<31)|(checksum>>1);
		checksum+=bytes[i];
	}
	return checksum;
}

static int exfat_boot_region(optical_super*super,uint8_t*boot,uint32_t sector_size){
	uint32_t checksum=0;
	uint64_t bytes=(uint64_t)12U*sector_size;
	int r;
	if(super->bytes<bytes)return EIO;
	for(unsigned sector=0;sector<11;sector++){
		size_t offset=(size_t)sector*sector_size;
		if((r=optical_read(super,offset,boot+offset,sector_size)))return r;
		checksum=exfat_checksum32(boot+offset,sector_size,checksum,!sector);
	}
	{
		size_t offset=(size_t)11U*sector_size;
		if((r=optical_read(super,offset,boot+offset,sector_size)))return r;
		for(size_t i=0;i<sector_size;i+=sizeof(uint32_t))
			if(optical_le32(boot+offset+i)!=checksum)return EINVAL;
	}
	return 0;
}

static int exfat_parse_boot(optical_super*super,const uint8_t*boot,exfat_volume*volume){
	uint64_t heap_offset,heap_bytes,volume_bytes;
	uint32_t sector_bytes,cluster_bytes;
	uint8_t sector_bits=boot[108],cluster_bits=boot[109];
	if(memcmp(boot+3,"EXFAT   ",8)||optical_le16(boot+510)!=0xaa55)return EINVAL;
	if(sector_bits<9||sector_bits>12||cluster_bits>25U-sector_bits)return EINVAL;
	sector_bytes=1U<<sector_bits;
	cluster_bytes=sector_bytes<<cluster_bits;
	volume->sector_size=sector_bytes;
	volume->sectors_per_cluster=1U<<cluster_bits;
	volume->cluster_size=cluster_bytes;
	volume->fat_offset=optical_le32(boot+80);
	volume->fat_length=optical_le32(boot+84);
	volume->cluster_offset=optical_le32(boot+88);
	volume->cluster_count=optical_le32(boot+92);
	volume->root_cluster=optical_le32(boot+96);
	volume->number_of_fats=boot[110];
	volume->volume_flags=optical_le16(boot+106);
	if(volume->fat_offset<24U||!volume->fat_length||!volume->cluster_count||
		volume->cluster_count>0xfffffff5U||
		(volume->number_of_fats!=1&&volume->number_of_fats!=2))return EINVAL;
	if((uint64_t)volume->fat_length*sector_bytes/4U<(uint64_t)volume->cluster_count+2U)return EINVAL;
	if((uint64_t)volume->fat_offset+(uint64_t)volume->fat_length*volume->number_of_fats>volume->cluster_offset)return EINVAL;
	if(volume->number_of_fats==2&&(volume->volume_flags&1U))
		volume->fat_offset+=volume->fat_length;
	if(volume->root_cluster<2||volume->root_cluster>=volume->cluster_count+2U)return EINVAL;
	if(optical_le64(boot+72)>super->bytes/sector_bytes)return EINVAL;
	volume_bytes=optical_le64(boot+72)*sector_bytes;
	heap_offset=(uint64_t)volume->cluster_offset*sector_bytes;
	heap_bytes=(uint64_t)volume->cluster_count*cluster_bytes;
	if(heap_offset>volume_bytes||heap_bytes>volume_bytes-heap_offset)return EINVAL;
	if((uint64_t)volume->fat_offset*sector_bytes>heap_offset||
		(uint64_t)volume->fat_length*sector_bytes>heap_offset-(uint64_t)volume->fat_offset*sector_bytes)return EINVAL;
	return 0;
}

static int exfat_identify(void*source,bool*match){
	uint8_t boot[512];
	int r;
	if(!match)return EINVAL;
	*match=false;
	if((r=optical_probe_read(source,0,boot,sizeof(boot))))return r;
	*match=!memcmp(boot+3,"EXFAT   ",8)&&optical_le16(boot+510)==0xaa55;
	return 0;
}

static int exfat_probe(optical_super*super){
	exfat_volume*volume;
	uint8_t*boot;
	uint32_t sector_size;
	int r;
	if(super->bytes<12U*512U)return EINVAL;
	if(!(boot=malloc(12U*4096U)))return ENOMEM;
	if((r=optical_read(super,0,boot,512U)))goto out;
	if(memcmp(boot+3,"EXFAT   ",8)||boot[108]<9||boot[108]>12){
		r=EINVAL;
		goto out;
	}
	sector_size=1U<<boot[108];
	if((r=exfat_boot_region(super,boot,sector_size)))goto out;
	if(!(volume=zalloc(sizeof(*volume)))){
		r=ENOMEM;
		goto out;
	}
	if((r=exfat_parse_boot(super,boot,volume)))goto fail;
	super->private=volume;
	super->block_size=volume->cluster_size;
	super->blocks=volume->cluster_count;
	if((r=exfat_load_root(super)))goto fail;
out:
	free(boot);
	return r;
fail:
	free(volume->upcase);
	free(volume);
	super->private=NULL;
	free(boot);
	return r;
}

static void exfat_destroy(optical_super*super){
	exfat_volume*volume=exfat_volume_of(super);
	if(!volume)return;
	free(volume->upcase);
	free(volume);
	super->private=NULL;
}

static const optical_format exfat_format={
	.probe=exfat_probe,
	.next=exfat_next,
	.load_entry=exfat_load_entry,
	.name_equal=exfat_name_equal,
	.destroy=exfat_destroy,
	.case_insensitive=true,
};

static int exfat_mount(filesystem*fs,file*root){
	if(!fs)return EINVAL;
	if(optical_option(fs->mount_options,"rw"))return EROFS;
	return optical_mount(fs,root,&exfat_format);
}

static fs_driver exfat_driver=OPTICAL_DRIVER_OPTIONS("exfat",EXFAT_MAGIC,exfat_mount,exfat_identify,true);
REGISTER_FILESYSTEM_DRIVER(exfat_driver);
