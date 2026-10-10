/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-hii-image-packages-test"
#include"../../uefi/providers/hii/image-private.h"
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static size_t package_build(uint8_t*bytes,uint8_t type,uint16_t width,uint16_t height,const uint8_t*pixels,size_t length){
	efi_hii_image_package_hdr header={
		.header={.type=EFI_HII_PACKAGE_IMAGES},
		.image_info_offset=sizeof(header),
	};
	size_t at=sizeof(header);
	bytes[at++]=type;
	bool indexed=type<EFI_HII_IIBT_IMAGE_24BIT;
	if(indexed)bytes[at++]=1;
	memcpy(bytes+at,&width,sizeof(width));
	at+=sizeof(width);
	memcpy(bytes+at,&height,sizeof(height));
	at+=sizeof(height);
	memcpy(bytes+at,pixels,length);
	at+=length;
	bytes[at++]=EFI_HII_IIBT_END;
	if(indexed){
		header.palette_info_offset=at;
		uint16_t count=1,size=9;
		memcpy(bytes+at,&count,sizeof(count));
		at+=sizeof(count);
		memcpy(bytes+at,&size,sizeof(size));
		at+=sizeof(size);
		static const uint8_t palette[]={5,6,7,10,20,30,60,70,80};
		memcpy(bytes+at,palette,sizeof(palette));
		at+=sizeof(palette);
	}
	header.header.length=at;
	memcpy(bytes,&header,sizeof(header));
	return at;
}

static bool pixel_is(const efi_graphics_output_blt_pixel*pixel,unsigned blue,unsigned green,unsigned red){
	return pixel->blue==blue&&pixel->green==green&&pixel->red==red&&!pixel->reserved;
}

static void bitmaps(void){
	uint8_t bytes[128];
	static const uint8_t one[]={0x80,0x80,0x40,0};
	size_t length=package_build(bytes,EFI_HII_IIBT_IMAGE_1BIT_TRANS,9,2,one,sizeof(one));
	efi_hii_image_package package={0};
	efi_status status=efi_hii_image_package_parse(bytes,length,&package);
	efi_image_input image={0};
	if(check(status==EFI_SUCCESS&&package.count==1,"parse padded rows and one-based palette indices")){
		check(
			efi_hii_image_pixels(&package,efi_hii_image_find(&package,1),&image)==EFI_SUCCESS&&
			image.width==9&&image.height==2&&image.flags==EFI_IMAGE_TRANSPARENT,"decode 1-bit transparent pixels to GOP format"
		);
		if(image.bitmap){
			check(
				pixel_is(image.bitmap,10,20,30)&&pixel_is(image.bitmap+8,10,20,30)&&pixel_is(image.bitmap+10,10,20,30),
				"the most significant bit starts each independent bitmap row"
			);
			check(pixel_is(image.bitmap+1,0,0,0),"transparent index zero stays off even when palette color zero is nonblack");
		}
	}
	free(image.bitmap);
	efi_hii_image_package_free(&package);
	static const uint8_t four[]={0x01,0x2f,0x21,0x0f};
	length=package_build(bytes,EFI_HII_IIBT_IMAGE_4BIT,3,2,four,sizeof(four));
	memzero(&image,sizeof(image));
	if(check(efi_hii_image_package_parse(bytes,length,&package)==EFI_SUCCESS,"4-bit odd-width rows ignore their unused trailing nibble")){
		check(efi_hii_image_pixels(&package,efi_hii_image_find(&package,1),&image)==EFI_SUCCESS&&!image.flags,"decode 4-bit opaque image");
		if(image.bitmap)check(
			pixel_is(image.bitmap,5,6,7)&&pixel_is(image.bitmap+2,60,70,80)&&pixel_is(image.bitmap+3,60,70,80),
			"4-bit rows preserve palette zero and do not carry padding into the next row"
		);
	}
	free(image.bitmap);
	efi_hii_image_package_free(&package);
	static const uint8_t eight[]={0,1,2,1};
	length=package_build(bytes,EFI_HII_IIBT_IMAGE_8BIT,2,2,eight,sizeof(eight));
	memzero(&image,sizeof(image));
	if(check(efi_hii_image_package_parse(bytes,length,&package)==EFI_SUCCESS,"8-bit compact palettes need only their actually used colors")){
		check(efi_hii_image_pixels(&package,efi_hii_image_find(&package,1),&image)==EFI_SUCCESS,"decode byte-sized palette indices");
		if(image.bitmap)check(pixel_is(image.bitmap+2,60,70,80),"8-bit index lookup retains the actual BGR palette color");
	}
	free(image.bitmap);
	efi_hii_image_package_free(&package);
	static const uint8_t rgb[]={1,2,3,0,0,0,4,5,6,7,8,9};
	length=package_build(bytes,EFI_HII_IIBT_IMAGE_24BIT_TRANS,2,2,rgb,sizeof(rgb));
	memzero(&image,sizeof(image));
	if(check(efi_hii_image_package_parse(bytes,length,&package)==EFI_SUCCESS,"24-bit true color needs no palette section")){
		check(
			efi_hii_image_pixels(&package,efi_hii_image_find(&package,1),&image)==EFI_SUCCESS&&image.flags==EFI_IMAGE_TRANSPARENT,
			"decode transparent BGR image with cleared reserved bytes"
		);
		if(image.bitmap)check(
			pixel_is(image.bitmap,1,2,3)&&pixel_is(image.bitmap+1,0,0,0)&&pixel_is(image.bitmap+3,7,8,9),
			"24-bit pixels retain component order and black/off transparency"
		);
	}
	free(image.bitmap);
	efi_hii_image_package_free(&package);
}

