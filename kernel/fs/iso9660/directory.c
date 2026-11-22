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

static int record_length_valid(optical_super*super,uint8_t length,uint64_t location){
	if(length<ISO_RECORD_MINIMUM||!super->block_size)return EIO;
	if(length>super->block_size-location%super->block_size)return EIO;
	return 0;
}

static int record_valid(optical_super*super,const iso_record*record,uint64_t location){
	if(record_length_valid(super,record->length,location))return EIO;
	if(!record->name_length||record->name_length>record->length-ISO_RECORD_HEADER)return EIO;
	if(record->unit||record->gap)return ENOTSUP;
	return 0;
}

static int extent_valid(optical_super*super,uint64_t block,uint32_t size){
	if(block>super->blocks||size>(super->blocks-block)*super->block_size)return EIO;
	return 0;
}

int iso_block_offset(optical_super *super, uint64_t block, uint64_t *offset)
{
	if (!super || !offset || !super->block_size ||
	    block > UINT64_MAX / super->block_size)
		return EIO;
	*offset = block * super->block_size;
	return 0;
}

int iso_record_read(optical_super*super,uint64_t location,uint8_t raw[ISO_RECORD_MAXIMUM]){
	int error=optical_read(super,location,raw,1);
	if(error)return error;
	uint8_t length=raw[0];
	if((error=record_length_valid(super,length,location)))return error;
	if((error=optical_read(super,location,raw,length)))return error;
	if(raw[0]!=length)return EIO;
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

static int directory_map(optical_node*directory,uint64_t cursor,optical_extent**result,
	uint64_t*inside,uint64_t*location
){
	uint64_t start=0;
	if(cursor>=directory->size)return ENOENT;
	for(size_t i=0;i<directory->extent_count;i++){
		optical_extent*extent=&directory->extents[i];
		if(cursor>=start&&cursor-start<extent->length){
			*inside=cursor-start;
			if(extent->offset>UINT64_MAX-*inside)return EIO;
			*location=extent->hole?0:extent->offset+*inside;
			*result=extent;
			return 0;
		}
		if(start>UINT64_MAX-extent->length)return EIO;
		start+=extent->length;
	}
	return EIO;
}

static int directory_record(optical_node*directory,uint64_t*cursor,
	uint8_t raw[ISO_RECORD_MAXIMUM],uint64_t*location
){
	optical_super*super=directory->super;
	while(*cursor<directory->size){
		optical_extent*extent;
		uint64_t inside;
		int error=directory_map(directory,*cursor,&extent,&inside,location);
		if(error)return error;
		size_t done=0;
		error=optical_node_read(directory,*cursor,raw,1,&done);
		if(error)return error;
		if(done!=1)return EIO;
		if(!raw[0]){
			uint64_t advance=super->block_size-*cursor%super->block_size;
			*cursor+=MIN(advance,directory->size-*cursor);
			continue;
		}
		uint8_t length=raw[0];
		if(extent->hole||length>extent->length-inside)return EIO;
		if(length>directory->size-*cursor)return EIO;
		if((error=record_length_valid(super,length,*location)))return error;
		if((error=optical_node_read(directory,*cursor,raw,length,&done)))return error;
		if(done!=length||raw[0]!=length)return EIO;
		return record_valid(super,(const iso_record*)raw,*location);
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
		unsigned parts=1;
		while(record->flags&ISO_RECORD_MULTI_EXTENT){
			if(parts>=ISO_MULTI_EXTENT_LIMIT)return ELOOP;
			uint64_t next_location;
			if((error=directory_record(directory,cursor,raw,&next_location)))return error==ENOENT?EIO:error;
			const iso_record*first=(const iso_record*)previous;
			if(record->name_length!=first->name_length||memcmp(record->name,first->name,first->name_length)||
				((record->flags^first->flags)&ISO_RECORD_DIRECTORY))return EIO;
			parts++;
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

static int directory_cursor_for_location(optical_node*directory,uint64_t location,uint64_t*cursor){
	uint64_t start=0;
	bool found=false;
	for(size_t i=0;i<directory->extent_count;i++){
		optical_extent*extent=&directory->extents[i];
		if(!extent->hole&&location>=extent->offset&&location-extent->offset<extent->length){
			uint64_t inside=location-extent->offset;
			if(start>UINT64_MAX-inside||found)return EIO;
			*cursor=start+inside;
			found=true;
		}
		if(start>UINT64_MAX-extent->length)return EIO;
		start+=extent->length;
	}
	return found&&*cursor<directory->size?0:EIO;
}

static int root_continuation(optical_super*super,uint64_t base,uint64_t*location,
	uint8_t raw[ISO_RECORD_MAXIMUM]
){
	if(*location>UINT64_MAX-((iso_record*)raw)->length)return EIO;
	uint64_t next=*location+((iso_record*)raw)->length;
	if(next<base||next-base>=super->block_size)return EIO;
	uint8_t length;
	int error=optical_read(super,next,&length,1);
	if(error)return error;
	if(!length){
		uint64_t advance=super->block_size-next%super->block_size;
		if(next>UINT64_MAX-advance)return EIO;
		next+=advance;
		if(next<base||next-base>=super->block_size)return EIO;
	}
	if((error=iso_record_read(super,next,raw)))return error;
	*location=next;
	return 0;
}

static int iso_load_bounded(optical_super*super,optical_node*parent,
	uint64_t location,optical_node**output
){
	uint8_t raw[ISO_RECORD_MAXIMUM],first[ISO_RECORD_MAXIMUM];
	if(!super||!output||!super->block_size)return EINVAL;
	*output=NULL;
	uint64_t cursor=0,base=location-location%super->block_size;
	int error;
	if(parent){
		if(parent->super!=super)return EINVAL;
		if((error=directory_cursor_for_location(parent,location,&cursor)))return error;
		uint64_t initial=0;
		if((error=directory_record(parent,&cursor,raw,&initial)))return error;
		if(initial!=location)return EIO;
	}else if((error=iso_record_read(super,location,raw)))return error;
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
		if(++parts>ISO_MULTI_EXTENT_LIMIT){
			error=ELOOP;
			goto fail;
		}
		uint64_t block=(uint64_t)optical_le32(record->extent)+record->attributes;
		uint64_t size=optical_le32(record->size);
		uint64_t offset;
		if((error=extent_valid(super,block,(uint32_t)size)))goto fail;
		error = iso_block_offset(super, block, &offset);
		if (error)
			goto fail;
		error = optical_node_extent(node, offset, size, false);
		if (error)
			goto fail;
		if(!(record->flags&ISO_RECORD_MULTI_EXTENT))break;
		if(parent){
			if(cursor>UINT64_MAX-record->length){
				error=EIO;
				goto fail;
			}
			cursor+=record->length;
			if((error=directory_record(parent,&cursor,raw,&location))){
				if(error==ENOENT)error=EIO;
				goto fail;
			}
		}else if((error=root_continuation(super,base,&location,raw)))goto fail;
		const iso_record*initial=(const iso_record*)first;
		record=(iso_record*)raw;
		if(record->name_length!=initial->name_length||memcmp(record->name,initial->name,initial->name_length)||
			((record->flags^initial->flags)&ISO_RECORD_DIRECTORY)){
			error=EIO;
			goto fail;
		}
	}
	iso_volume*volume=super->private;
	if(volume->rock_ridge){
		iso_rock_ridge rock={.times=node->times,.birth=node->birth};
		uint64_t offset;
		if((error=iso_rock_parse(super,(const iso_record*)first,&rock)))goto fail;
		if(rock.child_valid){
			if(!rock.child||rock.child>=super->blocks){
				error=EIO;
				goto fail;
			}
			uint8_t child[ISO_RECORD_MAXIMUM];
			error = iso_block_offset(super, rock.child, &offset);
			if (error)
				goto fail;
			error = iso_record_read(super, offset, child);
			if (error)
				goto fail;
			const iso_record*relocated=(const iso_record*)child;
			if(!(relocated->flags&ISO_RECORD_DIRECTORY)||relocated->flags&ISO_RECORD_MULTI_EXTENT){
				error=EIO;
				goto fail;
			}
			free(node->extents);
			node->extents=NULL;
			node->extent_count=node->extent_capacity=0;
			node->size=node->allocated=0;
			node->type=FILE_FOLDER;
			node->mode=S_IFDIR|0555;
			uint64_t block=(uint64_t)optical_le32(relocated->extent)+relocated->attributes;
			uint32_t size=optical_le32(relocated->size);
			if((error=extent_valid(super,block,size)))goto fail;
			error = iso_block_offset(super, block, &offset);
			if (error)
				goto fail;
			error = optical_node_extent(node, offset, size, false);
			if (error)
				goto fail;
		}
		if(rock.mode_valid){
			node->mode=rock.mode;
			if(!iso_mode_type(rock.mode,&node->type)){
				error=EIO;
				goto fail;
			}
		}
		if(rock.owner_valid){
			node->uid=rock.uid==UINT32_MAX?OPTICAL_OVERFLOW_ID:(uid_t)rock.uid;
			node->gid=rock.gid==UINT32_MAX?OPTICAL_OVERFLOW_ID:(gid_t)rock.gid;
			node->owner_valid=true;
		}
		if(rock.times_valid)node->times=rock.times,node->birth=rock.birth;
		if(rock.linked){
			if(node->type!=FILE_SYMLINK){
				error=EIO;
				goto fail;
			}
			if(!(node->link=strdup(rock.link))){
				error=ENOMEM;
				goto fail;
			}
			node->type=FILE_SYMLINK;
			node->mode=(node->mode&07777)|S_IFLNK;
			node->size=strlen(node->link);
		}else if(node->type==FILE_SYMLINK){
			error=EIO;
			goto fail;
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

int iso_load(optical_super*super,uint64_t location,optical_node**output){
	return iso_load_bounded(super,NULL,location,output);
}

int iso_load_entry(optical_node*directory,uint64_t location,optical_node**output){
	if(!directory||!output)return EINVAL;
	return iso_load_bounded(directory->super,directory,location,output);
}
