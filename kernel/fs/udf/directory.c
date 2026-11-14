/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"udf.h"

static int identifier_location(optical_node*directory,uint64_t cursor,uint32_t*block){
	if(directory->inline_data){
		*block=(uint32_t)directory->location;
		return 0;
	}
	optical_super*super=directory->super;
	udf_volume*volume=super->private;
	uint64_t start=0;
	for(size_t i=0;i<directory->extent_count;i++){
		optical_extent*extent=&directory->extents[i];
		if(cursor>=start&&cursor-start<extent->length){
			if(extent->hole)return EIO;
			uint64_t physical=(extent->offset+cursor-start)/super->block_size;
			for(size_t index=0;index<volume->partition_count;index++){
				udf_partition*partition=&volume->partitions[index];
				if(physical>=partition->start&&physical-partition->start<partition->blocks){
					*block=(uint32_t)(physical-partition->start);
					return 0;
				}
			}
			return EIO;
		}
		start+=extent->length;
	}
	return EIO;
}

int udf_next(optical_node*directory,uint64_t*cursor,optical_entry*entry){
	if(!directory||!cursor||!entry||directory->type!=FILE_FOLDER)return EINVAL;
	uint8_t header[UDF_FID_HEADER];
	while(*cursor<directory->size){
		if(directory->size-*cursor<sizeof(header))return EIO;
		size_t done=0;
		int error=optical_node_read(directory,*cursor,header,sizeof(header),&done);
		if(error)return error;
		if(done!=sizeof(header))return EIO;
		uint16_t implementation=optical_le16(header+36);
		size_t name_length=header[19],length=(sizeof(header)+implementation+name_length+3)&~(size_t)3;
		if(length>directory->size-*cursor)return EIO;
		uint8_t*record=malloc(length);
		if(!record)return ENOMEM;
		error=optical_node_read(directory,*cursor,record,length,&done);
		if(!error&&done!=length)error=EIO;
		if(error){
			free(record);
			return error;
		}
		uint32_t block=0;
		error=identifier_location(directory,*cursor,&block);
		if(!error)error=udf_tag_check(record,length,block,UDF_FILE_IDENTIFIER);
		if(!error&&UDF_TAG_SIZE+optical_le16(((udf_tag*)record)->crc_length)<sizeof(header)+implementation+name_length)error=EIO;
		bool skip=header[18]&(UDF_FID_PARENT|UDF_FID_DELETED);
		if(!error&&!skip){
			if(!name_length)error=EIO;
			else error=udf_decode(record+sizeof(header)+implementation,name_length,entry->name,sizeof(entry->name));
			if(!error&&(!strcmp(entry->name,".")||!strcmp(entry->name,"..")))error=EIO;
			const udf_long_ad*icb=(const udf_long_ad*)(record+20);
			if(!error){
				if((optical_le32(icb->length)>>30)!=UDF_EXTENT_RECORDED)error=EIO;
				else{
					entry->location=udf_location(optical_le32(icb->block),optical_le16(icb->partition));
					entry->type=header[18]&UDF_FID_DIRECTORY?FILE_DT_DIR:FILE_DT_UNKNOWN;
				}
			}
		}
		free(record);
		*cursor+=length;
		if(error)continue;
		if(!skip)return 0;
	}
	return ENOENT;
}