static bool rejected(const uint8_t*bytes,size_t size){
	efi_hii_image_package package={0};
	efi_status status=efi_hii_image_package_parse(bytes,size,&package);
	efi_hii_image_package_free(&package);
	return status==EFI_INVALID_PARAMETER;
}

static void malformed(void){
	uint8_t bytes[128];
	static const uint8_t pixels[]={0,1,2,1};
	size_t size=package_build(bytes,EFI_HII_IIBT_IMAGE_8BIT,2,2,pixels,sizeof(pixels));
	efi_hii_image_package_hdr header;
	memcpy(&header,bytes,sizeof(header));
	bytes[sizeof(header)+1]=0;
	check(rejected(bytes,size),"palette index zero cannot resolve a palette record");
	bytes[sizeof(header)+1]=2;
	check(rejected(bytes,size),"palette index cannot exceed PaletteCount");
	bytes[sizeof(header)+1]=1;
	bytes[sizeof(header)+sizeof(efi_hii_iibt_image_8bit_block)]=3;
	check(rejected(bytes,size),"every used bitmap index must have a complete palette color");
	(void)package_build(bytes,EFI_HII_IIBT_IMAGE_8BIT,2,2,pixels,sizeof(pixels));
	bytes[header.palette_info_offset+sizeof(uint16_t)]=8;
	check(rejected(bytes,size),"palette length must consist of complete three-byte colors");
	(void)package_build(bytes,EFI_HII_IIBT_IMAGE_8BIT,2,2,pixels,sizeof(pixels));
	bytes[header.palette_info_offset+sizeof(uint16_t)]=UINT8_MAX;
	check(rejected(bytes,size),"palette length cannot escape the package allocation");
	(void)package_build(bytes,EFI_HII_IIBT_IMAGE_8BIT,2,2,pixels,sizeof(pixels));
	header.palette_info_offset=header.image_info_offset+1;
	memcpy(bytes,&header,sizeof(header));
	check(rejected(bytes,size),"overlapping image and palette sections reject all views");
	(void)package_build(bytes,EFI_HII_IIBT_IMAGE_8BIT,0,2,pixels,sizeof(pixels));
	check(rejected(bytes,size),"zero-dimensional raw bitmap is rejected");
	(void)package_build(bytes,EFI_HII_IIBT_IMAGE_8BIT,2,2,pixels,sizeof(pixels));
	memcpy(&header,bytes,sizeof(header));
	bytes[header.palette_info_offset-1]=0xee;
	check(rejected(bytes,size),"image stream must terminate before reaching palette data");
	header.image_info_offset=sizeof(header)-1;
	memcpy(bytes,&header,sizeof(header));
	check(rejected(bytes,size),"image information cannot point inside the fixed header");
	size=package_build(bytes,EFI_HII_IIBT_IMAGE_24BIT,UINT16_MAX,UINT16_MAX,pixels,sizeof(pixels));
	efi_hii_image_package package={0};
	check(efi_hii_image_package_parse(bytes,size,&package)==EFI_OUT_OF_RESOURCES,"huge dimensions hit the pixel quota before allocating or reading pixels");
	efi_hii_image_package_free(&package);
}

