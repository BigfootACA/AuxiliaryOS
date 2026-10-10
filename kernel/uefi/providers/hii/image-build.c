/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-private.h"

static efi_status build_package(efi_hii_image_package*package,unsigned id,const efi_image_input*image,uint8_t**out,size_t*size,unsigned*new_id){
	const efi_hii_image_view*old=NULL;
	if(id){
		old=efi_hii_image_find(package,id);
		if(!old)return EFI_NOT_FOUND;
	}else if(package->count==UINT16_MAX)return EFI_OUT_OF_RESOURCES;
	size_t pixels=(size_t)image->width*image->height;
	size_t block_size=sizeof(efi_hii_iibt_image_24bit_block)+pixels*sizeof(efi_hii_rgb_pixel);
	size_t original=package->image_start?package->image_end-package->image_start:1;
	size_t palette_size=package->palette_start?package->palette_end-package->palette_start:0;
	size_t total=sizeof(efi_hii_image_package_hdr)+original-(old?old->block_size:0)+block_size+palette_size;
	if(total>EFI_HII_DATABASE_LIST_LIMIT)return EFI_OUT_OF_RESOURCES;
	uint8_t*bytes=malloc(total);
	if(!bytes)return EFI_OUT_OF_RESOURCES;
	efi_hii_image_package_hdr header={
		.header={.length=total,.type=EFI_HII_PACKAGE_IMAGES},
		.image_info_offset=sizeof(header),
		.palette_info_offset=palette_size?total-palette_size:0,
	};
	memcpy(bytes,&header,sizeof(header));
	size_t prefix=0;
	if(package->image_start)prefix=old?(size_t)(old->block-package->bytes)-package->image_start:original-1;
	if(prefix)memcpy(bytes+sizeof(header),package->bytes+package->image_start,prefix);
	size_t at=sizeof(header)+prefix;
	efi_hii_iibt_image_24bit_block block={
		.header={image->flags&EFI_IMAGE_TRANSPARENT?EFI_HII_IIBT_IMAGE_24BIT_TRANS:EFI_HII_IIBT_IMAGE_24BIT},
		.bitmap={.width=image->width,.height=image->height},
	};
	memcpy(bytes+at,&block,sizeof(block));
	at+=sizeof(block);
	for(size_t i=0;i<pixels;i++){
		efi_graphics_output_blt_pixel pixel=image->bitmap[i];
		bytes[at++]=pixel.blue;
		bytes[at++]=pixel.green;
		bytes[at++]=pixel.red;
	}
	if(old){
		size_t end=(size_t)(old->block-package->bytes)+old->block_size;
		size_t suffix=package->image_end-end;
		memcpy(bytes+at,package->bytes+end,suffix);
		at+=suffix;
	}else bytes[at++]=EFI_HII_IIBT_END;
	if(palette_size)memcpy(bytes+at,package->bytes+package->palette_start,palette_size);
	*out=bytes;
	*size=total;
	*new_id=id?:package->count+1;
	return EFI_SUCCESS;
}

efi_status efi_hii_image_replace(efi_hii_list*record,unsigned id,const efi_image_input*image,uint8_t**out,size_t*size,unsigned*new_id){
	efi_hii_image_package package={0};
	efi_status status=efi_hii_images_parse(record->bytes,record->size,&package);
	uint8_t*replacement=NULL;
	size_t length=0;
	if(status!=EFI_SUCCESS)goto done;
	status=build_package(&package,id,image,&replacement,&length,new_id);
	if(status!=EFI_SUCCESS)goto done;
	size_t before=package.bytes?(size_t)(package.bytes-record->bytes):record->size-sizeof(uint32_t);
	size_t after=before+package.size;
	size_t total=record->size-package.size+length;
	if(total>EFI_HII_DATABASE_LIST_LIMIT){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	uint8_t*bytes=malloc(total);
	if(!bytes){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	memcpy(bytes,record->bytes,before);
	memcpy(bytes+before,replacement,length);
	memcpy(bytes+before+length,record->bytes+after,record->size-after);
	efi_hii_package_list_header header;
	memcpy(&header,bytes,sizeof(header));
	header.length=total;
	memcpy(bytes,&header,sizeof(header));
	*out=bytes;
	*size=total;
done:
	free(replacement);
	efi_hii_image_package_free(&package);
	return status;
}
