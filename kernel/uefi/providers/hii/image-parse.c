/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-private.h"

void efi_hii_image_package_free(efi_hii_image_package*package){
	if(!package)return;
	free(package->images);
	free(package->palettes);
	memzero(package,sizeof(*package));
}

static efi_status reserve(efi_hii_image_package*package,size_t count){
	if(count>UINT16_MAX)return EFI_INVALID_PARAMETER;
	if(count<=package->capacity)return EFI_SUCCESS;
	size_t capacity=MIN(UINT16_MAX,MAX(count,MAX(package->capacity*2,16)));
	if(capacity>EFI_HII_IMAGE_METADATA_LIMIT/sizeof(*package->images))return EFI_OUT_OF_RESOURCES;
	efi_hii_image_view*images=realloc(package->images,capacity*sizeof(*images));
	if(!images)return EFI_OUT_OF_RESOURCES;
	memzero(images+package->capacity,(capacity-package->capacity)*sizeof(*images));
	package->images=images;
	package->capacity=capacity;
	return EFI_SUCCESS;
}

const efi_hii_image_view*efi_hii_image_find(const efi_hii_image_package*package,unsigned id){
	if(!id||id>package->count||id>package->capacity)return NULL;
	const efi_hii_image_view*image=&package->images[id-1];
	if(image->alias){
		if(image->alias>=id)return NULL;
		image=&package->images[image->alias-1];
	}
	return image->block?image:NULL;
}

static efi_status palettes(efi_hii_image_package*package){
	if(!package->palette_start)return EFI_SUCCESS;
	size_t at=package->palette_start;
	if(sizeof(uint16_t)>package->size-at)return EFI_INVALID_PARAMETER;
	uint16_t count;
	memcpy(&count,package->bytes+at,sizeof(count));
	at+=sizeof(count);
	package->palette_count=MIN(count,UINT8_MAX);
	if(package->palette_count){
		package->palettes=calloc(package->palette_count,sizeof(*package->palettes));
		if(!package->palettes)return EFI_OUT_OF_RESOURCES;
	}
	for(unsigned i=0;i<count;i++){
		uint16_t bytes;
		if(sizeof(bytes)>package->size-at)return EFI_INVALID_PARAMETER;
		memcpy(&bytes,package->bytes+at,sizeof(bytes));
		at+=sizeof(bytes);
		if(bytes>package->size-at||!bytes||bytes%sizeof(efi_hii_rgb_pixel))return EFI_INVALID_PARAMETER;
		if(i<package->palette_count)package->palettes[i]=(efi_hii_palette_view){package->bytes+at,bytes/sizeof(efi_hii_rgb_pixel)};
		at+=bytes;
	}
	package->palette_end=at;
	return EFI_SUCCESS;
}

static efi_status image_block(efi_hii_image_package*package,size_t at,size_t limit,size_t*used){
	const uint8_t*bytes=package->bytes+at;
	uint8_t type=bytes[0];
	efi_hii_image_view image={.block=bytes,.type=type};
	size_t available=limit-at,offset=1;
	switch(type){
		case EFI_HII_IIBT_IMAGE_1BIT:case EFI_HII_IIBT_IMAGE_1BIT_TRANS:image.bits=1;break;
		case EFI_HII_IIBT_IMAGE_4BIT:case EFI_HII_IIBT_IMAGE_4BIT_TRANS:image.bits=4;break;
		case EFI_HII_IIBT_IMAGE_8BIT:case EFI_HII_IIBT_IMAGE_8BIT_TRANS:image.bits=8;break;
		case EFI_HII_IIBT_IMAGE_24BIT:case EFI_HII_IIBT_IMAGE_24BIT_TRANS:image.bits=24;break;
		case EFI_HII_IIBT_IMAGE_JPEG:case EFI_HII_IIBT_IMAGE_PNG:{
			uint32_t size;
			if(available<sizeof(efi_hii_iibt_jpeg_block))return EFI_INVALID_PARAMETER;
			memcpy(&size,bytes+1,sizeof(size));
			offset=sizeof(efi_hii_iibt_jpeg_block);
			if(!size||size>available-offset)return EFI_INVALID_PARAMETER;
			image.pixels=bytes+offset;
			image.size=size;
			image.block_size=offset+size;
			goto ready;
		}
		default:return EFI_INVALID_PARAMETER;
	}
	image.transparent=type==EFI_HII_IIBT_IMAGE_1BIT_TRANS||type==EFI_HII_IIBT_IMAGE_4BIT_TRANS||
		type==EFI_HII_IIBT_IMAGE_8BIT_TRANS||type==EFI_HII_IIBT_IMAGE_24BIT_TRANS;
	if(image.bits!=24){
		if(available<sizeof(efi_hii_iibt_image_1bit_block))return EFI_INVALID_PARAMETER;
		image.palette=bytes[offset++];
		if(!image.palette||image.palette>package->palette_count)return EFI_INVALID_PARAMETER;
	}
	if(sizeof(uint16_t)*2>available-offset)return EFI_INVALID_PARAMETER;
	memcpy(&image.width,bytes+offset,sizeof(image.width));
	memcpy(&image.height,bytes+offset+sizeof(image.width),sizeof(image.height));
	offset+=sizeof(image.width)+sizeof(image.height);
	if(!image.width||!image.height)return EFI_INVALID_PARAMETER;
	if((size_t)image.width*image.height>EFI_HII_IMAGE_PIXEL_LIMIT)return EFI_OUT_OF_RESOURCES;
	image.stride=((size_t)image.width*image.bits+7)/8;
	image.size=image.stride*image.height;
	if(image.size>available-offset)return EFI_INVALID_PARAMETER;
	image.pixels=bytes+offset;
	image.block_size=offset+image.size;
	if(image.bits!=24){
		size_t colors=package->palettes[image.palette-1].colors;
		for(size_t y=0;y<image.height;y++)for(size_t x=0;x<image.width;x++){
			unsigned index=efi_hii_image_index(&image,x,y);
			if(index>=colors)return EFI_INVALID_PARAMETER;
		}
	}
ready:
	{
		efi_status status=reserve(package,package->count+1);
		if(status!=EFI_SUCCESS)return status;
		package->images[package->count++]=image;
		*used=image.block_size;
		return EFI_SUCCESS;
	}
}

