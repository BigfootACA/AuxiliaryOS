/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"iso9660.h"

#define RR_CONTINUATION_LIMIT 64U
#define RR_CONTINUATION_BYTES (1U<<20)

typedef enum susp_signature{
	SUSP_STOP='S'|('T'<<8),
	SUSP_CONTINUE='C'|('E'<<8),
	RR_NAME='N'|('M'<<8),
	RR_PERMISSIONS='P'|('X'<<8),
	RR_DEVICE='P'|('N'<<8),
	RR_LINK='S'|('L'<<8),
	RR_CHILD='C'|('L'<<8),
	RR_RELOCATED='R'|('E'<<8),
	RR_TIME='T'|('F'<<8),
}susp_signature;

typedef enum rr_component_flags{
	RR_COMPONENT_CONTINUE=1,
	RR_COMPONENT_CURRENT=2,
	RR_COMPONENT_PARENT=4,
	RR_COMPONENT_ROOT=8,
	RR_COMPONENT_VOLUME=16,
	RR_COMPONENT_HOST=32,
	RR_TIME_LONG=128,
}rr_component_flags;

typedef struct rr_parser{
	optical_super*super;
	iso_rock_ridge*result;
	size_t name_length;
	size_t link_length;
	bool component_continues;
	unsigned continuations;
	uint64_t continuation_bytes;
	uint64_t visited[ISO_SUSP_DEPTH];
}rr_parser;

static int append_text(char*target,size_t capacity,size_t*length,const uint8_t*text,size_t count){
	if(*length>=capacity||count>=capacity-*length)return ENAMETOOLONG;
	for(size_t i=0;i<count;i++)if(!text[i])return EIO;
	memcpy(target+*length,text,count);
	*length+=count;
	target[*length]=0;
	return 0;
}

static int link_component(rr_parser*parser,uint8_t flags,const uint8_t*text,size_t size){
	iso_rock_ridge*rock=parser->result;
	if(flags&RR_COMPONENT_HOST)return ENOTSUP;
	if(flags&(RR_COMPONENT_ROOT|RR_COMPONENT_VOLUME)){
		rock->link[0]='/';
		rock->link[1]=0;
		parser->link_length=1;
		parser->component_continues=false;
		return 0;
	}
	if(flags&RR_COMPONENT_CURRENT)text=(const uint8_t*)".",size=1;
	else if(flags&RR_COMPONENT_PARENT)text=(const uint8_t*)"..",size=2;
	else for(size_t i=0;i<size;i++)if(text[i]=='/')return EIO;
	int error;
	if(parser->link_length&&!parser->component_continues&&rock->link[parser->link_length-1]!='/'){
		if((error=append_text(rock->link,sizeof(rock->link),&parser->link_length,(const uint8_t*)"/",1)))return error;
	}
	error=append_text(rock->link,sizeof(rock->link),&parser->link_length,text,size);
	parser->component_continues=flags&RR_COMPONENT_CONTINUE;
	return error;
}

static unsigned decimal(const uint8_t*text,unsigned count){
	unsigned value=0;
	for(unsigned i=0;i<count;i++){
		if(text[i]<'0'||text[i]>'9')return UINT_MAX;
		value=value*10+text[i]-'0';
	}
	return value;
}

static int64_t long_time(const uint8_t*text){
	int zone=(int8_t)text[16];
	if(zone<-48||zone>52)zone=0;
	return optical_time(decimal(text,4),decimal(text+4,2),decimal(text+6,2),decimal(text+8,2),decimal(text+10,2),decimal(text+12,2),zone*15);
}

static int times(rr_parser*parser,const uint8_t*entry,size_t size){
	if(size<5)return EIO;
	uint8_t flags=entry[4];
	size_t unit=flags&RR_TIME_LONG?17:7,offset=5;
	for(unsigned index=0;index<7;index++){
		if(!(flags&(1U<<index)))continue;
		if(unit>size-offset)return EIO;
		int64_t value=flags&RR_TIME_LONG?long_time(entry+offset):iso_timestamp(entry+offset);
		switch(index){
			case 0:parser->result->birth=value;break;
			case 1:parser->result->times.modify=value;break;
			case 2:parser->result->times.access=value;break;
			case 3:parser->result->times.change=value;break;
			default:break;
		}
		offset+=unit;
	}
	parser->result->times_valid=true;
	return 0;
}

