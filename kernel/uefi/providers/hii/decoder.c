/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-private.h"

static efi_status source_read(efi_hii_database*state,uintn_t address,size_t size,uint8_t**bytes,image_encoding*encoding){
	if(!address||!size)return EFI_INVALID_PARAMETER;
	if(size>EFI_HII_DATABASE_LIST_LIMIT)return EFI_OUT_OF_RESOURCES;
	if(!efi_provider_user_range(state->domain->mm,address,size,VM_READ))return EFI_INVALID_PARAMETER;
	uint8_t*copy=malloc(size);
	if(!copy)return EFI_OUT_OF_RESOURCES;
	if(mm_copy_from_user(state->domain->mm,copy,address,size)){
		free(copy);
		return EFI_INVALID_PARAMETER;
	}
	if(size>=8&&!memcmp(copy,"\x89PNG\r\n\x1a\n",8))*encoding=IMAGE_ENCODING_PNG;
	else if(size>=2&&copy[0]==0xff&&copy[1]==0xd8)*encoding=IMAGE_ENCODING_JPEG;
	else{
		free(copy);
		return EFI_UNSUPPORTED;
	}
	*bytes=copy;
	return EFI_SUCCESS;
}

static efi_status decoder_info(efi_hii_database*state,const uint64_t*args,const uint8_t*bytes,image_encoding encoding){
	inspected_image inspected={0};
	int error=image_inspect(bytes,args[2],encoding,EFI_HII_IMAGE_PIXEL_LIMIT,&inspected);
	if(error)return error==ENOMEM?EFI_OUT_OF_RESOURCES:EFI_INVALID_PARAMETER;
	efi_image_decoder_png_info info={0};
	static const efi_guid png=EFI_HII_IMAGE_DECODER_NAME_PNG_GUID,jpeg=EFI_HII_IMAGE_DECODER_NAME_JPEG_GUID;
	info.header.decoder=encoding==IMAGE_ENCODING_PNG?png:jpeg;
	info.header.size=sizeof(info);
	info.header.width=inspected.width;
	info.header.height=inspected.height;
	info.header.color=EFI_IMAGE_DECODER_RGB;
	if(inspected.channels==4)info.header.color=encoding==IMAGE_ENCODING_PNG?EFI_IMAGE_DECODER_RGBA:EFI_IMAGE_DECODER_CMYK;
	info.header.depth=inspected.depth;
	if(encoding==IMAGE_ENCODING_PNG)info.channels=inspected.channels;
	else info.channels=(inspected.progressive?EFI_IMAGE_JPEG_PROGRESSIVE:0)|(inspected.interlaced?EFI_IMAGE_JPEG_INTERLACED:0);
	uintn_t output=0;
	efi_status status=efi_domain_allocate_pool(state->domain,efi_bs_data,sizeof(info),&output);
	if(status!=EFI_SUCCESS)return status;
	if(mm_copy_to_user(state->domain->mm,output,&info,sizeof(info))||mm_copy_to_user(state->domain->mm,args[3],&output,sizeof(output))){
		(void)efi_domain_free_pool(state->domain,output);
		return EFI_INVALID_PARAMETER;
	}
	return EFI_SUCCESS;
}

