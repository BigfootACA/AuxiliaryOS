/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"firmware-private.h"

static const efi_guid ffs2_guid=EFI_FIRMWARE_FILE_SYSTEM2_GUID;
static const efi_guid ffs3_guid=EFI_FIRMWARE_FILE_SYSTEM3_GUID;

void efi_fv_view_free(efi_fv_view*view){
	if(!view)return;
	free(view->files);
	vfree(view->bytes);
	memzero(view,sizeof(*view));
}

const efi_fv_file*efi_fv_file_find(const efi_fv_view*view,const efi_guid*name){
	if(!view||!name)return NULL;
	for(size_t i=0;i<view->count;i++)if(!memcmp(&view->files[i].name,name,sizeof(*name)))return view->files+i;
	return NULL;
}

static uint8_t sum8(const void*data,size_t size){
	const uint8_t*bytes=data;
	uint8_t sum=0;
	for(size_t i=0;i<size;i++)sum+=bytes[i];
	return sum;
}

static bool erased(const void*data,size_t size,uint8_t erase){
	const uint8_t*bytes=data;
	for(size_t i=0;i<size;i++)if(bytes[i]!=erase)return false;
	return true;
}

static efi_status volume_header(efi_fv_view*view){
	efi_fv_header header;
	memcpy(&header,view->bytes,sizeof(header));
	if(header.signature!=EFI_FV_HEADER_SIGNATURE||header.reserved)return EFI_VOLUME_CORRUPTED;
	if(header.revision!=EFI_FV_HEADER_REVISION)return EFI_UNSUPPORTED;
	if(header.length>view->size||header.length<sizeof(header)+2*sizeof(efi_fv_block_map))return EFI_VOLUME_CORRUPTED;
	view->size=header.length;
	if(header.header_length<sizeof(header)+2*sizeof(efi_fv_block_map)||header.header_length>view->size||header.header_length%2)
		return EFI_VOLUME_CORRUPTED;
	uint16_t sum=0;
	for(size_t i=0;i<header.header_length;i+=2){
		uint16_t value;
		memcpy(&value,view->bytes+i,sizeof(value));
		sum+=value;
	}
	if(sum)return EFI_VOLUME_CORRUPTED;
	if(!memcmp(&header.filesystem,&ffs3_guid,sizeof(ffs3_guid)))view->ffs3=true;
	else if(memcmp(&header.filesystem,&ffs2_guid,sizeof(ffs2_guid)))return EFI_UNSUPPORTED;
	view->attributes=header.attributes;
	uint64_t total=0;
	size_t at=sizeof(header);
	bool terminated=false;
	for(;at+sizeof(efi_fv_block_map)<=header.header_length;){
		efi_fv_block_map block;
		memcpy(&block,view->bytes+at,sizeof(block));
		at+=sizeof(block);
		if(!block.count&&!block.length){
			terminated=true;
			break;
		}
		uint64_t bytes=(uint64_t)block.count*block.length;
		if(!block.count||!block.length||bytes>header.length-total)return EFI_VOLUME_CORRUPTED;
		total+=bytes;
	}
	if(!terminated||total!=header.length)return EFI_VOLUME_CORRUPTED;
	size_t first=header.header_length;
	if(header.extension_offset){
		if(header.extension_offset<at||header.extension_offset>view->size||sizeof(efi_fv_extension)>view->size-header.extension_offset)
			return EFI_VOLUME_CORRUPTED;
		efi_fv_extension extension;
		memcpy(&extension,view->bytes+header.extension_offset,sizeof(extension));
		if(extension.size<sizeof(extension)||extension.size>view->size-header.extension_offset)return EFI_VOLUME_CORRUPTED;
		size_t end=header.extension_offset+extension.size;
		for(size_t cursor=header.extension_offset+sizeof(extension);cursor<end;){
			efi_fv_extension_entry entry;
			if(end-cursor<sizeof(entry))return EFI_VOLUME_CORRUPTED;
			memcpy(&entry,view->bytes+cursor,sizeof(entry));
			if(entry.size<sizeof(entry)||entry.size>end-cursor)return EFI_VOLUME_CORRUPTED;
			cursor+=entry.size;
		}
		view->name=extension.name;
		view->named=true;
		first=MAX(first,end);
	}
	view->files_offset=round_up(first,8);
	return view->files_offset<=view->size?EFI_SUCCESS:EFI_VOLUME_CORRUPTED;
}

static efi_ffs_file_state file_state(uint8_t state,bool polarity){
	if(polarity)state=~state;
	uint8_t highest=0x80;
	while(highest&&!(state&highest))highest>>=1;
	return (efi_ffs_file_state)highest;
}

static uint32_t file_attributes(uint8_t attributes){
	static const uint8_t alignment[]={0,4,7,9,10,12,15,16};
	unsigned index=(attributes&EFI_FFS_ALIGNMENT)>>3;
	uint32_t value=attributes&EFI_FFS_ALIGNMENT_2?17+index:alignment[index];
	if(attributes&EFI_FFS_FIXED)value|=EFI_FV_FILE_FIXED;
	return value;
}

