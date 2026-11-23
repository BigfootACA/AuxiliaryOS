/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Android dynamic partitions: the "super" partition carries liblp metadata
 * (system/core/fs_mgr/liblp/include/liblp/metadata_format.h) describing
 * logical partitions as runs of its own sectors. Each logical partition of
 * the boot slot's metadata becomes a read-only dm-N labelled with its name
 * (vendor_b, odm_b, ...), as Linux does through dm-linear.
 *
 * Checksums are SHA-256 and the crypto providers may not exist yet when the
 * partition table is scanned, so every structure is bounds-checked instead
 * and the backup copy is used when the primary does not parse.
 */

#define TAG "super"
#include<errno.h>
#include<defines.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/board-serial.h>
#include<kernel/core/log.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/storage/device-mapper.h>

#define LP_PARTITION_RESERVED_BYTES 4096U
#define LP_METADATA_GEOMETRY_SIZE 4096U
#define LP_METADATA_GEOMETRY_MAGIC 0x616c4467U
#define LP_METADATA_HEADER_MAGIC 0x414c5030U
#define LP_METADATA_MAJOR_VERSION 10U
#define LP_METADATA_MINOR_VERSION_MAX 2U
#define LP_METADATA_MAX_SIZE (1024U*1024U)
#define LP_PARTITION_NAME_LENGTH 36U
#define LP_PARTITION_ATTR_DISABLED (1U<<3)
#define LP_TARGET_TYPE_LINEAR 0U
#define LP_TARGET_TYPE_ZERO 1U
#define LP_SECTOR_SIZE 512U

/* Geometry: magic, struct_size, checksum[32], metadata_max_size, metadata_slot_count, logical_block_size. */
#define LP_GEOMETRY_STRUCT_SIZE 52U
/* Header table descriptors: offset, num_entries, entry_size. */
#define LP_HEADER_PARTITIONS 80U
#define LP_HEADER_EXTENTS 92U
#define LP_HEADER_V10_SIZE 128U
#define LP_PARTITION_ENTRY_SIZE 52U
#define LP_EXTENT_ENTRY_SIZE 24U

typedef struct lp_table{
	uint32_t offset;
	uint32_t count;
	uint32_t entry_size;
}lp_table;

static uint32_t lp_le32(const uint8_t*p){
	return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
}

static uint64_t lp_le64(const uint8_t*p){
	return (uint64_t)lp_le32(p)|(uint64_t)lp_le32(p+4)<<32;
}

/* Reads in the device's own blocks; offset and length are multiples of 4096. */
static int lp_read(gendisk*super,uint64_t offset,void*data,size_t length){
	return blk_read(super,offset/LP_SECTOR_SIZE,data,length);
}

static int lp_geometry(gendisk*super,uint8_t*block,uint32_t*max_size,uint32_t*slots){
	int r=EINVAL;
	/* The primary copy follows the reserved bytes; the backup follows it. */
	for(unsigned copy=0;copy<2U;copy++){
		uint64_t at=LP_PARTITION_RESERVED_BYTES+(uint64_t)copy*LP_METADATA_GEOMETRY_SIZE;
		if((r=lp_read(super,at,block,LP_METADATA_GEOMETRY_SIZE))!=0)continue;
		if(lp_le32(block)!=LP_METADATA_GEOMETRY_MAGIC||lp_le32(block+4)!=LP_GEOMETRY_STRUCT_SIZE){
			r=ENOENT;
			continue;
		}
		*max_size=lp_le32(block+40);
		*slots=lp_le32(block+44);
		if(!*max_size||*max_size>LP_METADATA_MAX_SIZE||*max_size%LP_SECTOR_SIZE||!*slots||*slots>16U){
			r=EINVAL;
			continue;
		}
		return 0;
	}
	return r;
}

static bool lp_table_valid(const uint8_t*header,unsigned at,uint32_t tables_size,uint32_t minimum,lp_table*table){
	table->offset=lp_le32(header+at);
	table->count=lp_le32(header+at+4);
	table->entry_size=lp_le32(header+at+8);
	if(table->entry_size<minimum)return false;
	if(table->count>tables_size/table->entry_size)return false;
	return table->offset<=tables_size&&(uint64_t)table->count*table->entry_size<=tables_size-table->offset;
}

/* One metadata copy, read and checked: on success *tables points into data. */
static int lp_metadata(
	gendisk*super,uint64_t at,uint8_t*data,uint32_t max_size,
	const uint8_t**tables,lp_table*partitions,lp_table*extents
){
	uint32_t header_size,tables_size,minor;
	int r;
	if((r=lp_read(super,at,data,max_size))!=0)return r;
	if(lp_le32(data)!=LP_METADATA_HEADER_MAGIC)return ENOENT;
	minor=lp_le32(data+4)>>16;
	if((lp_le32(data+4)&0xffffU)!=LP_METADATA_MAJOR_VERSION||minor>LP_METADATA_MINOR_VERSION_MAX)return ENOTSUP;
	header_size=lp_le32(data+8);
	tables_size=lp_le32(data+44);
	if(header_size<LP_HEADER_V10_SIZE||header_size>max_size||tables_size>max_size-header_size)return EINVAL;
	if(!lp_table_valid(data,LP_HEADER_PARTITIONS,tables_size,LP_PARTITION_ENTRY_SIZE,partitions)||
		!lp_table_valid(data,LP_HEADER_EXTENTS,tables_size,LP_EXTENT_ENTRY_SIZE,extents))return EINVAL;
	*tables=data+header_size;
	return 0;
}

