/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"udf.h"

static int add_partition(optical_super*super,const uint8_t*descriptor){
	udf_volume*volume=super->private;
	udf_partition candidate={
		.number=optical_le16(descriptor+UDF_PARTITION_NUMBER),
		.sequence=optical_le32(descriptor+UDF_TAG_SIZE),
		.start=optical_le32(descriptor+UDF_PARTITION_START),
		.blocks=optical_le32(descriptor+UDF_PARTITION_LENGTH),
	};
	if(!candidate.blocks||candidate.start>super->blocks||candidate.blocks>super->blocks-candidate.start)return EIO;
	for(size_t i=0;i<volume->partition_count;i++)if(volume->partitions[i].number==candidate.number){
		if(candidate.sequence>=volume->partitions[i].sequence)volume->partitions[i]=candidate;
		return 0;
	}
	if(volume->partition_count>=UDF_SEQUENCE_LIMIT)return E2BIG;
	udf_partition*partitions=realloc(volume->partitions,(volume->partition_count+1)*sizeof(*partitions));
	if(!partitions)return ENOMEM;
	volume->partitions=partitions;
	volume->partitions[volume->partition_count++]=candidate;
	return 0;
}

static int maps(optical_super*super,const uint8_t*descriptor,size_t protected){
	udf_volume*volume=super->private;
	uint32_t length=optical_le32(descriptor+UDF_LOGICAL_MAP_LENGTH),count=optical_le32(descriptor+UDF_LOGICAL_MAP_COUNT);
	if(protected<UDF_LOGICAL_MAPS||length>protected-UDF_LOGICAL_MAPS||!count||count>length/6)return EIO;
	udf_map*result=calloc(count,sizeof(*result));
	if(!result)return ENOMEM;
	size_t cursor=0;
	int error=0;
	for(uint32_t i=0;i<count;i++){
		const uint8_t*map=descriptor+UDF_LOGICAL_MAPS+cursor;
		if(length-cursor<2||map[1]<2||map[1]>length-cursor){
			error=EIO;
			break;
		}
		/* Physical maps are used by UDF1.02/1.50 mastered ISO media. */
		if(map[0]!=1){
			error=ENOTSUP;
			break;
		}
		if(map[1]!=6||optical_le16(map+2)!=1){
			error=ENOTSUP;
			break;
		}
		result[i].partition=optical_le16(map+4);
		cursor+=map[1];
	}
	if(!error&&cursor!=length)error=EIO;
	if(error){
		free(result);
		return error;
	}
	free(volume->maps);
	volume->maps=result;
	volume->map_count=count;
	return 0;
}

static int sequence(optical_super*super,uint32_t start,uint32_t bytes){
	if(!bytes||bytes%super->block_size||start>=super->blocks||bytes/super->block_size>super->blocks-start)return EIO;
	uint32_t count=bytes/super->block_size;
	if(count>UDF_SEQUENCE_LIMIT)return E2BIG;
	uint8_t*descriptor=malloc(super->block_size),*logical=malloc(super->block_size);
	if(!descriptor||!logical){
		free(descriptor);
		free(logical);
		return ENOMEM;
	}
	uint32_t logical_sequence=0;
	bool found=false,terminated=false;
	int error=0;
	for(uint32_t i=0;i<count;i++){
		uint32_t block=start+i;
		if((error=optical_read(super,(uint64_t)block*super->block_size,descriptor,super->block_size)))break;
		if((error=udf_tag_check(descriptor,super->block_size,block,0)))break;
		udf_descriptor_id kind=(udf_descriptor_id)optical_le16(descriptor);
		size_t protected=UDF_TAG_SIZE+optical_le16(((udf_tag*)descriptor)->crc_length);
		if(kind==UDF_TERMINATOR){
			terminated=true;
			break;
		}
		if(kind==UDF_PARTITION){
			if(protected<UDF_PARTITION_LENGTH+4){
				error=EIO;
				break;
			}
			if((error=add_partition(super,descriptor)))break;
		}else if(kind==UDF_LOGICAL_VOLUME){
			if(protected<UDF_LOGICAL_MAPS){
				error=EIO;
				break;
			}
			uint32_t current=optical_le32(descriptor+UDF_TAG_SIZE);
			if(!found||current>=logical_sequence){
				memcpy(logical,descriptor,super->block_size);
				logical_sequence=current;
				found=true;
			}
		}else if(kind==UDF_VOLUME_POINTER){
			error=ENOTSUP;
			break;
		}
	}
	if(!error&&(!found||!terminated))error=EIO;
	if(!error&&optical_le32(logical+UDF_LOGICAL_BLOCK_SIZE)!=super->block_size)error=ENOTSUP;
	if(!error)error=maps(super,logical,UDF_TAG_SIZE+optical_le16(((udf_tag*)logical)->crc_length));
	if(!error){
		const uint8_t*label=logical+UDF_LOGICAL_LABEL;
		size_t length=label[127];
		if(length>127)error=EIO;
		else error=udf_decode(label,length,super->label,sizeof(super->label));
	}
	if(!error){
		const udf_long_ad*contents=(const udf_long_ad*)(logical+UDF_LOGICAL_CONTENTS);
		uint32_t block=optical_le32(contents->block);
		uint64_t location=udf_location(block,optical_le16(contents->partition));
		error=udf_read_descriptor(super,location,descriptor,UDF_FILE_SET);
		if(!error&&optical_le16(((udf_tag*)descriptor)->crc_length)+UDF_TAG_SIZE<UDF_FILE_SET_ROOT+sizeof(udf_long_ad))error=EIO;
		if(!error){
			const udf_long_ad*root=(const udf_long_ad*)(descriptor+UDF_FILE_SET_ROOT);
			location=udf_location(optical_le32(root->block),optical_le16(root->partition));
			error=udf_load(super,location,&super->root);
			if(!error)super->root->ino=1;
		}
	}
	free(descriptor);
	free(logical);
	return error;
}

