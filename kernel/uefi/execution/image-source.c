/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"

#define EFI_IMAGE_SOURCE_LIMIT (64U*1024U*1024U)

typedef struct efi_image_source{
	void*data;
	size_t size;
}efi_image_source;

static int read_source(void*context,uint64_t offset,void*buffer,size_t size){
	efi_image_source*source=context;
	if(offset>source->size||size>source->size-offset)return ENOEXEC;
	memcpy(buffer,(uint8_t*)source->data+offset,size);
	return 0;
}

static int append_file_node(const uint8_t*bytes,size_t size,char*name,size_t*at){
	if(size<sizeof(char16)||size%sizeof(char16))return EINVAL;
	for(size_t off=0;off<size;off+=sizeof(char16)){
		uint16_t unit;
		memcpy(&unit,bytes+off,sizeof(unit));
		if(!unit)return off+sizeof(unit)==size?0:EINVAL;
		uint32_t code=unit;
		if(unit>=0xD800&&unit<=0xDBFF){
			uint16_t low;
			if(size-off<2*sizeof(unit))return EILSEQ;
			off+=sizeof(unit);
			memcpy(&low,bytes+off,sizeof(low));
			if(low<0xDC00||low>0xDFFF)return EILSEQ;
			code=0x10000+((unit-0xD800)<<10)+(low-0xDC00);
		}else if(unit>=0xDC00&&unit<=0xDFFF)return EILSEQ;
		if(code=='\\')code='/';
		unsigned length=code<0x80?1:code<0x800?2:code<0x10000?3:4;
		if(length>=FILE_PATH_MAX-*at)return ENAMETOOLONG;
		if(length==1)name[(*at)++]=code;
		else{
			name[(*at)++]=(uint8_t)((0xFFU<<(8-length))|(code>>(6*(length-1))));
			for(unsigned i=length-1;i>0;i--)name[(*at)++]=0x80|((code>>(6*(i-1)))&0x3F);
		}
	}
	return EINVAL;
}

/* A FilePath-only path addresses the bootstrap VFS namespace. */
static efi_status read_path_file(const void*path,size_t size,efi_image_source*source){
	char name[FILE_PATH_MAX];
	size_t at=0;
	for(size_t offset=0;offset<size;){
		efi_device_path_protocol node;
		memcpy(&node,(const uint8_t*)path+offset,sizeof(node));
		if(node.type==DEVICE_PATH_TYPE_END){
			if(node.sub_type!=DEVICE_PATH_SUB_TYPE_END)return EFI_NOT_FOUND;
			break;
		}
		if(node.type!=MEDIA_DEVICE_PATH||node.sub_type!=MEDIA_FILEPATH_DP)return EFI_NOT_FOUND;
		int r=append_file_node((const uint8_t*)path+offset+sizeof(node),node.length-sizeof(node),name,&at);
		if(r)return EFI_INVALID_PARAMETER;
		offset+=node.length;
	}
	if(!at)return EFI_NOT_FOUND;
	name[at]=0;
	if(name[0]!='/')return EFI_NOT_FOUND;
	file*f=NULL;
	int r=file_open(NULL,&f,name,FILE_ROX);
	if(r)return r==ENOMEM?EFI_OUT_OF_RESOURCES:EFI_NOT_FOUND;
	r=file_get_size(f,&source->size);
	if(!r&&source->size>EFI_IMAGE_SOURCE_LIMIT)r=E2BIG;
	if(!r)r=file_read_all(f,&source->data,&source->size);
	file_unref(f);
	if(r)return r==ENOMEM||r==E2BIG?EFI_OUT_OF_RESOURCES:EFI_LOAD_ERROR;
	return EFI_SUCCESS;
}

efi_status efi_service_image_load(efi_execution*image,const uint64_t*args){
	efi_domain*domain=image->domain;
	efi_image_record*parent,*record=NULL;
	void*path=NULL;
	size_t path_size=0;
	efi_image_source source={0};
	pe_image pe={0};
	efi_status status=EFI_INVALID_PARAMETER;
	if(!efi_service_protocol_output(domain->mm,args[5],sizeof(uintn_t)))return status;
	if(!(parent=efi_image_find_get(domain,args[1])))return status;
	if(args[2]){
		status=efi_protocol_read_path(domain,args[2],&path,&path_size);
		if(status!=EFI_SUCCESS)goto done;
	}
	if(args[3]){
		status=EFI_INVALID_PARAMETER;
		if(!args[4])goto done;
		if(args[4]>EFI_IMAGE_SOURCE_LIMIT){
			status=EFI_OUT_OF_RESOURCES;
			goto done;
		}
		source.size=args[4];
		if(!(source.data=malloc(source.size))){
			status=EFI_OUT_OF_RESOURCES;
			goto done;
		}
		if(mm_copy_from_user(domain->mm,source.data,args[3],source.size)){
			status=EFI_INVALID_PARAMETER;
			goto done;
		}
	}else{
		if(!path){
			status=EFI_NOT_FOUND;
			goto done;
		}
		status=read_path_file(path,path_size,&source);
		if(status!=EFI_SUCCESS)goto done;
	}
	pe_reader reader={.read=read_source,.context=&source,.size=source.size};
	int r=pe_image_parse(&reader,&pe);
	if(!r)r=efi_image_materialize(domain,&reader,&pe,args[1],&record);
	if(!r)r=efi_image_publish(record,path,path_size,NULL,0);
	if(r){
		status=r==ENOMEM?EFI_OUT_OF_RESOURCES:r==ENOTSUP?EFI_UNSUPPORTED:EFI_LOAD_ERROR;
		goto done;
	}
	uintn_t handle=record->metadata;
	status=mm_copy_to_user(domain->mm,args[5],&handle,sizeof(handle))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
done:
	if(status!=EFI_SUCCESS)efi_image_detach(record);
	efi_image_unref(record);
	efi_image_unref(parent);
	pe_image_close(&pe);
	free(source.data);
	free(path);
	return status;
}
