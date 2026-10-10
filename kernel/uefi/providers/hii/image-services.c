/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-private.h"

efi_status efi_hii_image_read(efi_hii_database*state,uintn_t address,efi_image_input*image){
	efi_image_input input;
	if(mm_copy_from_user(state->domain->mm,&input,address,sizeof(input)))return EFI_INVALID_PARAMETER;
	if(!input.width||!input.height||!input.bitmap||(input.flags&~EFI_IMAGE_TRANSPARENT))return EFI_INVALID_PARAMETER;
	size_t count=(size_t)input.width*input.height;
	if(count>EFI_HII_IMAGE_PIXEL_LIMIT)return EFI_OUT_OF_RESOURCES;
	size_t size=count*sizeof(*input.bitmap);
	if(!efi_provider_user_range(state->domain->mm,(uintn_t)input.bitmap,size,VM_READ))return EFI_INVALID_PARAMETER;
	efi_graphics_output_blt_pixel*pixels=malloc(size);
	if(!pixels)return EFI_OUT_OF_RESOURCES;
	if(mm_copy_from_user(state->domain->mm,pixels,(uintn_t)input.bitmap,size)){
		free(pixels);
		return EFI_INVALID_PARAMETER;
	}
	input.bitmap=pixels;
	*image=input;
	return EFI_SUCCESS;
}

efi_status efi_hii_image_get_pixels(efi_hii_list*record,unsigned id,efi_image_input*image){
	if(!id)return EFI_INVALID_PARAMETER;
	efi_hii_image_package package={0};
	efi_status status=efi_hii_images_parse(record->bytes,record->size,&package);
	if(status==EFI_SUCCESS){
		const efi_hii_image_view*view=efi_hii_image_find(&package,id);
		status=EFI_NOT_FOUND;
		if(view)status=efi_hii_image_pixels(&package,view,image);
	}
	efi_hii_image_package_free(&package);
	return status;
}

efi_status efi_hii_image_snapshot_emit(efi_hii_database*state,uintn_t handle,unsigned id,const efi_image_input*image,uintn_t output){
	if(!efi_hii_output(state,output,sizeof(efi_image_input)))return EFI_INVALID_PARAMETER;
	efi_status status=EFI_SUCCESS;
	size_t bytes=(size_t)image->width*image->height*sizeof(*image->bitmap);
	efi_hii_image_snapshot*found=NULL;
	for(list*l=list_first(state->image_views);l;l=list_next(l)){
		container_val(view,l,efi_hii_image_snapshot,node);
		if(view->handle!=handle||view->id!=id||view->image.width!=image->width||view->image.height!=image->height||
			view->image.flags!=image->flags)continue;
		if(!memcmp(mm_pinned_data(view->region->memory),image->bitmap,bytes)){
			found=view;
			break;
		}
	}
	if(!found){
		size_t allocation=PAGE_SIZE;
		while(allocation<bytes)allocation*=2;
		if(allocation>EFI_HII_IMAGE_VIEW_LIMIT-state->image_view_bytes){
			status=EFI_OUT_OF_RESOURCES;
			goto done;
		}
		found=zalloc(sizeof(*found));
		if(!found){
			status=EFI_OUT_OF_RESOURCES;
			goto done;
		}
		status=efi_domain_allocate_region(state->domain,efi_bs_data,bytes,VM_READ,&found->region);
		if(status!=EFI_SUCCESS){
			free(found);
			goto done;
		}
		memcpy(mm_pinned_data(found->region->memory),image->bitmap,bytes);
		found->image=*image;
		found->image.bitmap=(void*)mm_pinned_phys(found->region->memory);
		found->handle=handle;
		found->id=id;
		state->image_view_bytes+=allocation;
		list_obj_add(&state->image_views,&found->node);
	}
	if(mm_copy_to_user(state->domain->mm,output,&found->image,sizeof(found->image)))status=EFI_INVALID_PARAMETER;
done:
	return status;
}

