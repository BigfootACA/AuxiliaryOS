/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"font-private.h"

efi_status efi_hii_glyph_coverage(const efi_hii_glyph*glyph,uint8_t**out,size_t*size){
	if(!glyph||!out||!size)return EFI_INVALID_PARAMETER;
	if(glyph->encoding==EFI_HII_GLYPH_VARIABLE)return EFI_UNSUPPORTED;
	size_t pixels=(size_t)glyph->cell.width*glyph->cell.height;
	if(pixels>EFI_HII_GLYPH_PIXEL_LIMIT)return EFI_OUT_OF_RESOURCES;
	if(!pixels){
		*out=NULL;
		*size=0;
		return EFI_SUCCESS;
	}
	uint8_t*coverage=malloc(pixels);
	if(!coverage)return EFI_OUT_OF_RESOURCES;
	for(size_t y=0;y<glyph->cell.height;y++)for(size_t x=0;x<glyph->cell.width;x++){
		size_t index=y*glyph->stride+x/8;
		if(glyph->encoding==EFI_HII_GLYPH_WIDE_COLUMNS)index=x<8?y:EFI_GLYPH_HEIGHT+y;
		coverage[y*glyph->cell.width+x]=(glyph->bitmap[index]&(1U<<(7-x%8)))?UINT8_MAX:0;
	}
	*out=coverage;
	*size=pixels;
	return EFI_SUCCESS;
}
