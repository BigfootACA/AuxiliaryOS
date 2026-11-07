/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"udf.h"

static int extent_offset(optical_super*super,uint16_t partition,uint32_t block,uint32_t length,uint64_t*offset){
	if(!length)return EIO;
	uint64_t last=(uint64_t)block+(length-1)/super->block_size,unused;
	if(last>UINT32_MAX)return EIO;
	int error=udf_partition_offset(super,partition,(uint32_t)last,&unused);
	if(error)return error;
	return udf_partition_offset(super,partition,block,offset);
}

static int allocation(optical_node*node,udf_allocation_type type,uint16_t partition,const uint8_t*data,size_t length){
	optical_super*super=node->super;
	size_t width=type==UDF_AD_SHORT?8:type==UDF_AD_LONG?16:20;
	if(length%width)return EIO;
	uint8_t*continuation=NULL;
	uint64_t visited[UDF_CHAIN_LIMIT];
	unsigned chains=0;
	int error=0;
	for(size_t cursor=0;cursor<length;){
		const uint8_t*descriptor=data+cursor;
		cursor+=width;
		uint32_t encoded=optical_le32(descriptor),bytes=encoded&0x3fffffffU;
		if(!bytes)continue;
		udf_extent_type kind=(udf_extent_type)(encoded>>30);
		uint32_t block=optical_le32(descriptor+(type==UDF_AD_EXTENDED?12:4));
		uint16_t reference=type==UDF_AD_SHORT?partition:optical_le16(descriptor+(type==UDF_AD_EXTENDED?16:8));
		uint64_t offset=0;
		if(kind!=UDF_EXTENT_UNALLOCATED&&(error=extent_offset(super,reference,block,bytes,&offset)))break;
		if(kind==UDF_EXTENT_CONTINUATION){
			uint64_t location=udf_location(block,reference);
			if(chains>=UDF_CHAIN_LIMIT){
				error=ELOOP;
				break;
			}
			for(unsigned i=0;i<chains;i++)if(visited[i]==location)error=ELOOP;
			if(error)break;
			visited[chains++]=location;
			for(size_t i=cursor;i<length;i++)if(data[i])error=EIO;
			if(error)break;
			uint8_t*next=malloc(super->block_size);
			if(!next){
				error=ENOMEM;
				break;
			}
			error=udf_read_descriptor(super,location,next,UDF_ALLOCATION_EXTENT);
			if(!error){
				size_t protected=UDF_TAG_SIZE+optical_le16(((udf_tag*)next)->crc_length);
				if(protected<24||optical_le32(next+20)>protected-24)error=EIO;
			}
			if(error){
				free(next);
				break;
			}
			free(continuation);
			continuation=next;
			data=next+24;
			length=optical_le32(next+20);
			partition=reference;
			if(length%width){
				error=EIO;
				break;
			}
			cursor=0;
			continue;
		}
		uint32_t information=bytes,recorded=kind==UDF_EXTENT_RECORDED?bytes:0;
		if(type==UDF_AD_EXTENDED){
			recorded=optical_le32(descriptor+4);
			information=optical_le32(descriptor+8);
			if(recorded>bytes||recorded>information||(kind!=UDF_EXTENT_RECORDED&&recorded)){
				error=EIO;
				break;
			}
		}
		if(recorded&&(error=optical_node_extent(node,offset,recorded,false)))break;
		if(information>recorded&&(error=optical_node_extent(node,0,information-recorded,true)))break;
	}
	free(continuation);
	return error;
}

typedef enum udf_link_component{
	UDF_LINK_ROOT=1,
	UDF_LINK_VOLUME=2,
	UDF_LINK_PARENT=3,
	UDF_LINK_CURRENT=4,
	UDF_LINK_NAME=5,
}udf_link_component;

static int symlink(optical_node*node){
	if(node->size>FILE_PATH_MAX)return ENAMETOOLONG;
	uint8_t*data=malloc((size_t)node->size?:1);
	char*link=zalloc(FILE_PATH_MAX);
	if(!data||!link){
		free(data);
		free(link);
		return ENOMEM;
	}
	size_t done=0,used=0;
	int error=optical_node_read(node,0,data,(size_t)node->size,&done);
	if(error)goto out;
	for(size_t cursor=0;cursor<done;){
		if(done-cursor<4||data[cursor+1]>done-cursor-4){
			error=EIO;
			goto out;
		}
		udf_link_component kind=(udf_link_component)data[cursor];
		size_t length=data[cursor+1];
		char name[FILE_NAME_MAX];
		if(kind==UDF_LINK_ROOT||kind==UDF_LINK_VOLUME){
			link[0]='/';
			used=1;
			link[used]=0;
			cursor+=4+length;
			continue;
		}
		if(kind==UDF_LINK_PARENT)strcpy(name,"..");
		else if(kind==UDF_LINK_CURRENT)strcpy(name,".");
		else if(kind==UDF_LINK_NAME){
			if((error=udf_decode(data+cursor+4,length,name,sizeof(name))))goto out;
			if(!name[0]){
				error=EIO;
				goto out;
			}
		}else{
			error=EIO;
			goto out;
		}
		if(used&&link[used-1]!='/'){
			if(used>=FILE_PATH_MAX-1){
				error=ENAMETOOLONG;
				goto out;
			}
			link[used++]='/';
		}
		length=strlen(name);
		if(length>=FILE_PATH_MAX-used){
			error=ENAMETOOLONG;
			goto out;
		}
		memcpy(link+used,name,length+1);
		used+=length;
		cursor+=4+data[cursor+1];
	}
	if(!used){
		error=EIO;
		goto out;
	}
	node->link=link;
	node->size=used;
	link=NULL;
out:
	free(data);
	free(link);
	return error;
}

