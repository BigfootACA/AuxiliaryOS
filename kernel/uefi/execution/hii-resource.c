/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include<kernel/task/pe-resource.h>
#include<efi/protocols/hii_package_list.h>

bool efi_hii_package_list_valid(const void*data,size_t capacity,size_t*out){
	if(!data||!out||capacity<sizeof(efi_hii_package_list_header)+sizeof(efi_hii_package_header))return false;
	efi_hii_package_list_header list;
	memcpy(&list,data,sizeof(list));
	if(list.length<sizeof(list)+sizeof(efi_hii_package_header)||list.length>capacity)return false;
	size_t at=sizeof(list);
	while(at<list.length){
		uint32_t word;
		if(sizeof(word)>list.length-at)return false;
		memcpy(&word,(const uint8_t*)data+at,sizeof(word));
		uint32_t size=word&EFI_HII_PACKAGE_LENGTH_MASK,type=word>>EFI_HII_PACKAGE_TYPE_SHIFT;
		if(size<sizeof(word)||size>list.length-at||type==EFI_HII_PACKAGE_TYPE_ALL)return false;
		if(type==EFI_HII_PACKAGE_TYPE_GUID&&size<sizeof(word)+sizeof(efi_guid))return false;
		if(type==EFI_HII_PACKAGE_END){
			if(size!=sizeof(word)||at+size!=list.length)return false;
			*out=list.length;
			return true;
		}
		at+=size;
	}
	return false;
}

int efi_image_hii_prepare(efi_image_record*record,const pe_image*image){
	static const uint16_t type[]={'H','I','I'};
	pe_resource_data resource;
	void*backing=(void*)mm_phys_to_virt(record->base);
	int r=pe_image_resource_find(image,backing,image->size,type,ARRAY_SIZE(type),&resource);
	if(r==ENOENT)return 0;
	if(r)return r;
	size_t size=0;
	if(!efi_hii_package_list_valid((uint8_t*)backing+resource.virtual_address,resource.size,&size))return ENOEXEC;
	record->hii_resource=record->base+resource.virtual_address;
	record->hii_size=size;
	return 0;
}
