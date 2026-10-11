/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"config-private.h"

efi_status efi_hii_config_alt(efi_hii_database*state,const uint64_t*args){
	if(!efi_hii_output(state,args[6],sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
	efi_guid guid;
	uint16_t alt=0;
	if((args[2]&&mm_copy_from_user(state->domain->mm,&guid,args[2],sizeof(guid)))||
		(args[5]&&mm_copy_from_user(state->domain->mm,&alt,args[5],sizeof(alt))))return EFI_INVALID_PARAMETER;
	char16*name=NULL,*text=NULL;
	void*path=NULL;
	size_t path_size=0,units=0,count=0;
	efi_status status=efi_hii_config_read(state,args[1],&text,&units);
	if(status!=EFI_SUCCESS)return status;
	if(args[3]&&(status=efi_hii_config_read(state,args[3],&name,&count))!=EFI_SUCCESS)goto done;
	if(args[4]&&(status=efi_protocol_read_path(state->domain,args[4],&path,&path_size))!=EFI_SUCCESS)goto done;
	status=EFI_NOT_FOUND;
	for(size_t at=0;at<units;){
		efi_hii_config_header header={0};
		size_t error=0;
		status=efi_hii_config_header_read(text,units,at,&header,&error);
		if(status==EFI_SUCCESS)status=efi_hii_config_body(text,&header,true,&error);
		if(status!=EFI_SUCCESS){
			efi_hii_config_header_free(&header);
			break;
		}
		bool match=(!args[2]||!memcmp(&header.guid,&guid,sizeof(guid)))&&(!name||!wcscmp(header.name,name))&&
			(!path||(header.path_size==path_size&&!memcmp(header.path,path,path_size)))&&
			(args[5]?(header.alternate&&header.alt==alt):!header.alternate);
		if(match){
			efi_hii_config_buffer result={0};
			status=efi_hii_config_append(&result,text+at,header.body-at);
			if(status==EFI_SUCCESS)status=efi_hii_config_append(&result,text+header.content,header.end-header.content);
			if(status==EFI_SUCCESS)status=efi_hii_config_emit(state,result.text,result.units,args[6]);
			free(result.text);
			efi_hii_config_header_free(&header);
			break;
		}
		at=header.end<units?header.end+1:units;
		efi_hii_config_header_free(&header);
		status=EFI_NOT_FOUND;
	}
done:
	free(path);
	free(name);
	free(text);
	return status;
}
