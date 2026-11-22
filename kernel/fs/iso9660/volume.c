/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"iso9660.h"

int64_t iso_timestamp(const uint8_t*timestamp){
	int zone=(int8_t)timestamp[6];
	if(zone<-48||zone>52)zone=0;
	return optical_time(timestamp[0]+1900U,timestamp[1],timestamp[2],timestamp[3],timestamp[4],timestamp[5],zone*15);
}

static int iso_root_record(optical_super*super,const uint8_t*descriptor,uint64_t*offset){
	const iso_record*root=(const iso_record*)(descriptor+ISO_VOLUME_ROOT);
	if(root->length!=ISO_RECORD_MINIMUM||root->name_length!=1||root->name[0]||
		root->unit||root->gap||!(root->flags&ISO_RECORD_DIRECTORY)||
		(root->flags&ISO_RECORD_MULTI_EXTENT))return EIO;
	uint64_t block=(uint64_t)optical_le32(root->extent)+root->attributes;
	uint64_t size=optical_le32(root->size);
	if(block>=super->blocks||size<ISO_RECORD_MINIMUM||
		size>(super->blocks-block)*super->block_size)return EIO;
	if (iso_block_offset(super, block, offset))
		return EIO;
	return 0;
}

static int iso_probe(optical_super*super){
	uint8_t*descriptor=malloc(ISO_SECTOR_SIZE);
	iso_volume*volume=zalloc(sizeof(*volume));
	if(!descriptor||!volume){
		free(descriptor);
		free(volume);
		return ENOMEM;
	}
	super->private=volume;
	uint64_t primary=0,supplementary=0;
	int error=EINVAL;
	bool terminated=false;
	uint64_t descriptors=MIN(super->bytes/ISO_SECTOR_SIZE,ISO_DESCRIPTOR_START+256U);
	for(uint64_t sector=ISO_DESCRIPTOR_START;sector<descriptors;sector++){
		error=optical_read(super,sector*ISO_SECTOR_SIZE,descriptor,ISO_SECTOR_SIZE);
		if(error)goto out;
		if(memcmp(descriptor+1,"CD001",5)||descriptor[6]!=1){
			error=EINVAL;
			goto out;
		}
		iso_volume_descriptor kind=(iso_volume_descriptor)descriptor[0];
		if(kind==ISO_TERMINATING_DESCRIPTOR){
			terminated=true;
			break;
		}
		if(kind==ISO_PRIMARY_DESCRIPTOR&&!primary)primary=sector*ISO_SECTOR_SIZE;
		if(kind==ISO_SUPPLEMENTARY_DESCRIPTOR){
			const uint8_t*escape=descriptor+ISO_VOLUME_ESCAPE;
			if(escape[0]=='%'&&escape[1]=='/'&&(escape[2]=='@'||escape[2]=='C'||escape[2]=='E'))supplementary=sector*ISO_SECTOR_SIZE;
		}
	}
	if(!primary||!terminated){
		error=EINVAL;
		goto out;
	}
	if((error=optical_read(super,primary,descriptor,ISO_SECTOR_SIZE)))goto out;
	super->block_size=optical_le16(descriptor+ISO_VOLUME_BLOCK_SIZE);
	super->blocks=optical_le32(descriptor+ISO_VOLUME_BLOCKS);
	if (super->block_size < 512 || super->block_size > ISO_SECTOR_SIZE ||
	    (super->block_size & (super->block_size - 1)) || !super->blocks ||
	    super->blocks > UINT64_MAX / super->block_size ||
	    super->blocks > super->bytes / super->block_size) {
		error=EINVAL;
		goto out;
	}
	uint64_t root_offset;
	if((error=iso_root_record(super,descriptor,&root_offset)))goto out;
	uint32_t root_size=optical_le32(((const iso_record*)(descriptor+ISO_VOLUME_ROOT))->size);
	uint8_t root_length;
	if((error=optical_read(super,root_offset,&root_length,1)))goto out;
	if(root_length>root_size){
		error=EIO;
		goto out;
	}
	uint8_t first[ISO_RECORD_MAXIMUM];
	if((error=iso_record_read(super,root_offset,first)))goto out;
	const iso_record*dot=(const iso_record*)first;
	size_t system=ISO_RECORD_HEADER+dot->name_length+!(dot->name_length&1U);
	if(system+7<=dot->length){
		const uint8_t*sp=first+system;
		if(sp[0]=='S'&&sp[1]=='P'&&sp[2]==7&&sp[3]==1&&sp[4]==0xbe&&sp[5]==0xef){
			volume->rock_ridge=true;
			volume->susp_skip=sp[6];
		}
	}
	uint64_t selected=primary;
	if(!volume->rock_ridge&&supplementary){
		selected=supplementary;
		volume->joliet=true;
		if((error=optical_read(super,selected,descriptor,ISO_SECTOR_SIZE)))goto out;
		if(optical_le16(descriptor+ISO_VOLUME_BLOCK_SIZE)!=super->block_size||optical_le32(descriptor+ISO_VOLUME_BLOCKS)!=super->blocks){
			error=EIO;
			goto out;
		}
	}
	if(volume->joliet){
		size_t length=0;
		for(size_t i=0;i<ISO_LABEL_LENGTH;i+=2){
			uint16_t unit=((uint16_t)descriptor[ISO_VOLUME_LABEL+i]<<8)|descriptor[ISO_VOLUME_LABEL+i+1];
			if(!unit)break;
			if((error=optical_utf8(unit,super->label,sizeof(super->label),&length)))goto out;
		}
	}else{
		memcpy(super->label,descriptor+ISO_VOLUME_LABEL,ISO_LABEL_LENGTH);
		super->label[ISO_LABEL_LENGTH]=0;
	}
	size_t length=strlen(super->label);
	while(length&&super->label[length-1]==' ')super->label[--length]=0;
	if((error=iso_root_record(super,descriptor,&root_offset)))goto out;
	error=iso_load(super,selected+ISO_VOLUME_ROOT,&super->root);
	if(!error)super->root->ino=1;
out:
	free(descriptor);
	return error;
}

static void iso_destroy(optical_super*super){
	free(super->private);
}

static const optical_format iso_format={
	.probe=iso_probe,
	.next=iso_next,
	.load=iso_load,
	.load_entry=iso_load_entry,
	.destroy=iso_destroy,
	.case_insensitive=true,
};

static int iso_mount(filesystem*fs,file*root){
	return optical_mount(fs,root,&iso_format);
}

static int iso_identify(void*source,bool*match){
	if(!match)return EINVAL;
	*match=false;
	uint8_t identifier[7];
	int error=optical_probe_read(source,ISO_DESCRIPTOR_START*ISO_SECTOR_SIZE,identifier,sizeof(identifier));
	if(!error)*match=!memcmp(identifier+1,"CD001",5)&&identifier[6]==1;
	return error;
}

static fs_driver iso_driver=OPTICAL_DRIVER("iso9660",0x9660,iso_mount,iso_identify);
REGISTER_FILESYSTEM_DRIVER(iso_driver);
