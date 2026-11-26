//
// Created by bigfoot on 2023/6/7.
//

#define TAG "uefi-image"
#include"uefi_loader.h"
#include<path.h>
#include<efi/protocols/loaded_image.h>
#include<efi/protocols/device_path.h>
#include<efi/guids/file_info.h>
#include<kernel/core/cmdline.h>

static efi_simple_file_system_protocol*fs=NULL;
static blk_boot_partition boot_partition;
static bool boot_partition_valid;

// where a command line is looked for when the firmware supplied none
#define CMDLINE_DEFAULT_PATH "\\cmdline.txt"

size_t uefi_loader_cmdline_line_length(const char*text,size_t size){
	size_t len=0;
	if(!text)return 0;
	while(len<size&&text[len]!='\r'&&text[len]!='\n')len++;
	return len;
}

bool uefi_loader_boot_partition(blk_boot_partition*out){
	if(unlikely(!out||!boot_partition_valid))return false;
	*out=boot_partition;
	return true;
}

bool uefi_loader_parse_boot_path(const efi_device_path_protocol*path,blk_boot_partition*out){
	const efi_device_path_protocol*node=path;
	blk_boot_partition found={0};
	if(!path||!out)return false;
	for(size_t used=0;used+sizeof(*node)<=4096U;){
		if(node->length<sizeof(*node)||node->length>4096U-used)return false;
		if(node->type==DEVICE_PATH_TYPE_END){
			if(!found.scheme)return false;
			*out=found;
			return true;
		}
		if(node->type==MEDIA_DEVICE_PATH&&node->sub_type==MEDIA_HARDDRIVE_DP&&
			node->length>=sizeof(harddrive_device_path)){
			const harddrive_device_path*hd=(const void*)node;
			memzero(&found,sizeof(found));
			found.start_lba=hd->part_start;
			found.size_lba=hd->part_size;
			switch(hd->signature_type){
				case SIGNATURE_TYPE_GUID:
					found.signature_type=BLK_BOOT_SIGNATURE_GUID;
					memcpy(found.signature,hd->signature,
						sizeof(found.signature));
					break;
				case SIGNATURE_TYPE_MBR:
					found.signature_type=BLK_BOOT_SIGNATURE_MBR;
					memcpy(found.signature,hd->signature,4);
					break;
				case NO_DISK_SIGNATURE:break;
				default:return false;
			}
			if(hd->mbr_type==MBR_TYPE_EFI_PARTITION_TABLE_HEADER)
				found.scheme=BLK_PARTITION_GPT;
			else if(hd->mbr_type==MBR_TYPE_PCAT)
				found.scheme=BLK_PARTITION_MBR;
			else return false;
		}else if(node->type==MEDIA_DEVICE_PATH&&node->sub_type==MEDIA_CDROM_DP&&
			node->length>=sizeof(cdrom_device_path)){
			const cdrom_device_path*cd=(const void*)node;
			memzero(&found,sizeof(found));
			found.start_lba=cd->part_start;
			found.size_lba=cd->part_size;
			found.boot_entry=cd->boot_entry;
			found.scheme=BLK_PARTITION_ELTORITO;
		}
		used+=node->length;
		node=(const void*)((const uint8_t*)node+node->length);
	}
	return false;
}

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
	size_t kl=(uintn_t)&kernel_end-(uintn_t)&kernel_start;
	if(unlikely(li->image_size<kl))
		EDONE(log_warn("image size mismatch"));
	efi_device_path_protocol*path=NULL;
	boot_partition_valid=false;
	if(li->device_handle&&!efi_error(bs->handle_proto(li->device_handle,
		&gEfiDevicePathProtocolGuid,(void**)&path)))
		boot_partition_valid=uefi_loader_parse_boot_path(path,&boot_partition);
	if (li->load_options_size > 0) {
		if (unlikely(!li->load_options)) {
			log_warn("LoadOptions size without a buffer");
			goto done;
		}
		void *options = li->load_options;

		if (unlikely(li->load_options_size % sizeof(char16))) {
			log_warn("invalid LoadOptions size: %u",
				 li->load_options_size);
			goto done;
		}
		if (((const char16 *)options)[0]) {
			ret = ustr2astrna((const char16 *)options,
					  li->load_options_size);
			if (unlikely(!ret)) {
				log_warn("cannot decode LoadOptions");
				goto done;
			}
			log_info("Command line from load options: %s", ret);
			cmdline_set(ret, 0);
			free(ret);
		}
	}
	fs = NULL;
	/* Network loaders may supply no device handle or filesystem protocol. */
	if (li->device_handle) {
		status = bs->handle_proto(
			li->device_handle, &gEfiSimpleFileSystemProtocolGuid,
			(void **)&fs
		);
		if (unlikely(efi_error(status))) {
			fs = NULL;
			if (status != efi_unsupported && status != efi_not_found)
				log_warn("open kernel device fs failed: %s",
					 efi_strerr);
		}
	}
	/*
	 * Firmware booting \EFI\BOOT\BOOTAA64.EFI as the removable media default
	 * passes no load options at all, and there is nowhere to type any. A
	 * file next to the loader is the usual way out of that, and it is what
	 * makes an ESP built by hand bootable with a command line.
	 */
	if(cmdline_get_length()==0&&fs){
		size_t len=0;
		char*text=uefi_loader_read_file(st,CMDLINE_DEFAULT_PATH,&len);
		if(text&&len>0){
			size_t count=uefi_loader_cmdline_line_length(text,len);
			if(count){
				char line[256];
				size_t shown=MIN(count,sizeof(line)-1);
				memcpy(line,text,shown);
				line[shown]=0;
				log_info("Command line from %s: %s",CMDLINE_DEFAULT_PATH,line);
				cmdline_append(text,count);
			}
			st->boot_services->free_pages(
				(efi_address){.ptr=text},round_up(len,PAGE_SIZE)/PAGE_SIZE
			);
		}
	}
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