static efi_status decoder_decode(efi_hii_database*state,const uint64_t*args,const uint8_t*bytes,image_encoding encoding){
	if(args[4]>1)return EFI_INVALID_PARAMETER;
	decoded_image decoded={0};
	int error=image_decode(bytes,args[2],encoding,EFI_HII_IMAGE_PIXEL_LIMIT,&decoded);
	if(error)return error==ENOMEM?EFI_OUT_OF_RESOURCES:error==ENOTSUP?EFI_UNSUPPORTED:EFI_INVALID_PARAMETER;
	uintn_t address=0,metadata=0,bitmap=0;
	efi_image_output destination={0};
	efi_status status=EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(state->domain->mm,&address,args[3],sizeof(address)))goto done;
	if(address){
		if(mm_copy_from_user(state->domain->mm,&destination,address,sizeof(destination)))goto done;
		if(!destination.width||!destination.height||!destination.image.bitmap)goto done;
	}else{
		destination.width=decoded.width;
		destination.height=decoded.height;
		status=efi_domain_allocate_pool(state->domain,efi_bs_data,(size_t)decoded.width*decoded.height*4,&bitmap);
		if(status!=EFI_SUCCESS)goto done;
		status=efi_domain_allocate_pool(state->domain,efi_bs_data,sizeof(destination),&metadata);
		if(status!=EFI_SUCCESS)goto done;
		destination.image.bitmap=(void*)bitmap;
	}
	size_t width=MIN(destination.width,decoded.width),height=MIN(destination.height,decoded.height);
	uintn_t target=(uintn_t)destination.image.bitmap;
	uint32_t permissions=VM_WRITE|(args[4]?VM_READ:0);
	for(size_t row=0;row<height;row++){
		uintn_t start=target+row*destination.width*4;
		if(start<target||!efi_provider_user_range(state->domain->mm,start,width*4,permissions)){
			status=EFI_INVALID_PARAMETER;
			goto done;
		}
	}
	efi_graphics_output_blt_pixel*line=malloc(width*sizeof(*line));
	if(!line){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	status=EFI_SUCCESS;
	for(size_t row=0;row<height;row++){
		uintn_t start=target+row*destination.width*4;
		if(args[4]&&mm_copy_from_user(state->domain->mm,line,start,width*4)){
			status=EFI_INVALID_PARAMETER;
			break;
		}
		for(size_t x=0;x<width;x++){
			const uint8_t*rgba=decoded.pixels+(row*decoded.width+x)*4;
			unsigned alpha=args[4]?rgba[3]:UINT8_MAX;
			if(alpha==UINT8_MAX)line[x]=(efi_graphics_output_blt_pixel){rgba[2],rgba[1],rgba[0],0};
			else{
				line[x].red=(rgba[0]*alpha+line[x].red*(255-alpha)+127)/255;
				line[x].green=(rgba[1]*alpha+line[x].green*(255-alpha)+127)/255;
				line[x].blue=(rgba[2]*alpha+line[x].blue*(255-alpha)+127)/255;
				line[x].reserved=0;
			}
		}
		if(mm_copy_to_user(state->domain->mm,start,line,width*4)){
			status=EFI_INVALID_PARAMETER;
			break;
		}
	}
	free(line);
	if(status==EFI_SUCCESS&&metadata){
		if(mm_copy_to_user(state->domain->mm,metadata,&destination,sizeof(destination))||
			mm_copy_to_user(state->domain->mm,args[3],&metadata,sizeof(metadata)))status=EFI_INVALID_PARAMETER;
	}
done:
	if(status!=EFI_SUCCESS){
		if(bitmap)(void)efi_domain_free_pool(state->domain,bitmap);
		if(metadata)(void)efi_domain_free_pool(state->domain,metadata);
	}
	image_decode_release(&decoded);
	return status;
}

efi_status efi_hii_decoder_method(efi_hii_database*state,unsigned method,const uint64_t*args){
	if(method==EFI_HII_DECODER_GET_NAME){
		if(!efi_hii_output(state,args[1],sizeof(uintn_t))||!efi_hii_output(state,args[2],sizeof(uint16_t)))return EFI_INVALID_PARAMETER;
		uint16_t count=2;
		if(mm_copy_to_user(state->domain->mm,args[1],&state->decoder_names,sizeof(uintn_t))||
			mm_copy_to_user(state->domain->mm,args[2],&count,sizeof(count)))return EFI_INVALID_PARAMETER;
		return EFI_SUCCESS;
	}
	if(!efi_hii_output(state,args[3],sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
	uint8_t*bytes=NULL;
	image_encoding encoding;
	efi_status status=source_read(state,args[1],args[2],&bytes,&encoding);
	if(status!=EFI_SUCCESS)return status;
	if(method==EFI_HII_DECODER_GET_INFO)status=decoder_info(state,args,bytes,encoding);
	else if(method==EFI_HII_DECODER_DECODE)status=decoder_decode(state,args,bytes,encoding);
	else status=EFI_UNSUPPORTED;
	free(bytes);
	return status;
}
