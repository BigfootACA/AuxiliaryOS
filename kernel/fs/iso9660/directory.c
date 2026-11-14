/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"iso9660.h"
#include<ctype.h>

static bool iso_mode_type(mode_t mode,file_type*type){
	switch(mode&S_IFMT){
		case S_IFREG:*type=FILE_NORMAL;return true;
		case S_IFDIR:*type=FILE_FOLDER;return true;
		case S_IFLNK:*type=FILE_SYMLINK;return true;
		case S_IFCHR:*type=FILE_CHAR;return true;
		case S_IFBLK:*type=FILE_BLOCK;return true;
		case S_IFIFO:*type=FILE_PIPE;return true;
		case S_IFSOCK:*type=FILE_SOCKET;return true;
		default:return false;
	}
}

static int record_valid(optical_super*super,const iso_record*record,uint64_t location){
	if(record->length<ISO_RECORD_MINIMUM||!record->name_length||record->name_length>record->length-ISO_RECORD_HEADER)return EIO;
	if(record->length>super->block_size-location%super->block_size)return EIO;
	if(record->unit||record->gap)return ENOTSUP;
	return 0;
}

static int extent_valid(optical_super*super,uint64_t block,uint32_t size){
	if(block>super->blocks||size>(super->blocks-block)*super->block_size)return EIO;
	return 0;
}

int iso_record_read(optical_super*super,uint64_t location,uint8_t raw[ISO_RECORD_MAXIMUM]){
	int error=optical_read(super,location,raw,1);
	if(error)return error;
	if(raw[0]<ISO_RECORD_MINIMUM)return EIO;
	if((error=optical_read(super,location,raw,raw[0])))return error;
	return record_valid(super,(const iso_record*)raw,location);
}

int iso_name(optical_super*super,const iso_record*record,char*name,size_t capacity){
	iso_volume*volume=super->private;
	size_t length=0;
	if(!capacity)return EINVAL;
	name[0]=0;
	if(volume->joliet){
		if(record->name_length&1U)return EILSEQ;
		uint16_t units[ISO_RECORD_MAXIMUM/2];
		size_t count=record->name_length/2;
		for(size_t i=0;i<count;i++)
			units[i]=((uint16_t)record->name[i*2]<<8)|record->name[i*2+1];
		int error=optical_utf16_to_utf8(units,count,name,capacity,&length);
		if(error)return error;
		if(memchr(name,'/',length))return EIO;
	}else{
		if(record->name_length>=capacity)return ENAMETOOLONG;
		for(size_t i=0;i<record->name_length;i++){
			uint8_t unit=record->name[i];
			if(!unit||unit=='/')return EIO;
			name[length++]=(char)tolower(unit);
		}
		name[length]=0;
	}
	char*version=strrchr(name,';');
	if(version){
		bool numeric=version[1]!=0;
		for(char*p=version+1;*p;p++)if(*p<'0'||*p>'9')numeric=false;
		if(numeric)length=(size_t)(version-name),name[length]=0;
	}
	if(length&&name[length-1]=='.')name[--length]=0;
	return length?0:EIO;
}

static int directory_record(optical_node*directory,uint64_t*cursor,uint8_t raw[ISO_RECORD_MAXIMUM],uint64_t*location){
	optical_super*super=directory->super;
	while(*cursor<directory->size){
		size_t done=0;
		int error=optical_node_read(directory,*cursor,raw,1,&done);
		if(error)return error;
		if(done!=1)return EIO;
		if(!raw[0]){
			uint64_t advance=super->block_size-*cursor%super->block_size;
			*cursor+=MIN(advance,directory->size-*cursor);
			continue;
		}
		if(raw[0]>directory->size-*cursor)return EIO;
		if((error=optical_node_read(directory,*cursor,raw,raw[0],&done)))return error;
		if(done!=raw[0])return EIO;
		uint64_t start=0;
		for(size_t i=0;i<directory->extent_count;i++){
			optical_extent*extent=&directory->extents[i];
			if(*cursor>=start&&*cursor-start<extent->length){
				if(extent->hole||raw[0]>extent->length-(*cursor-start))return EIO;
				*location=extent->offset+(*cursor-start);
				return record_valid(super,(const iso_record*)raw,*location);
			}
			start+=extent->length;
		}
		return EIO;
	}
	return ENOENT;
}

