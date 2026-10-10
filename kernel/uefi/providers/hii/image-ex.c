/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-private.h"

efi_status efi_hii_image_ex_method(efi_provider_call*call,efi_hii_database*state,unsigned method,const uint64_t*args){
	switch(method){
		case EFI_HII_NEW_IMAGE_EX:return efi_hii_image_method(call,state,EFI_HII_NEW_IMAGE,args);
		case EFI_HII_SET_IMAGE_EX:return efi_hii_image_method(call,state,EFI_HII_SET_IMAGE,args);
		case EFI_HII_DRAW_IMAGE_EX:return efi_hii_image_method(call,state,EFI_HII_DRAW_IMAGE,args);
		default:break;
	}
	bool drawing=method==EFI_HII_DRAW_IMAGE_ID_EX,info=method==EFI_HII_GET_IMAGE_INFO_EX;
	uintn_t handle=drawing?args[2]:args[1],output=drawing?args[4]:args[3];
	unsigned id=(uint16_t)(drawing?args[3]:args[2]);
	if(!handle||!id||!efi_hii_output(state,output,info?sizeof(efi_image_output):drawing?sizeof(uintn_t):sizeof(efi_image_input)))
		return EFI_INVALID_PARAMETER;
	efi_hii_list*record=efi_hii_list_find(state,handle);
	if(!record)return EFI_NOT_FOUND;
	efi_hii_image_package package={0};
	efi_status status=efi_hii_images_parse(record->bytes,record->size,&package);
	if(status!=EFI_SUCCESS)goto done;
	const efi_hii_image_view*view=efi_hii_image_find(&package,id);
	if(!view){
		status=EFI_NOT_FOUND;
		goto done;
	}
	efi_image_input pixels={0};
	if(info){
		efi_image_output geometry={.width=view->width,.height=view->height};
		if(view->type==EFI_HII_IIBT_IMAGE_PNG||view->type==EFI_HII_IIBT_IMAGE_JPEG){
			inspected_image inspected={0};
			image_encoding encoding=view->type==EFI_HII_IIBT_IMAGE_PNG?IMAGE_ENCODING_PNG:IMAGE_ENCODING_JPEG;
			int error=image_inspect(view->pixels,view->size,encoding,EFI_HII_IMAGE_PIXEL_LIMIT,&inspected);
			status=error?EFI_UNSUPPORTED:EFI_SUCCESS;
			if(encoding==IMAGE_ENCODING_JPEG&&(inspected.progressive||inspected.channels==4))status=EFI_UNSUPPORTED;
			geometry.width=inspected.width;
			geometry.height=inspected.height;
		}
		if(status==EFI_SUCCESS&&mm_copy_to_user(state->domain->mm,output,&geometry,sizeof(geometry)))status=EFI_INVALID_PARAMETER;
	}else{
		status=efi_hii_image_pixels(&package,view,&pixels);
		if(status==EFI_SUCCESS){
			if(drawing)status=efi_hii_image_draw(call,state,&pixels,args[1],output,args[5],args[6]);
			else status=efi_hii_image_snapshot_emit(state,handle,id,&pixels,output);
		}
		free(pixels.bitmap);
	}
	if(status==EFI_UNSUPPORTED)status=efi_hii_decoder_external(call,state,view,handle,id,method,args);
done:
	efi_hii_image_package_free(&package);
	return status;
}