static efi_status extension_size(const uint8_t*bytes,size_t available,size_t*size){
	size_t header;
	if(bytes[0]==EFI_HII_IIBT_EXT1){
		header=sizeof(efi_hii_iibt_ext1_block);
		if(available<header)return EFI_INVALID_PARAMETER;
		*size=bytes[2];
	}else if(bytes[0]==EFI_HII_IIBT_EXT2){
		header=sizeof(efi_hii_iibt_ext2_block);
		if(available<header)return EFI_INVALID_PARAMETER;
		uint16_t value;
		memcpy(&value,bytes+2,sizeof(value));
		*size=value;
	}else{
		header=sizeof(efi_hii_iibt_ext4_block);
		if(available<header)return EFI_INVALID_PARAMETER;
		uint32_t value;
		memcpy(&value,bytes+2,sizeof(value));
		*size=value;
	}
	return *size>=header&&*size<=available?EFI_SUCCESS:EFI_INVALID_PARAMETER;
}

efi_status efi_hii_image_package_parse(const uint8_t*bytes,size_t size,efi_hii_image_package*package){
	if(!bytes||!package)return EFI_INVALID_PARAMETER;
	memzero(package,sizeof(*package));
	efi_hii_image_package_hdr header;
	if(size<sizeof(header))return EFI_INVALID_PARAMETER;
	memcpy(&header,bytes,sizeof(header));
	if(header.header.type!=EFI_HII_PACKAGE_IMAGES||header.header.length!=size)return EFI_INVALID_PARAMETER;
	if((header.image_info_offset&&(header.image_info_offset<sizeof(header)||header.image_info_offset>=size))||
		(header.palette_info_offset&&(header.palette_info_offset<sizeof(header)||header.palette_info_offset>=size)))return EFI_INVALID_PARAMETER;
	package->bytes=bytes;
	package->size=size;
	package->image_start=header.image_info_offset;
	package->palette_start=header.palette_info_offset;
	efi_status status=palettes(package);
	if(status!=EFI_SUCCESS)return status;
	if(!package->image_start)return EFI_SUCCESS;
	size_t at=package->image_start,limit=size;
	if(package->palette_start>at)limit=package->palette_start;
	else if(package->palette_start&&package->palette_end>at)return EFI_INVALID_PARAMETER;
	while(at<limit){
		const uint8_t*block=bytes+at;
		size_t used=0;
		switch(block[0]){
			case EFI_HII_IIBT_END:
				package->image_end=at+1;
				return EFI_SUCCESS;
			case EFI_HII_IIBT_SKIP1:case EFI_HII_IIBT_SKIP2:{
				uint16_t skip;
				used=block[0]==EFI_HII_IIBT_SKIP1?sizeof(efi_hii_iibt_skip1_block):sizeof(efi_hii_iibt_skip2_block);
				if(used>limit-at)return EFI_INVALID_PARAMETER;
				if(block[0]==EFI_HII_IIBT_SKIP1)skip=block[1];
				else memcpy(&skip,block+1,sizeof(skip));
				if(package->count+skip>UINT16_MAX)return EFI_INVALID_PARAMETER;
				package->count+=skip;
				break;
			}
			case EFI_HII_IIBT_DUPLICATE:{
				uint16_t id;
				used=sizeof(efi_hii_iibt_duplicate_block);
				if(used>limit-at)return EFI_INVALID_PARAMETER;
				memcpy(&id,block+1,sizeof(id));
				const efi_hii_image_view*original=efi_hii_image_find(package,id);
				if(!original)return EFI_INVALID_PARAMETER;
				id=(unsigned)(original-package->images)+1;
				if((status=reserve(package,package->count+1))!=EFI_SUCCESS)return status;
				package->images[package->count++].alias=id;
				break;
			}
			case EFI_HII_IIBT_EXT1:case EFI_HII_IIBT_EXT2:case EFI_HII_IIBT_EXT4:
				if((status=extension_size(block,limit-at,&used))!=EFI_SUCCESS)return status;
				break;
			default:
				if((status=image_block(package,at,limit,&used))!=EFI_SUCCESS)return status;
				break;
		}
		at+=used;
	}
	return EFI_INVALID_PARAMETER;
}

efi_status efi_hii_images_parse(const uint8_t*bytes,size_t size,efi_hii_image_package*package){
	if(!bytes||!package)return EFI_INVALID_PARAMETER;
	memzero(package,sizeof(*package));
	size_t checked=0;
	if(!efi_hii_package_list_valid(bytes,size,&checked)||size!=checked)return EFI_INVALID_PARAMETER;
	bool found=false;
	for(size_t at=sizeof(efi_hii_package_list_header);at<size-sizeof(uint32_t);at+=efi_hii_package_size(bytes+at)){
		if(efi_hii_package_type(bytes+at)!=EFI_HII_PACKAGE_IMAGES)continue;
		if(found)return EFI_INVALID_PARAMETER;
		found=true;
		efi_status status=efi_hii_image_package_parse(bytes+at,efi_hii_package_size(bytes+at),package);
		if(status!=EFI_SUCCESS)return status;
	}
	return EFI_SUCCESS;
}
