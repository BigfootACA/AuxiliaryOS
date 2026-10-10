/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-private.h"
#include<image-decode.h>

unsigned efi_hii_image_index(const efi_hii_image_view*image,size_t x,size_t y){
	const uint8_t*row=image->pixels+y*image->stride;
	if(image->bits==1)return (row[x/8]>>(7-x%8))&1;
	if(image->bits==4)return (row[x/2]>>(x%2?0:4))&0xf;
	return row[x];
}

efi_status efi_hii_image_pixels(const efi_hii_image_package*package,const efi_hii_image_view*image,efi_image_input*out){
	if(!package||!image||!out)return EFI_INVALID_PARAMETER;
	if(image->type==EFI_HII_IIBT_IMAGE_JPEG||image->type==EFI_HII_IIBT_IMAGE_PNG){
		decoded_image decoded={0};
		image_encoding encoding=image->type==EFI_HII_IIBT_IMAGE_PNG?IMAGE_ENCODING_PNG:IMAGE_ENCODING_JPEG;
		int error=image_decode(image->pixels,image->size,encoding,EFI_HII_IMAGE_PIXEL_LIMIT,&decoded);
		if(error)return error==ENOMEM?EFI_OUT_OF_RESOURCES:error==ENOTSUP?EFI_UNSUPPORTED:EFI_COMPROMISED_DATA;
		bool transparent=false;
		for(size_t i=0;i<(size_t)decoded.width*decoded.height;i++){
			uint8_t*pixel=decoded.pixels+i*4,red=pixel[0];
			if(!pixel[3]){
				pixel[0]=pixel[1]=pixel[2]=0;
				transparent=true;
			}else{
				pixel[0]=pixel[2];
				pixel[2]=red;
			}
			pixel[3]=0;
		}
		*out=(efi_image_input){transparent?EFI_IMAGE_TRANSPARENT:0,decoded.width,decoded.height,(void*)decoded.pixels};
		return EFI_SUCCESS;
	}
	if(!image->width||!image->height||(size_t)image->width*image->height>EFI_HII_IMAGE_PIXEL_LIMIT)return EFI_INVALID_PARAMETER;
	size_t count=(size_t)image->width*image->height;
	efi_graphics_output_blt_pixel*pixels=calloc(count,sizeof(*pixels));
	if(!pixels)return EFI_OUT_OF_RESOURCES;
	for(size_t y=0;y<image->height;y++)for(size_t x=0;x<image->width;x++){
		const uint8_t*rgb;
		if(image->bits==24)rgb=image->pixels+y*image->stride+x*sizeof(efi_hii_rgb_pixel);
		else{
			unsigned index=efi_hii_image_index(image,x,y);
			if(image->transparent&&!index)continue;
			rgb=package->palettes[image->palette-1].bytes+index*sizeof(efi_hii_rgb_pixel);
		}
		pixels[y*image->width+x]=(efi_graphics_output_blt_pixel){rgb[0],rgb[1],rgb[2],0};
	}
	*out=(efi_image_input){image->transparent?EFI_IMAGE_TRANSPARENT:0,image->width,image->height,pixels};
	return EFI_SUCCESS;
}