static void identifiers(void){
	uint8_t bytes[80]={0};
	efi_hii_image_package_hdr header={
		.header={.type=EFI_HII_PACKAGE_IMAGES},
		.image_info_offset=sizeof(header),
	};
	static const uint8_t blocks[]={
		EFI_HII_IIBT_IMAGE_24BIT,1,0,1,0,1,2,3,
		EFI_HII_IIBT_DUPLICATE,1,0,EFI_HII_IIBT_DUPLICATE,2,0,
		EFI_HII_IIBT_SKIP2,1,0,EFI_HII_IIBT_EXT1,0x7e,4,0xa5,
		EFI_HII_IIBT_IMAGE_24BIT,1,0,1,0,4,5,6,EFI_HII_IIBT_END,
	};
	size_t size=sizeof(header)+sizeof(blocks);
	header.header.length=size;
	memcpy(bytes,&header,sizeof(header));
	memcpy(bytes+sizeof(header),blocks,sizeof(blocks));
	efi_hii_image_package package={0};
	if(check(efi_hii_image_package_parse(bytes,size,&package)==EFI_SUCCESS&&package.count==5,"duplicates/skips/extensions share one bounded image ID sequence")){
		check(efi_hii_image_find(&package,1)==efi_hii_image_find(&package,3),"duplicate chains flatten to the original bitmap");
		check(
			!efi_hii_image_find(&package,0)&&!efi_hii_image_find(&package,4)&&!efi_hii_image_find(&package,6),
			"zero, skipped and out-of-range identifiers cannot return views"
		);
		check(efi_hii_image_find(&package,5)!=NULL,"unknown extended blocks consume bytes without assigning IDs");
	}
	efi_hii_image_package_free(&package);
	bytes[sizeof(header)+9]=2;
	check(rejected(bytes,size),"self-referential image duplicate is rejected");
	bytes[sizeof(header)+9]=6;
	check(rejected(bytes,size),"forward image duplicate is rejected");
	bytes[sizeof(header)+9]=1;
	bytes[sizeof(header)+19]=0;
	check(rejected(bytes,size),"zero-size image extension cannot loop");
	static const uint8_t compressed[]={EFI_HII_IIBT_IMAGE_PNG,4,0,0,0,0x89,'P','N','G',EFI_HII_IIBT_END};
	size=sizeof(header)+sizeof(compressed);
	header.header.length=size;
	memcpy(bytes,&header,sizeof(header));
	memcpy(bytes+sizeof(header),compressed,sizeof(compressed));
	if(check(efi_hii_image_package_parse(bytes,size,&package)==EFI_SUCCESS,"compressed blocks retain bounded payloads for the decoder adapter")){
		const efi_hii_image_view*image=efi_hii_image_find(&package,1);
		check(image&&image->size==4&&image->pixels[0]==0x89,"PNG view excludes its size field and following blocks");
	}
	efi_hii_image_package_free(&package);
	bytes[sizeof(header)+1]=UINT8_MAX;
	check(rejected(bytes,size),"compressed length cannot expose bytes outside its package");
}

static int image_packages_selftest(void){
	passed=failed=0;
	bitmaps();
	malformed();
	identifiers();
	log_info("EFI HII image package self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_hii_image_packages,"efi-hii-image-packages","HII image palette, pixel and package validation",image_packages_selftest,0);
