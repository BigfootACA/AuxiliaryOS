//
// Created by bigfoot on 2023/6/7.
//

#include"uefi_loader.h"

static bool uefi_out_flush(
	log_level level cdecl_attr_unused,
	const char*str,
	size_t len,
	void*data
){
	char16*buffer;
	efi_status st;
	size_t length,i;
	efi_simple_text_output_protocol*out=data;
	if(unlikely(!data||!str||len<=0))return false;
	if(unlikely(!out||!out->output_string))return false;
	length=(len+1)*sizeof(char16);
	if(unlikely(!(buffer=zalloc(length))))return false;
	for(i=0;i<len;i++)buffer[i]=str[i];
	st=out->output_string(out,buffer);
	free(buffer);
	return likely(!efi_error(st));
}

int uefi_loader_output_register(
	efi_simple_text_output_protocol*out,
	const char*name,
	log_level level
){
	if(unlikely(!out||!name))RET(EINVAL);
	log_backend*e=log_register_flush_cb(name,level,uefi_out_flush,out);
	return e?0:errno;
}