int iso_next(optical_node*directory,uint64_t*cursor,optical_entry*entry){
	uint8_t raw[ISO_RECORD_MAXIMUM],previous[ISO_RECORD_MAXIMUM];
	iso_volume*volume=directory->super->private;
	for(;;){
		uint64_t location=0;
		int error=directory_record(directory,cursor,raw,&location);
		if(error)return error;
		iso_record*record=(iso_record*)raw;
		*cursor+=record->length;
		memcpy(previous,raw,record->length);
		unsigned parts=0;
		while(record->flags&ISO_RECORD_MULTI_EXTENT){
			if(++parts>ISO_CONTINUATION_LIMIT)return ELOOP;
			uint64_t next_location;
			if((error=directory_record(directory,cursor,raw,&next_location)))return error==ENOENT?EIO:error;
			const iso_record*first=(const iso_record*)previous;
			if(record->name_length!=first->name_length||memcmp(record->name,first->name,first->name_length))return EIO;
			*cursor+=record->length;
		}
		record=(iso_record*)previous;
		if(record->name_length==1&&record->name[0]<2)continue;
		if(record->flags&ISO_RECORD_ASSOCIATED)continue;
		entry->location=location;
		entry->type=record->flags&ISO_RECORD_DIRECTORY?FILE_DT_DIR:FILE_DT_REG;
		if(volume->rock_ridge){
			iso_rock_ridge rock={0};
			if((error=iso_rock_parse(directory->super,record,&rock)))return error;
			if(rock.relocated)continue;
			if(rock.mode_valid){
				file_type type;
				entry->type=iso_mode_type(rock.mode,&type)?file_type_to_dtype(type):FILE_DT_UNKNOWN;
			}
			if(rock.linked)entry->type=FILE_DT_LNK;
			if(rock.named){
				if(!strcmp(rock.name,".")||!strcmp(rock.name,".."))continue;
				strlcpy(entry->name,rock.name,sizeof(entry->name));
				return 0;
			}
		}
		error=iso_name(directory->super,record,entry->name,sizeof(entry->name));
		if(error)continue;
		return 0;
	}
}

int iso_load(optical_super*super,uint64_t location,optical_node**output){
	uint8_t raw[ISO_RECORD_MAXIMUM],first[ISO_RECORD_MAXIMUM];
	int error=iso_record_read(super,location,raw);
	if(error)return error;
	iso_record*record=(iso_record*)raw;
	memcpy(first,raw,record->length);
	optical_node*node=optical_node_new(super,location);
	if(!node)return ENOMEM;
	bool directory=record->flags&ISO_RECORD_DIRECTORY;
	node->type=directory?FILE_FOLDER:FILE_NORMAL;
	node->mode=directory?S_IFDIR|0555:S_IFREG|0444;
	node->times.access=node->times.modify=node->times.change=iso_timestamp(record->timestamp);
	node->birth=node->times.modify;
	unsigned parts=0;
	for(;;){
		if(++parts>ISO_CONTINUATION_LIMIT){
			error=ELOOP;
			goto fail;
		}
		uint64_t block=(uint64_t)optical_le32(record->extent)+record->attributes;
		uint64_t size=optical_le32(record->size);
		if((error=extent_valid(super,block,(uint32_t)size)))goto fail;
		if((error=optical_node_extent(node,block*super->block_size,size,false)))goto fail;
		if(!(record->flags&ISO_RECORD_MULTI_EXTENT))break;
		location+=record->length;
		uint8_t length;
		if((error=optical_read(super,location,&length,1)))goto fail;
		if(!length)location+=super->block_size-location%super->block_size;
		if((error=iso_record_read(super,location,raw)))goto fail;
		const iso_record*initial=(const iso_record*)first;
		if(record->name_length!=initial->name_length||memcmp(record->name,initial->name,initial->name_length)){
			error=EIO;
			goto fail;
		}
	}
	iso_volume*volume=super->private;
	if(volume->rock_ridge){
		iso_rock_ridge rock={.times=node->times,.birth=node->birth};
		if((error=iso_rock_parse(super,(const iso_record*)first,&rock)))goto fail;
		if(rock.child){
			if(rock.child>=super->blocks){
				error=EIO;
				goto fail;
			}
			uint8_t child[ISO_RECORD_MAXIMUM];
			if((error=iso_record_read(super,rock.child*super->block_size,child)))goto fail;
			const iso_record*relocated=(const iso_record*)child;
			if(!(relocated->flags&ISO_RECORD_DIRECTORY)||relocated->flags&ISO_RECORD_MULTI_EXTENT){
				error=EIO;
				goto fail;
			}
			free(node->extents);
			node->extents=NULL;
			node->extent_count=node->extent_capacity=0;
			node->size=node->allocated=0;
			uint64_t block=(uint64_t)optical_le32(relocated->extent)+relocated->attributes;
			uint32_t size=optical_le32(relocated->size);
			if((error=extent_valid(super,block,size)))goto fail;
			if((error=optical_node_extent(node,block*super->block_size,size,false)))goto fail;
		}
		if(rock.mode_valid){
			node->mode=rock.mode;
			iso_mode_type(rock.mode,&node->type);
		}
		if(rock.owner_valid){
			node->uid=rock.uid==UINT32_MAX?OPTICAL_OVERFLOW_ID:(uid_t)rock.uid;
			node->gid=rock.gid==UINT32_MAX?OPTICAL_OVERFLOW_ID:(gid_t)rock.gid;
			node->owner_valid=true;
		}
		if(rock.times_valid)node->times=rock.times,node->birth=rock.birth;
		if(rock.linked){
			if(!(node->link=strdup(rock.link))){
				error=ENOMEM;
				goto fail;
			}
			node->type=FILE_SYMLINK;
			node->mode=(node->mode&07777)|S_IFLNK;
			node->size=strlen(node->link);
		}
		if(node->type==FILE_CHAR||node->type==FILE_BLOCK){
			if(!rock.device_valid){
				error=EIO;
				goto fail;
			}
			node->rdev=rock.rdev;
		}
	}
	if(node->allocated>UINT64_MAX-(super->block_size-1)){
		error=EOVERFLOW;
		goto fail;
	}
	node->allocated=(node->allocated+super->block_size-1)/super->block_size*super->block_size;
	*output=node;
	return 0;
fail:
	optical_node_put(node);
	return error;
}
