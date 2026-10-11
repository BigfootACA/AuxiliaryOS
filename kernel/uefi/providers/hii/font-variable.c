/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"font-variable-private.h"

const efi_guid gEfiHiiFontExProtocolGuid=EFI_HII_FONT_EX_PROTOCOL_GUID;
const efi_guid gEfiHiiFontGlyphGeneratorProtocolGuid=EFI_HII_FONT_GLYPH_GENERATOR_PROTOCOL_GUID;

efi_status efi_hii_variable_payload_size(const efi_hii_glyph_info*cell,unsigned bits,size_t*size){
	if(!cell||!size)return EFI_INVALID_PARAMETER;
	switch(bits){
		case GIBT_VARIABILITY_BLOCK_1_BIT:case GIBT_VARIABILITY_BLOCK_2_BIT:case GIBT_VARIABILITY_BLOCK_4_BIT:
		case GIBT_VARIABILITY_BLOCK_8_BIT:case GIBT_VARIABILITY_BLOCK_16_BIT:case GIBT_VARIABILITY_BLOCK_24_BIT:
		case GIBT_VARIABILITY_BLOCK_32_BIT:break;
		default:return EFI_INVALID_PARAMETER;
	}
	size_t pixels=(size_t)cell->width*cell->height;
	if(pixels>EFI_HII_GLYPH_PIXEL_LIMIT)return EFI_OUT_OF_RESOURCES;
	*size=(pixels*bits+7)/8;
	return EFI_SUCCESS;
}

efi_status efi_hii_variable_glyph_read(const uint8_t*bytes,size_t capacity,efi_hii_variable_glyph*glyph){
	if(!bytes||!glyph||capacity<sizeof(efi_hii_gibt_variability_block))return EFI_INVALID_PARAMETER;
	efi_hii_gibt_variability_block header;
	memcpy(&header,bytes,sizeof(header));
	if(header.header.type!=EFI_HII_GIBT_GLYPH_VARIABILITY)return EFI_INVALID_PARAMETER;
	size_t size=0;
	efi_status status=efi_hii_variable_payload_size(&header.cell,header.glyph_pack_in_bits,&size);
	if(status!=EFI_SUCCESS)return status;
	if(size>capacity-sizeof(header))return EFI_INVALID_PARAMETER;
	*glyph=(efi_hii_variable_glyph){header.cell,header.glyph_pack_in_bits,bytes+sizeof(header),size,sizeof(header)+size};
	return EFI_SUCCESS;
}

efi_status efi_hii_variable_font_package(
	const efi_font_info*font,uint16_t character,const efi_guid*guid,const uint8_t*block,size_t capacity,uint8_t**out,size_t*length
){
	if(!font||!character||!guid||!out||!length||!font->size)return EFI_INVALID_PARAMETER;
	efi_hii_variable_glyph glyph;
	efi_status status=efi_hii_variable_glyph_read(block,capacity,&glyph);
	if(status!=EFI_SUCCESS)return status;
	size_t units=0;
	for(;units<EFI_HII_FONT_NAME_UNIT_LIMIT;units++)if(!font->name[units])break;
	if(units==EFI_HII_FONT_NAME_UNIT_LIMIT)return EFI_INVALID_PARAMETER;
	size_t name=(units+1)*sizeof(char16),skip=character==1?0:sizeof(efi_hii_gibt_skip2_block);
	size_t package_size=sizeof(efi_hii_font_package_hdr)+name+skip+glyph.block_size+1;
	size_t size=sizeof(efi_hii_package_list_header)+package_size+sizeof(uint32_t);
	if(size>EFI_HII_DATABASE_LIST_LIMIT)return EFI_OUT_OF_RESOURCES;
	uint8_t*bytes=malloc(size);
	if(!bytes)return EFI_OUT_OF_RESOURCES;
	efi_hii_package_list_header list={.guid=*guid,.length=size};
	efi_hii_font_package_hdr header={
		.header={.length=package_size,.type=EFI_HII_PACKAGE_FONTS},
		.hdr_size=sizeof(header)+name,
		.glyph_block_offset=sizeof(header)+name,
		.cell={glyph.cell.width,font->size,0,0,glyph.cell.advance_x},
		.font_style=font->style,
	};
	size_t at=0;
	memcpy(bytes+at,&list,sizeof(list));
	at+=sizeof(list);
	memcpy(bytes+at,&header,sizeof(header));
	at+=sizeof(header);
	memcpy(bytes+at,font->name,name);
	at+=name;
	if(skip){
		efi_hii_gibt_skip2_block skipped={{EFI_HII_GIBT_SKIP2},character-1};
		memcpy(bytes+at,&skipped,sizeof(skipped));
		at+=sizeof(skipped);
	}
	memcpy(bytes+at,block,glyph.block_size);
	at+=glyph.block_size;
	bytes[at++]=EFI_HII_GIBT_END;
	uint32_t end=(uint32_t)EFI_HII_PACKAGE_END<<EFI_HII_PACKAGE_TYPE_SHIFT|sizeof(end);
	memcpy(bytes+at,&end,sizeof(end));
	*out=bytes;
	*length=size;
	return EFI_SUCCESS;
}
