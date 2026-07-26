//
// Created by bigfoot on 2023/6/7.
//

#define TAG "uefi-image"
#include"uefi_loader.h"
#include<efi/protocols/loaded_image.h>
#include<kernel/cmdline.h>

static efi_simple_file_system_protocol*fs=NULL;

bool uefi_loader_parse_image(
	efi_handle hand,
	efi_system_table*st
){
	char*ret;
	efi_status status;
	efi_boot_services*bs;
	efi_loaded_image_protocol*li=NULL;
	if(unlikely(!st||!(bs=st->boot_services)))return false;
	if(unlikely(!bs->open_proto))return false;
	status=bs->open_proto(
		hand,&gEfiLoadedImageProtocolGuid,
		(void**)&li,hand,NULL,
		EFI_OPEN_PROTOCOL_GET_PROTOCOL
	);
	if(unlikely(efi_error(status)))
		EDONE(log_warn("open loaded image failed: %s",efi_strerr));
	if(unlikely(li->image_base!=&kernel_start))
		EDONE(log_warn("image base mismatch"));
	size_t kl=(void*)&kernel_end-(void*)&kernel_start;
	if(unlikely(li->image_size<kl))
		EDONE(log_warn("image size mismatch"));
	if(
		li->load_options&&li->load_options_size>0&&
		likely((ret=ustr2astrna(li->load_options,li->load_options_size)))
	){
		if(ret[0]){
			log_info("Command line from load options: %s",ret);
			cmdline_append(ret,0);
		}
		free(ret);
	}
	status=bs->handle_proto(li->device_handle,&gEfiSimpleFileSystemProtocolGuid,(void**)&fs);
	if(unlikely(efi_error(status)))log_warn("open kernel device fs failed: %s",efi_strerr);
	return true;
	done:
	return false;
}

efi_file_protocol*uefi_loader_get_root(void){
	efi_file_protocol*file=NULL;
	if(!fs)return NULL;
	fs->open_volume(fs,&file);
	return file;
}