static efi_status next_file(const efi_fv_view*view,size_t*at,efi_fv_file*file,bool*present){
	size_t offset=*at;
	bool polarity=!!(view->attributes&EFI_FVB_ERASE_POLARITY);
	uint8_t erase=polarity?UINT8_MAX:0;
	*present=false;
	if(view->size-offset<sizeof(efi_ffs_header)){
		if(!erased(view->bytes+offset,view->size-offset,erase))return EFI_VOLUME_CORRUPTED;
		*at=view->size;
		return EFI_SUCCESS;
	}
	efi_ffs_header header;
	memcpy(&header,view->bytes+offset,sizeof(header));
	if(erased(&header,sizeof(header),erase)){
		*at=view->size;
		return EFI_SUCCESS;
	}
	efi_ffs_file_state state=file_state(header.state,polarity);
	size_t fixed=header.attributes&EFI_FFS_LARGE_FILE?sizeof(efi_ffs_header2):sizeof(header);
	if(fixed>view->size-offset)return EFI_VOLUME_CORRUPTED;
	if(state==EFI_FFS_HEADER_CONSTRUCTION||state==EFI_FFS_HEADER_INVALID){
		*at=offset+fixed;
		return EFI_SUCCESS;
	}
	if(state!=EFI_FFS_DATA_VALID&&state!=EFI_FFS_MARKED_FOR_UPDATE&&state!=EFI_FFS_DELETED)return EFI_VOLUME_CORRUPTED;
	size_t size=efi_fv_size24(header.size);
	if(header.attributes&EFI_FFS_LARGE_FILE){
		uint64_t extended;
		memcpy(&extended,view->bytes+offset+sizeof(header),sizeof(extended));
		if(!view->ffs3||size||extended<=EFI_SECTION_EXTENDED_SIZE||extended>SIZE_MAX)return EFI_VOLUME_CORRUPTED;
		size=extended;
	}
	if(size<fixed||size>view->size-offset||header.attributes&0x80||!header.type)return EFI_VOLUME_CORRUPTED;
	uint8_t check=sum8(view->bytes+offset,fixed)-header.state-header.data_checksum;
	if(check)return EFI_VOLUME_CORRUPTED;
	const uint8_t*data=view->bytes+offset+fixed;
	size_t length=size-fixed;
	if(header.attributes&EFI_FFS_CHECKSUM){
		if((uint8_t)(sum8(data,length)+header.data_checksum))return EFI_VOLUME_CORRUPTED;
	}else if(header.data_checksum!=EFI_FFS_FIXED_CHECKSUM)return EFI_VOLUME_CORRUPTED;
	*at=MIN(round_up(offset+size,8),view->size);
	if(state==EFI_FFS_DELETED||header.type==EFI_FV_FILE_PAD)return EFI_SUCCESS;
	*file=(efi_fv_file){header.name,offset+fixed,length,file_attributes(header.attributes),header.type,state,false};
	*present=true;
	return EFI_SUCCESS;
}

static efi_status files_index(efi_fv_view*view){
	size_t count=0;
	for(size_t at=view->files_offset;at<view->size;){
		efi_fv_file file;
		bool present;
		efi_status status=next_file(view,&at,&file,&present);
		if(status!=EFI_SUCCESS)return status;
		if(present&&++count>EFI_FV_FILE_LIMIT)return EFI_OUT_OF_RESOURCES;
	}
	if(!count)return EFI_SUCCESS;
	view->files=calloc(count,sizeof(*view->files));
	if(!view->files)return EFI_OUT_OF_RESOURCES;
	for(size_t at=view->files_offset;at<view->size;){
		efi_fv_file file;
		bool present;
		efi_status status=next_file(view,&at,&file,&present);
		if(status!=EFI_SUCCESS)return status;
		if(!present)continue;
		efi_fv_file*other=(void*)efi_fv_file_find(view,&file.name);
		if(other){
			/* An update may retain one old marked file beside its replacement. */
			if(other->updated||other->state==file.state)return EFI_VOLUME_CORRUPTED;
			if(file.state==EFI_FFS_DATA_VALID)*other=file;
			other->updated=true;
		}else view->files[view->count++]=file;
	}
	return EFI_SUCCESS;
}

efi_status efi_fv_view_create(const void*bytes,size_t size,efi_fv_view*view){
	if(!view)return EFI_INVALID_PARAMETER;
	memzero(view,sizeof(*view));
	if(!bytes||size<sizeof(efi_fv_header))return EFI_INVALID_PARAMETER;
	if(size>EFI_FV_BYTES_LIMIT)return EFI_OUT_OF_RESOURCES;
	view->bytes=vmalloc(size);
	if(!view->bytes)return EFI_OUT_OF_RESOURCES;
	memcpy(view->bytes,bytes,size);
	view->size=size;
	efi_status status=volume_header(view);
	if(status==EFI_SUCCESS)status=files_index(view);
	if(status!=EFI_SUCCESS)efi_fv_view_free(view);
	return status;
}