static void timestamp(const udf_timestamp*source,int64_t*seconds,uint64_t*nanoseconds){
	*seconds=udf_time(source);
	*nanoseconds=0;
	if(source->centiseconds<100&&source->hundreds<100&&source->microseconds<100)
		*nanoseconds=(uint64_t)source->centiseconds*10000000+source->hundreds*100000+source->microseconds*1000;
}

int udf_load(optical_super*super,uint64_t location,optical_node**output){
	uint8_t*data=malloc(super->block_size);
	optical_node*node=NULL;
	if(!data)return ENOMEM;
	uint64_t visited[UDF_CHAIN_LIMIT];
	unsigned redirects=0;
	int error;
	for(;;){
		if((error=udf_read_descriptor(super,location,data,0)))goto out;
		udf_descriptor_id kind=(udf_descriptor_id)optical_le16(data);
		if(kind!=UDF_INDIRECT_ENTRY)break;
		if(redirects>=UDF_CHAIN_LIMIT){
			error=ELOOP;
			goto out;
		}
		for(unsigned i=0;i<redirects;i++)if(visited[i]==location){
			error=ELOOP;
			goto out;
		}
		visited[redirects++]=location;
		if(UDF_TAG_SIZE+optical_le16(((udf_tag*)data)->crc_length)<52){
			error=EIO;
			goto out;
		}
		const udf_long_ad*indirect=(const udf_long_ad*)(data+36);
		location=udf_location(optical_le32(indirect->block),optical_le16(indirect->partition));
	}
	udf_descriptor_id kind=(udf_descriptor_id)optical_le16(data);
	bool extended=kind==UDF_EXTENDED_FILE_ENTRY;
	if(kind!=UDF_FILE_ENTRY&&!extended){
		error=EIO;
		goto out;
	}
	size_t header=extended?sizeof(udf_extended_file_entry):sizeof(udf_file_entry);
	size_t protected=UDF_TAG_SIZE+optical_le16(((udf_tag*)data)->crc_length);
	if(protected<header){
		error=EIO;
		goto out;
	}
	const udf_file_entry*entry=(const udf_file_entry*)data;
	const udf_extended_file_entry*large=(const udf_extended_file_entry*)data;
	if(optical_le16(entry->icb.strategy)!=4){
		error=ENOTSUP;
		goto out;
	}
	uint16_t flags=optical_le16(entry->icb.flags);
	udf_allocation_type type=(udf_allocation_type)(flags&7U);
	if(type>UDF_AD_INLINE){
		error=ENOTSUP;
		goto out;
	}
	uint32_t attributes=optical_le32(extended?large->attribute_length:entry->attribute_length);
	uint32_t length=optical_le32(extended?large->allocation_length:entry->allocation_length);
	if(attributes>protected-header||length>protected-header-attributes){
		error=EIO;
		goto out;
	}
	uint64_t size=optical_le64(entry->information_length);
	if(size>INT64_MAX){
		error=EFBIG;
		goto out;
	}
	if(!(node=optical_node_new(super,location))){
		error=ENOMEM;
		goto out;
	}
	udf_file_type file_type=(udf_file_type)entry->icb.type;
	if(file_type==UDF_DIRECTORY)node->type=FILE_FOLDER;
	else if(file_type==UDF_SYMLINK)node->type=FILE_SYMLINK;
	else if(file_type!=UDF_REGULAR){
		error=ENOTSUP;
		goto out;
	}
	uint32_t permissions=optical_le32(entry->permissions);
	uint32_t uid=optical_le32(entry->uid),gid=optical_le32(entry->gid);
	node->uid=uid==UINT32_MAX?OPTICAL_OVERFLOW_ID:(uid_t)uid;
	node->gid=gid==UINT32_MAX?OPTICAL_OVERFLOW_ID:(gid_t)gid;
	node->owner_valid=true;
	mode_t mode=(permissions&7U)|((permissions>>5&7U)<<3)|((permissions>>10&7U)<<6);
	if(flags&0x40)mode|=S_ISUID;
	if(flags&0x80)mode|=S_ISGID;
	if(flags&0x100)mode|=S_ISVTX;
	node->mode=mode|(node->type==FILE_FOLDER?S_IFDIR:node->type==FILE_SYMLINK?S_IFLNK:S_IFREG);
	timestamp(extended?&large->access:&entry->access,&node->times.access,&node->times.access_nsec);
	timestamp(extended?&large->modify:&entry->modify,&node->times.modify,&node->times.modify_nsec);
	timestamp(extended?&large->change:&entry->change,&node->times.change,&node->times.change_nsec);
	node->birth=extended?udf_time(&large->birth):node->times.modify;
	const uint8_t*descriptors=data+header+attributes;
	if(type==UDF_AD_INLINE){
		if(size>length){
			error=EIO;
			goto out;
		}
		if(size){
			node->inline_data=malloc((size_t)size);
			if(!node->inline_data){
				error=ENOMEM;
				goto out;
			}
			memcpy(node->inline_data,descriptors,(size_t)size);
		}
		node->inline_size=(size_t)size;
		node->allocated=super->block_size;
	}else{
		if((error=allocation(node,type,(uint16_t)(location>>32),descriptors,length)))goto out;
		if(node->size<size){
			error=EIO;
			goto out;
		}
		uint64_t blocks=optical_le64(extended?large->recorded_blocks:entry->recorded_blocks);
		if(blocks>super->bytes/super->block_size){
			error=EIO;
			goto out;
		}
		node->allocated=blocks*super->block_size;
	}
	node->size=size;
	if(node->type==FILE_SYMLINK&&(error=symlink(node)))goto out;
	*output=node;
	node=NULL;
	error=0;
out:
	optical_node_put(node);
	free(data);
	return error;
}