/* An image loaded over the network has no volume; try every other one. */
static efi_status open_on_any_volume(efi_system_table *st, char16 *path,
				     efi_file_protocol **root, efi_file_protocol **file)
{
	efi_boot_services *bs = st->boot_services;
	efi_handle *handles = NULL;
	efi_status status;
	uintn_t count = 0;

	status = bs->locate_handle_buffer(search_by_protocol, &gEfiSimpleFileSystemProtocolGuid,
					  NULL, &count, &handles);
	if (efi_error(status) || !handles)
		return efi_error(status) ? status : efi_not_found;
	status = efi_not_found;
	for (uintn_t i = 0; i < count; i++) {
		efi_simple_file_system_protocol *volume = NULL;

		if (efi_error(bs->handle_proto(handles[i], &gEfiSimpleFileSystemProtocolGuid,
					       (void **)&volume)) || !volume || volume == fs)
			continue;
		*root = NULL;
		if (efi_error(volume->open_volume(volume, root)) || !*root)
			continue;
		status = (*root)->open(*root, file, path, EFI_FILE_MODE_READ, 0);
		if (!efi_error(status))
			break;
		(*root)->close(*root);
		*root = NULL;
	}
	bs->free_pool(handles);
	return status;
}

efi_status uefi_loader_open_file(efi_system_table *st, char16 *path,
				 efi_file_protocol **root, efi_file_protocol **file)
{
	efi_status status;

	*file = NULL;
	*root = uefi_loader_get_root();
	if (*root) {
		status = (*root)->open(*root, file, path, EFI_FILE_MODE_READ, 0);
		if (!efi_error(status))
			return status;
		(*root)->close(*root);
		*root = NULL;
	}
	return open_on_any_volume(st, path, root, file);
}

void*uefi_loader_read_file(efi_system_table*st,const char*want,size_t*size){
	char16*fp=NULL;
	bool ret=false;
	efi_status status;
	efi_address mem={.ptr=NULL};
	efi_file_info*info=NULL;
	size_t file_size=0;
	uintn_t ns=sizeof(efi_file_info),rd=0,pages=0;
	char buff[1024],path[1024];
	efi_file_protocol*root=NULL,*file=NULL;
	if(unlikely(!st||!want||!size))return NULL;
	*size=0;
	strlcpy(buff,want,sizeof(buff));
	if(unlikely(path_resolve(path,sizeof(path),'\\',buff)<=0))
		EDONE(log_warn("bad path: %s",buff));
	if(unlikely(!(fp=astr2ustra(path))))
		EDONE(log_warn("convert path failed"));
	status = uefi_loader_open_file(st, fp, &root, &file);
	if(unlikely(efi_error(status)))
		EDONE(log_debug("open %s failed: %s",path,efi_strerr));
	status=efi_out_of_resources;
	do{
		if(info)free(info);
		if(unlikely(!(info=zalloc(ns))))break;
		status=file->get_info(file,&gEfiFileInfoGuid,&ns,info);
	}while(status==efi_buffer_too_small&&ns>0);
	if(unlikely(efi_error(status)||!info))
		EDONE(log_warn("get file info of %s failed: %s",path,efi_strerr));
	if(unlikely(info->file_size<=0))
		EDONE(log_warn("empty file %s",path));
	if(unlikely(info->file_size>SIZE_MAX-(PAGE_SIZE-1)))
		EDONE(log_warn("file %s is too large: %"FMT_U64" bytes",path,info->file_size));
	file_size=(size_t)info->file_size;
	pages=round_up(file_size,PAGE_SIZE)/PAGE_SIZE;
	status=st->boot_services->alloc_pages(
		allocate_any_pages,efi_loader_data,pages,&mem
	);
	if(unlikely(efi_error(status)||!mem.ptr))
		EDONE(log_warn("allocate %"FMT_UN" pages for %s failed: %s",pages,path,efi_strerr));
	// the tail of the last page is padding, and must not be stale firmware data
	memzero(mem.ptr,pages*PAGE_SIZE);
	rd=file_size;
	status=file->read(file,&rd,mem.ptr);
	if(unlikely(efi_error(status)))
		EDONE(log_warn("read %s failed: %s",path,efi_strerr));
	if(unlikely(rd!=info->file_size))
		EDONE(log_warn("read %s size mismatch",path));
	*size=file_size;
	log_info(
		"loaded %s size 0x%"FMT_H64" (%s) at 0x%"FMT_HN,
		path,info->file_size,
		readable_int(buff,info->file_size),mem.uintn
	);
	ret=true;
	done:
	if(fp)free(fp);
	if(info)free(info);
	if(file)file->close(file);
	if(root)root->close(root);
	if(!ret&&mem.ptr)st->boot_services->free_pages(mem,pages);
	return ret?mem.ptr:NULL;
}
