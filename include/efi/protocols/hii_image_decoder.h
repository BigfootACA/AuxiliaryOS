/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_HII_IMAGE_DECODER_H
#define EFI_PROTOCOL_HII_IMAGE_DECODER_H

#include<efi/protocols/hii_image.h>

#define EFI_HII_IMAGE_DECODER_PROTOCOL_GUID {0x9e66f251,0x727c,0x418c,{0xbf,0xd6,0xc2,0xb4,0x25,0x28,0x18,0xea}}
#define EFI_HII_IMAGE_DECODER_NAME_JPEG_GUID {0xefefd093,0x0d9b,0x46eb,{0xa8,0x56,0x48,0x35,0x07,0x00,0xc9,0x08}}
#define EFI_HII_IMAGE_DECODER_NAME_PNG_GUID {0xaf060190,0x5e3a,0x4025,{0xaf,0xbd,0xe1,0xf9,0x05,0xbf,0xaa,0x4c}}

typedef enum efi_image_decoder_color{
	EFI_IMAGE_DECODER_RGB,
	EFI_IMAGE_DECODER_RGBA,
	EFI_IMAGE_DECODER_CMYK,
	EFI_IMAGE_DECODER_UNKNOWN=0xff,
}efi_image_decoder_color;

typedef enum efi_image_jpeg_scan{
	EFI_IMAGE_JPEG_PROGRESSIVE=1,
	EFI_IMAGE_JPEG_INTERLACED=2,
}efi_image_jpeg_scan;

typedef struct efi_image_decoder_info{
	efi_guid decoder;
	uint16_t size;
	uint16_t width;
	uint16_t height;
	efi_image_decoder_color color;
	uint8_t depth;
}efi_image_decoder_info;

typedef struct efi_image_decoder_png_info{
	efi_image_decoder_info header;
	uint16_t channels;
	uint64_t reserved;
}efi_image_decoder_png_info;

typedef struct efi_image_decoder_jpeg_info{
	efi_image_decoder_info header;
	uint16_t scan;
	uint64_t reserved;
}efi_image_decoder_jpeg_info;

typedef struct efi_hii_image_decoder_protocol efi_hii_image_decoder_protocol;

struct efi_hii_image_decoder_protocol{
	efi_status(efiapi*get_name)(const efi_hii_image_decoder_protocol*,efi_guid**,uint16_t*);
	efi_status(efiapi*get_info)(const efi_hii_image_decoder_protocol*,const void*,uintn_t,efi_image_decoder_info**);
	efi_status(efiapi*decode)(const efi_hii_image_decoder_protocol*,const void*,uintn_t,efi_image_output**,bool);
};

static_assert(sizeof(efi_hii_image_decoder_protocol)==3*sizeof(void*),"HII Decoder method ABI mismatch");
static_assert(offsetof(efi_image_decoder_info,color)==24,"Decoder color field ABI mismatch");
static_assert(sizeof(efi_image_decoder_info)==32,"Decoder image info header ABI mismatch");
static_assert(sizeof(efi_image_decoder_png_info)==48,"PNG decoder info ABI mismatch");
static_assert(sizeof(efi_image_decoder_jpeg_info)==48,"JPEG decoder info ABI mismatch");

#endif
