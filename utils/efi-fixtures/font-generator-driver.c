/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"font-generator-contract.h"
#include<efi/protocols/loaded_image.h>

static efi_boot_services*boot;
static font_generator_contract*contract;
static efi_hii_font_glyph_generator_protocol rejected,supported;
static const efi_guid generator_guid=EFI_HII_FONT_GLYPH_GENERATOR_PROTOCOL_GUID;
static bool removed;

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*out=destination;
	const uint8_t*in=source;
	for(size_t i=0;i<size;i++)out[i]=in[i];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*out=destination;
	for(size_t i=0;i<size;i++)out[i]=(uint8_t)value;
	return destination;
}

static bool check(const efi_font_display_info*font){
	if(!font||(font->font_info.size!=3&&font->font_info.size!=6&&font->font_info.size!=19)||
		(font->font_info.name[0]!='G'&&font->font_info.name[0]!='s'))return false;
	if(boot->unload_image(contract->driver)!=EFI_ACCESS_DENIED)contract->failed=true;
	void*pool=NULL;
	if(boot->alloc_pool(efi_bs_data,32,&pool)!=EFI_SUCCESS||boot->free_pool(pool)!=EFI_SUCCESS)contract->failed=true;
	return true;
}

static efi_status efiapi generate(
	const efi_hii_font_glyph_generator_protocol*this,char16 character,const efi_font_display_info*font,efi_hii_gibt_variability_block*block
){
	if(this==&rejected){
		contract->rejected_calls++;
		return EFI_UNSUPPORTED;
	}
	if(this!=&supported||!block||!check(font))return EFI_UNSUPPORTED;
	contract->generates++;
	if(contract->mode==FONT_GENERATOR_FAULT)*(volatile uint64_t*)0=1;
	if(contract->mode==FONT_GENERATOR_FAIL)return EFI_DEVICE_ERROR;
	if((character<'Q'||character>'Z')&&character!=0x4f60)return EFI_UNSUPPORTED;
	unsigned size=font->font_info.size;
	efi_hii_gibt_variability_block header={{EFI_HII_GIBT_GLYPH_VARIABILITY},{size,size,-1,1,size+1},GIBT_VARIABILITY_BLOCK_8_BIT};
	if(contract->mode==FONT_GENERATOR_BAD_BLOCK)header.glyph_pack_in_bits=3;
	memcpy(block,&header,sizeof(header));
	uint8_t*alpha=(uint8_t*)block+sizeof(header);
	for(unsigned y=0;y<size;y++)for(unsigned x=0;x<size;x++)alpha[y*size+x]=x==y?255:y==0&&x==1?128:0;
	if(contract->mode==FONT_GENERATOR_REMOVE){
		if(boot->uninstall_proto_interface(contract->supported,&generator_guid,&supported)!=EFI_SUCCESS)contract->failed=true;
		else removed=true;
	}
	return EFI_SUCCESS;
}

static efi_status efiapi draw(
	const efi_hii_font_glyph_generator_protocol*this,const efi_hii_glyph_info*cell,uint8_t*bitmap,
	const efi_font_display_info*font,efi_image_output*image,int32_t*x,int32_t*y,bool transparent
){
	if(this==&rejected){
		contract->rejected_calls++;
		return EFI_UNSUPPORTED;
	}
	if(this!=&supported||!cell||!bitmap||!image||!x||!y||!check(font))return EFI_INVALID_PARAMETER;
	contract->draws++;
	if(contract->mode==FONT_GENERATOR_IMAGE_FAULT)*(volatile uint64_t*)0=1;
	unsigned size=font->font_info.size;
	if(cell->width!=size||cell->height!=size||image->width!=size||image->height!=size||*x!=1||*y!=(int32_t)size+1)contract->failed=true;
	if(contract->mode==FONT_GENERATOR_BAD_IMAGE){
		image->image.bitmap=(void*)1;
		return EFI_SUCCESS;
	}
	for(unsigned row=0;row<cell->height;row++)for(unsigned column=0;column<cell->width;column++){
		int32_t px=*x+cell->offset_x+column,py=*y-cell->height-cell->offset_y+row;
		if(px<0||py<0||px>=image->width||py>=image->height)continue;
		efi_graphics_output_blt_pixel*p=image->image.bitmap+py*image->width+px;
		unsigned alpha=bitmap[row*cell->width+column];
		efi_graphics_output_blt_pixel bg=transparent?*p:font->background_color,fg=font->foreground_color;
		p->red=(fg.red*alpha+bg.red*(255-alpha)+127)/255;
		p->green=(fg.green*alpha+bg.green*(255-alpha)+127)/255;
		p->blue=(fg.blue*alpha+bg.blue*(255-alpha)+127)/255;
		p->reserved=0;
	}
	*x+=cell->advance_x;
	return EFI_SUCCESS;
}

static efi_status efiapi unload(efi_handle image){
	if(image!=contract->driver)return EFI_INVALID_PARAMETER;
	if(!removed){
		efi_status status=boot->uninstall_proto_interface(contract->supported,&generator_guid,&supported);
		if(status!=EFI_SUCCESS)return status;
	}
	efi_status status=boot->uninstall_proto_interface(contract->rejected,&generator_guid,&rejected);
	if(status!=EFI_SUCCESS)return status;
	contract->unloads++;
	return EFI_SUCCESS;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!system||!image)return EFI_LOAD_ERROR;
	boot=system->boot_services;
	static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
	efi_loaded_image_protocol*loaded=NULL;
	if(boot->handle_proto(image,&loaded_guid,(void**)&loaded)!=EFI_SUCCESS||!loaded||loaded->load_options_size!=sizeof(*contract))return EFI_LOAD_ERROR;
	contract=loaded->load_options;
	contract->driver=image;
	loaded->unload=unload;
	rejected=supported=(efi_hii_font_glyph_generator_protocol){generate,draw};
	efi_status status=boot->install_proto_interface(&contract->rejected,&generator_guid,efi_native_interface,&rejected);
	if(status!=EFI_SUCCESS)return status;
	return boot->install_proto_interface(&contract->supported,&generator_guid,efi_native_interface,&supported);
}
