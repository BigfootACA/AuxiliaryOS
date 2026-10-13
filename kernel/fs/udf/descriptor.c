/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"udf.h"

int udf_tag_check(const void*data,size_t length,uint32_t location,udf_descriptor_id expected){
	if(!data||length<UDF_TAG_SIZE)return EIO;
	const udf_tag*tag=data;
	if(expected&&optical_le16(tag->identifier)!=(uint16_t)expected)return EIO;
	uint16_t version=optical_le16(tag->version);
	if(version!=2&&version!=3)return EIO;
	if(optical_le32(tag->location)!=location)return EIO;
	const uint8_t*bytes=data;
	uint8_t checksum=0;
	for(size_t i=0;i<UDF_TAG_SIZE;i++)if(i!=offsetof(udf_tag,checksum))checksum+=bytes[i];
	if(checksum!=tag->checksum)return EIO;
	size_t protected=optical_le16(tag->crc_length);
	if(protected>length-UDF_TAG_SIZE)return EIO;
	uint16_t crc=0;
	for(size_t i=0;i<protected;i++){
		crc^=(uint16_t)bytes[UDF_TAG_SIZE+i]<<8;
		for(unsigned bit=0;bit<8;bit++)crc=(uint16_t)((crc<<1)^((crc&0x8000)?0x1021:0));
	}
	return crc==optical_le16(tag->crc)?0:EIO;
}

int udf_decode(const uint8_t*data,size_t length,char*text,size_t capacity){
	if(!text||!capacity||(!data&&length))return EINVAL;
	text[0]=0;
	if(!length)return 0;
	unsigned width=data[0];
	if(width!=8&&width!=16)return EILSEQ;
	if(width==16&&!(length&1U))return EILSEQ;
	size_t used=0;
	for(size_t cursor=1;cursor<length;){
		uint32_t codepoint=data[cursor++];
		if(width==16){
			codepoint=(codepoint<<8)|data[cursor++];
			if(codepoint>=0xd800&&codepoint<=0xdbff){
				if(length-cursor<2)return EILSEQ;
				uint32_t low=((uint32_t)data[cursor]<<8)|data[cursor+1];
				if(low<0xdc00||low>0xdfff)return EILSEQ;
				cursor+=2;
				codepoint=0x10000+((codepoint-0xd800)<<10)+(low-0xdc00);
			}
		}
		if(codepoint=='/')return EIO;
		int error=optical_utf8(codepoint,text,capacity,&used);
		if(error)return error;
	}
	return 0;
}

int64_t udf_time(const udf_timestamp*time){
	unsigned encoded=optical_le16(time->type);
	int zone=(int)(encoded&0xfff);
	if(zone&0x800)zone-=0x1000;
	if((encoded>>12)!=1||zone==-2047||zone<-1440||zone>1440)zone=0;
	return optical_time(optical_le16(time->year),time->month,time->day,time->hour,time->minute,time->second,zone);
}

int udf_partition_offset(optical_super*super,uint16_t partition,uint32_t block,uint64_t*offset){
	udf_volume*volume=super->private;
	if(!offset||partition>=volume->map_count)return EIO;
	uint16_t number=volume->maps[partition].partition;
	for(size_t i=0;i<volume->partition_count;i++){
		udf_partition*entry=&volume->partitions[i];
		if(entry->number!=number)continue;
		if(block>=entry->blocks)return EIO;
		uint64_t absolute=(uint64_t)entry->start+block;
		if(absolute>=super->blocks)return EIO;
		*offset=absolute*super->block_size;
		return 0;
	}
	return EIO;
}

int udf_read_descriptor(optical_super*super,uint64_t location,void*data,udf_descriptor_id expected){
	uint64_t offset;
	int error=udf_partition_offset(super,(uint16_t)(location>>32),(uint32_t)location,&offset);
	if(error)return error;
	if((error=optical_read(super,offset,data,super->block_size)))return error;
	return udf_tag_check(data,super->block_size,(uint32_t)location,expected);
}
