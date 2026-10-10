/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_HII_IMAGE_PRIVATE_H
#define KERNEL_UEFI_HII_IMAGE_PRIVATE_H

#include"database-private.h"
#include<efi/protocols/hii_image.h>
#include<efi/protocols/hii_image_ex.h>
#include<efi/protocols/hii_image_decoder.h>
#include<image-decode.h>

#define EFI_HII_IMAGE_PIXEL_LIMIT (4U*1024U*1024U)
#define EFI_HII_IMAGE_METADATA_LIMIT (8U*1024U*1024U)
#define EFI_HII_IMAGE_VIEW_LIMIT (32U*1024U*1024U)

typedef struct efi_hii_image_snapshot{
	list node;
	efi_memory_region*region;
	efi_image_input image;
	uintn_t handle;
	unsigned id;
}efi_hii_image_snapshot;

typedef struct efi_hii_palette_view{
	const uint8_t*bytes;
	size_t colors;
}efi_hii_palette_view;

typedef struct efi_hii_image_view{
	const uint8_t*block;
	const uint8_t*pixels;
	size_t block_size;
	size_t size;
	size_t stride;
	uint16_t width;
	uint16_t height;
	uint16_t alias;
	uint8_t bits;
	uint8_t type;
	uint8_t palette;
	bool transparent;
}efi_hii_image_view;

typedef struct efi_hii_image_package{
	const uint8_t*bytes;
	size_t size;
	size_t image_start;
	size_t image_end;
	size_t palette_start;
	size_t palette_end;
	efi_hii_palette_view*palettes;
	size_t palette_count;
	efi_hii_image_view*images;
	size_t count;
	size_t capacity;
}efi_hii_image_package;

/* Views borrow the validated raw package; keep its owner pinned until they are released. */
extern efi_status efi_hii_image_package_parse(const uint8_t*bytes,size_t size,efi_hii_image_package*package);
extern efi_status efi_hii_images_parse(const uint8_t*bytes,size_t size,efi_hii_image_package*package);
extern void efi_hii_image_package_free(efi_hii_image_package*package);
extern const efi_hii_image_view*efi_hii_image_find(const efi_hii_image_package*package,unsigned id);
extern unsigned efi_hii_image_index(const efi_hii_image_view*image,size_t x,size_t y);
extern efi_status efi_hii_image_pixels(const efi_hii_image_package*package,const efi_hii_image_view*image,efi_image_input*out);
extern efi_status efi_hii_image_read(efi_hii_database*state,uintn_t address,efi_image_input*image);
extern efi_status efi_hii_image_get_pixels(efi_hii_list*record,unsigned id,efi_image_input*image);
extern efi_status efi_hii_image_method(efi_provider_call*call,efi_hii_database*state,unsigned method,const uint64_t*args);
extern void efi_hii_image_views_clear(efi_domain*domain,void*state);
extern efi_status efi_hii_image_draw(
	efi_provider_call*call,efi_hii_database*state,const efi_image_input*image,uint32_t flags,uintn_t output,uintn_t x,uintn_t y
);
/* A deferred screen call owns result_data once transferred becomes true. */
extern efi_status efi_hii_image_draw_masked(
	efi_provider_call*call,efi_hii_database*state,const efi_image_input*image,const uint8_t*coverage,uint32_t flags,
	uintn_t output,uintn_t x,uintn_t y,efi_status(*result)(efi_domain*,void*,efi_status),void*result_data,bool*transferred
);
extern efi_status efi_hii_image_replace(efi_hii_list*record,unsigned id,const efi_image_input*image,uint8_t**bytes,size_t*size,unsigned*new_id);
extern efi_status efi_hii_image_snapshot_emit(efi_hii_database*state,uintn_t handle,unsigned id,const efi_image_input*image,uintn_t output);
extern efi_status efi_hii_image_ex_method(efi_provider_call*call,efi_hii_database*state,unsigned method,const uint64_t*args);
extern efi_status efi_hii_decoder_method(efi_hii_database*state,unsigned method,const uint64_t*args);
extern efi_status efi_hii_decoder_external(
	efi_provider_call*call,efi_hii_database*state,const efi_hii_image_view*view,uintn_t handle,unsigned id,unsigned method,const uint64_t*args
);

#endif