static int udf_probe(optical_super*super){
	uint8_t*data=malloc(4096);
	udf_volume*volume=zalloc(sizeof(*volume));
	if(!data||!volume){
		free(data);
		free(volume);
		return ENOMEM;
	}
	super->private=volume;
	bool recognized=false;
	int error=EINVAL;
	for(unsigned sector=16;sector<80&&(uint64_t)(sector+1)*UDF_VRS_SECTOR<=super->bytes;sector++){
		if((error=optical_read(super,(uint64_t)sector*UDF_VRS_SECTOR,data,UDF_VRS_SECTOR)))goto out;
		if(!memcmp(data+1,"NSR02",5)||!memcmp(data+1,"NSR03",5)){
			recognized=true;
			break;
		}
		if(!memcmp(data+1,"TEA01",5))break;
	}
	if(!recognized){
		error=EINVAL;
		goto out;
	}
	const unsigned sizes[]={2048,512,1024,4096};
	for(size_t index=0;index<ARRAY_SIZE(sizes);index++){
		super->block_size=sizes[index];
		super->blocks=super->bytes/super->block_size;
		if(super->blocks<=UDF_ANCHOR_BLOCK)continue;
		uint64_t anchors[]={UDF_ANCHOR_BLOCK,super->blocks-1,super->blocks-1-UDF_ANCHOR_BLOCK};
		for(size_t anchor=0;anchor<ARRAY_SIZE(anchors);anchor++){
			uint64_t block=anchors[anchor];
			if(block>UINT32_MAX)continue;
			if((error=optical_read(super,block*super->block_size,data,super->block_size)))continue;
			if((error=udf_tag_check(data,super->block_size,(uint32_t)block,UDF_ANCHOR)))continue;
			if(optical_le16(((udf_tag*)data)->crc_length)<16){
				error=EIO;
				continue;
			}
			uint32_t lengths[]={optical_le32(data+16),optical_le32(data+24)};
			uint32_t starts[]={optical_le32(data+20),optical_le32(data+28)};
			for(size_t copy=0;copy<2;copy++){
				free(volume->partitions);
				volume->partitions=NULL;
				volume->partition_count=0;
				error=sequence(super,starts[copy],lengths[copy]);
				if(!error||error==ENOMEM||error==ENOTSUP)goto out;
			}
		}
	}
out:
	free(data);
	return error;
}

static void udf_destroy(optical_super*super){
	udf_volume*volume=super->private;
	if(!volume)return;
	free(volume->partitions);
	free(volume->maps);
	free(volume);
}

static const optical_format udf_format={
	.probe=udf_probe,
	.next=udf_next,
	.load=udf_load,
	.destroy=udf_destroy,
};

static int udf_mount(filesystem*fs,file*root){
	return optical_mount(fs,root,&udf_format);
}

static int udf_identify(void*source,bool*match){
	if(!match)return EINVAL;
	*match=false;
	uint8_t identifier[7];
	for(unsigned sector=16;sector<80;sector++){
		int error=optical_probe_read(source,(uint64_t)sector*UDF_VRS_SECTOR,identifier,sizeof(identifier));
		if(error)return error;
		if(!memcmp(identifier+1,"NSR02",5)||!memcmp(identifier+1,"NSR03",5)){
			*match=true;
			return 0;
		}
		if(!memcmp(identifier+1,"TEA01",5))break;
		if(memcmp(identifier+1,"CD001",5)&&memcmp(identifier+1,"BEA01",5))break;
	}
	return 0;
}

static fs_driver udf_driver=OPTICAL_DRIVER("udf",0x15013346,udf_mount,udf_identify);
REGISTER_FILESYSTEM_DRIVER(udf_driver);