/* The slot the bootloader booted: "_b" is slot 1, anything else slot 0. */
static uint32_t lp_boot_slot(uint32_t slots){
	const char*suffix=board_slot_suffix();
	uint32_t slot=suffix[0]=='_'&&suffix[1]>='a'&&suffix[1]<='z'&&!suffix[2]?(uint32_t)(suffix[1]-'a'):0U;
	return slot<slots?slot:0U;
}

static int lp_map_partition(
	gendisk*super,const uint8_t*entry,const uint8_t*tables,const lp_table*extents,unsigned*mapped
){
	char name[LP_PARTITION_NAME_LENGTH+1U];
	uint32_t first=lp_le32(entry+40),count=lp_le32(entry+44);
	dm_target*targets;
	sector_t start=0;
	gendisk*disk=NULL;
	int r=0;
	memcpy(name,entry,LP_PARTITION_NAME_LENGTH);
	name[LP_PARTITION_NAME_LENGTH]=0;
	if(!name[0]||!count||(lp_le32(entry+36)&LP_PARTITION_ATTR_DISABLED))return 0;
	if(first>extents->count||count>extents->count-first)return EINVAL;
	if(!(targets=calloc(count,sizeof(*targets))))return ENOMEM;
	for(uint32_t index=0;index<count;index++){
		const uint8_t*extent=tables+extents->offset+(size_t)(first+index)*extents->entry_size;
		uint64_t sectors=lp_le64(extent),data=lp_le64(extent+12);
		uint32_t type=lp_le32(extent+8),source=lp_le32(extent+20);
		if(type==LP_TARGET_TYPE_ZERO)dm_target_zero(&targets[index],start,sectors);
		else if(type==LP_TARGET_TYPE_LINEAR&&source==0){
			gendisk*device=blk_disk_get_by_dev(super->dev);
			if(!device){
				r=ENODEV;
				break;
			}
			if((r=dm_target_linear(&targets[index],start,sectors,device,data))!=0){
				blk_disk_put(device);
				break;
			}
		}else{
			/* Retrofit layouts span other block devices; not described here. */
			log_verb("%s: extent %u targets block device %u, not mapped",name,index,source);
			r=ENOTSUP;
			break;
		}
		start+=sectors;
	}
	if(!r)r=dm_create(name,NULL,targets,count,true,&disk);
	if(r){
		for(uint32_t index=0;index<count;index++)
			if(targets[index].type&&targets[index].type->release)targets[index].type->release(&targets[index]);
		log_warn("%s: cannot map logical partition: %s",name,strerror(r));
	}else{
		log_verb("%s: %s, %"FMT_U64" MiB in %u extent%s",disk->name,name,
			(uint64_t)(disk->capacity/2048U),count,count==1?"":"s");
		(*mapped)++;
	}
	free(targets);
	return r;
}

int dm_android_super_scan(gendisk*super){
	uint8_t*geometry=NULL,*data=NULL;
	const uint8_t*tables=NULL;
	lp_table partitions,extents;
	uint32_t max_size,slots,slot,block;
	unsigned mapped=0;
	int r;
	if(unlikely(!super))RET(EINVAL);
	block=super->logical_block_size?:LP_SECTOR_SIZE;
	if(block>LP_METADATA_GEOMETRY_SIZE||LP_METADATA_GEOMETRY_SIZE%block)RET(ENOTSUP);
	if(!(geometry=malloc(LP_METADATA_GEOMETRY_SIZE)))RET(ENOMEM);
	if((r=lp_geometry(super,geometry,&max_size,&slots))!=0)goto out;
	/* Whole device blocks: liblp sizes metadata in 512-byte units. */
	max_size=(max_size+block-1U)/block*block;
	if(!(data=malloc(max_size))){
		r=ENOMEM;
		goto out;
	}
	slot=lp_boot_slot(slots);
	{
		uint64_t primary=LP_PARTITION_RESERVED_BYTES+2ULL*LP_METADATA_GEOMETRY_SIZE;
		uint64_t backup=primary+(uint64_t)max_size*slots;
		r=lp_metadata(super,primary+(uint64_t)slot*max_size,data,max_size,&tables,&partitions,&extents);
		if(r)r=lp_metadata(super,backup+(uint64_t)slot*max_size,data,max_size,&tables,&partitions,&extents);
	}
	if(r)goto out;
	for(uint32_t index=0;index<partitions.count;index++)
		(void)lp_map_partition(
			super,tables+partitions.offset+(size_t)index*partitions.entry_size,tables,&extents,&mapped
		);
	log_info("%s: mapped %u logical partitions from slot %u metadata",super->name,mapped,slot);
out:
	if(r&&r!=ENOENT)log_warn("%s: cannot read dynamic partition metadata: %s",super->name,strerror(r));
	free(data);
	free(geometry);
	return r;
}