static int scan(rr_parser*parser,const uint8_t*data,size_t size,unsigned depth){
	if(depth>=ISO_SUSP_DEPTH)return ELOOP;
	for(size_t cursor=0;size-cursor>=4;){
		const uint8_t*entry=data+cursor;
		size_t length=entry[2];
		if(!entry[0]&&!entry[1])return 0;
		if(length<4||length>size-cursor)return EIO;
		if(entry[3]!=1){
			cursor+=length;
			continue;
		}
		susp_signature signature=(susp_signature)optical_le16(entry);
		iso_rock_ridge*rock=parser->result;
		int error=0;
		switch(signature){
			case SUSP_STOP:return 0;
			case SUSP_CONTINUE:{
				if(length<28)return EIO;
				uint64_t block=optical_le32(entry+4),offset=optical_le32(entry+12),count=optical_le32(entry+20);
				if(block>=parser->super->blocks||offset>parser->super->block_size-4U||!count||
					count>ISO_CONTINUATION_LIMIT||count>parser->super->block_size-offset)return EIO;
				uint64_t location;

				if(iso_block_offset(parser->super,block,&location))return EIO;
				if(offset>UINT64_MAX-location)return EIO;
				location+=offset;
				for(unsigned i=0;i<depth;i++)if(parser->visited[i]==location)return ELOOP;
				if(depth>=ISO_SUSP_DEPTH)return ELOOP;
				if(parser->continuations>=RR_CONTINUATION_LIMIT||
					count>RR_CONTINUATION_BYTES-parser->continuation_bytes)return ELOOP;
				parser->continuations++;
				parser->continuation_bytes+=count;
				parser->visited[depth]=location;
				uint8_t*continuation=malloc((size_t)count);
				if(!continuation)return ENOMEM;
				error=optical_read(parser->super,location,continuation,(size_t)count);
				if(!error)error=scan(parser,continuation,(size_t)count,depth+1);
				free(continuation);
				break;
			}
			case RR_NAME:
				if(length<5)return EIO;
				if(entry[4]&(RR_COMPONENT_CURRENT|RR_COMPONENT_PARENT))break;
				for(size_t i=5;i<length;i++)if(entry[i]=='/')return EIO;
				error=append_text(rock->name,sizeof(rock->name),&parser->name_length,entry+5,length-5);
				rock->named=parser->name_length!=0;
				break;
			case RR_PERMISSIONS:
				if(length<36)return EIO;
				rock->mode=optical_le32(entry+4);
				rock->uid=optical_le32(entry+20);
				rock->gid=optical_le32(entry+28);
				rock->owner_valid=true;
				rock->mode_valid=true;
				break;
			case RR_DEVICE:{
				if(length<20)return EIO;
				uint32_t high=optical_le32(entry+4),low=optical_le32(entry+12);
				if((low&~0xffU)&&!high){
					if((low>>8)>0xfff)return EIO;
					rock->rdev=makedev(low>>8,low&0xff);
				}else{
					if(high>0xfff||low>0xfffff)return EIO;
					rock->rdev=makedev(high,low);
				}
				rock->device_valid=true;
				break;
			}
			case RR_LINK:
				if(length<5)return EIO;
				for(size_t offset=5;offset<length;){
					if(length-offset<2||entry[offset+1]>length-offset-2)return EIO;
					size_t count=entry[offset+1];
					error=link_component(parser,entry[offset],entry+offset+2,count);
					if(error)break;
					offset+=2+count;
				}
				rock->linked=parser->link_length!=0;
				break;
			case RR_CHILD:
				if(length<12)return EIO;
				rock->child=optical_le32(entry+4),rock->child_valid=true;
				break;
			case RR_RELOCATED:rock->relocated=true;break;
			case RR_TIME:error=times(parser,entry,length);break;
			default:break;
		}
		if(error)return error;
		cursor+=length;
	}
	return 0;
}

int iso_rock_parse(optical_super*super,const iso_record*record,iso_rock_ridge*result){
	iso_volume*volume=super->private;
	size_t offset=ISO_RECORD_HEADER+record->name_length+!(record->name_length&1U);
	if(offset>record->length||volume->susp_skip>record->length-offset)return 0;
	offset+=volume->susp_skip;
	rr_parser parser={.super=super,.result=result};
	return scan(&parser,(const uint8_t*)record+offset,record->length-offset,0);
}