static efi_status image_get(efi_hii_database*state,efi_hii_list*record,unsigned id,uintn_t output){
	if(!efi_hii_output(state,output,sizeof(efi_image_input)))return EFI_INVALID_PARAMETER;
	efi_image_input image={0};
	efi_status status=efi_hii_image_get_pixels(record,id,&image);
	if(status==EFI_SUCCESS)status=efi_hii_image_snapshot_emit(state,record->handle,id,&image,output);
	free(image.bitmap);
	return status;
}

static efi_status image_change(efi_provider_call*call,efi_hii_database*state,efi_hii_list*record,unsigned method,const uint64_t*args){
	if(record->mutation)return EFI_ACCESS_DENIED;
	bool adding=method==EFI_HII_NEW_IMAGE;
	if(adding&&!efi_hii_output(state,args[2],sizeof(efi_image_id)))return EFI_INVALID_PARAMETER;
	unsigned id=adding?0:(uint16_t)args[2];
	if(!adding&&!id)return EFI_INVALID_PARAMETER;
	efi_image_input image={0};
	efi_status status=efi_hii_image_read(state,args[3],&image);
	uint8_t*bytes=NULL;
	size_t size=0;
	unsigned output=0;
	if(status!=EFI_SUCCESS)goto done;
	status=efi_hii_image_replace(record,id,&image,&bytes,&size,&output);
	if(status!=EFI_SUCCESS)goto done;
	const uint8_t*new_package=NULL;
	size_t new_size=0;
	bool existed=false;
	for(size_t at=sizeof(efi_hii_package_list_header);at<record->size-sizeof(uint32_t);at+=efi_hii_package_size(record->bytes+at))
		if(efi_hii_package_type(record->bytes+at)==EFI_HII_PACKAGE_IMAGES)existed=true;
	if(!existed)for(size_t at=sizeof(efi_hii_package_list_header);at<size-sizeof(uint32_t);at+=efi_hii_package_size(bytes+at)){
		if(efi_hii_package_type(bytes+at)==EFI_HII_PACKAGE_IMAGES){
			new_package=bytes+at;
			new_size=efi_hii_package_size(new_package);
		}
	}
	if(adding){
		efi_image_id result=output;
		if(mm_copy_to_user(state->domain->mm,args[2],&result,sizeof(result))){
			status=EFI_INVALID_PARAMETER;
			goto done;
		}
	}
	status=efi_hii_publish_packages(call,state,record,&bytes,size,new_package,new_size,EFI_HII_NEW_IMAGE);
done:
	free(image.bitmap);
	free(bytes);
	return status;
}

efi_status efi_hii_image_method(efi_provider_call*call,efi_hii_database*state,unsigned method,const uint64_t*args){
	efi_image_input image={0};
	if(method==EFI_HII_DRAW_IMAGE){
		efi_status status=efi_hii_image_read(state,args[2],&image);
		if(status==EFI_SUCCESS)status=efi_hii_image_draw(call,state,&image,args[1],args[3],args[4],args[5]);
		free(image.bitmap);
		return status;
	}
	uintn_t handle=method==EFI_HII_DRAW_IMAGE_ID?args[2]:args[1];
	if(!handle)return EFI_INVALID_PARAMETER;
	efi_hii_list*record=efi_hii_list_find(state,handle);
	if(!record)return EFI_NOT_FOUND;
	if(method==EFI_HII_NEW_IMAGE||method==EFI_HII_SET_IMAGE)return image_change(call,state,record,method,args);
	if(method==EFI_HII_GET_IMAGE)return image_get(state,record,(uint16_t)args[2],args[3]);
	if(method!=EFI_HII_DRAW_IMAGE_ID)return EFI_UNSUPPORTED;
	efi_status status=efi_hii_image_get_pixels(record,(uint16_t)args[3],&image);
	if(status==EFI_SUCCESS)status=efi_hii_image_draw(call,state,&image,args[1],args[4],args[5],args[6]);
	free(image.bitmap);
	return status;
}

void efi_hii_image_views_clear(efi_domain*domain,void*data){
	efi_hii_database*state=data;
	while(state->image_views){
		container_val(view,list_first(state->image_views),efi_hii_image_snapshot,node);
		list_obj_strip(&state->image_views,&view->node);
		(void)efi_domain_release_region(domain,view->region);
		free(view);
	}
	state->image_view_bytes=0;
}
