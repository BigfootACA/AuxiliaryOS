/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_FILESYSTEM_PRIVATE_H
#define KERNEL_UEFI_FILESYSTEM_PRIVATE_H

#include"../provider-private.h"
#include"../../execution/execution-private.h"
#include<kernel/fs/filesystem.h>
#include<kernel/fs/inode.h>
#include<kernel/fs/metadata.h>
#include<kernel/fs/mount-generation.h>
#include<kernel/storage/block-registry.h>
#include<efi/protocols/simple_filesystem.h>
#include<efi/guids/file_info.h>
#include<ctype.h>
#include<time.h>

#define EFI_FILE_HANDLE_LIMIT 4096U
#define EFI_VOLUME_LIMIT 256U
#define EFI_FILE_ARENA_SLOT 128U
#define EFI_FILE_ARENA_PAGES (EFI_FILE_HANDLE_LIMIT/(PAGE_SIZE/EFI_FILE_ARENA_SLOT))

typedef enum efi_file_volume_kind{
	EFI_FILE_VOLUME_MOUNT,
	EFI_FILE_VOLUME_BLOCK,
}efi_file_volume_kind;

typedef enum efi_file_method{
	EFI_FILE_OPEN_VOLUME,
	EFI_FILE_OPEN,
	EFI_FILE_CLOSE,
	EFI_FILE_DELETE,
	EFI_FILE_READ,
	EFI_FILE_WRITE,
	EFI_FILE_GET_POSITION,
	EFI_FILE_SET_POSITION,
	EFI_FILE_GET_INFO,
	EFI_FILE_SET_INFO,
	EFI_FILE_FLUSH,
	EFI_FILE_OPEN_EX,
	EFI_FILE_READ_EX,
	EFI_FILE_WRITE_EX,
	EFI_FILE_FLUSH_EX,
	EFI_FILE_METHOD_COUNT,
}efi_file_method;

typedef struct efi_file_volume{
	list node;
	uint64_t mount_id;
	uint64_t disk_id;
	uint64_t media_generation;
	efi_file_volume_kind kind;
	fs_driver*driver;
	uintn_t backing;
	uintn_t handle;
	size_t open_files;
	file*active_root;
	bool shared_handle;
	bool present;
	bool seen;
	char target[FILE_PATH_MAX];
	const char*subdirectory;
}efi_file_volume;

typedef struct efi_file_object{
	list node;
	efi_file_volume*volume;
	uintn_t interface;
	uint64_t mode;
	file*file;
	file*root;
	size_t directory_index;
	bool closed;
	bool deleted;
}efi_file_object;

typedef struct efi_file_state{
	list*volumes;
	list*files;
	uintn_t stubs;
	uintn_t arenas[EFI_FILE_ARENA_PAGES];
	size_t allocated;
	size_t volume_count;
	uint64_t mount_generation;
	uint64_t disk_generation;
}efi_file_state;

extern efi_status efi_file_errno(int error);
extern efi_status efi_file_publish(efi_domain*domain,efi_file_state*state,efi_file_volume*volume,file*root,file*f,uint64_t mode,uintn_t*interface);
extern efi_file_object*efi_file_find(efi_file_state*state,uintn_t interface);
extern void efi_file_close_object(efi_file_object*object);
extern int efi_file_volume_live(efi_domain*domain,efi_file_volume*volume);
extern int efi_file_volume_root(efi_domain*domain,efi_file_volume*volume,file**root);
extern int efi_file_open_block(fs_driver*driver,uint64_t disk_id,bool probe,file**root);
extern int efi_file_refresh_block(efi_domain*domain,efi_file_state*state,efi_provider_refresh_kind kind);
extern int efi_file_publish_volume(efi_domain*domain,efi_file_state*state,efi_file_volume*volume);
extern void efi_file_retire_volume(efi_domain*domain,efi_file_volume*volume);
extern int efi_file_resolve(file*root,file*base,const char*path,uint64_t mode,uint64_t attributes,file**out,bool*created);
extern int efi_file_utf16_read(efi_domain*domain,uintn_t address,char*name,size_t capacity);
extern int efi_file_utf16_decode(const char16*input,size_t units,char*output,size_t capacity);
extern int efi_file_utf16_encode(const char*input,char16*output,size_t capacity,size_t*units);
extern int efi_file_build_info(file*f,bool root,void**buffer,size_t*size);
extern efi_status efi_file_get_information(efi_domain*domain,efi_file_object*object,const uint64_t*args);
extern efi_status efi_file_set_information(efi_domain*domain,efi_file_object*object,const uint64_t*args);
extern efi_status efi_file_invoke(efi_domain*domain,void*state,unsigned method,const uint64_t*args);
extern efi_status efi_filesystem_image_source(
	efi_domain*domain,void*state,const void*path,size_t size,bool read,void**data,size_t*length,uintn_t*device,size_t*matched
);
extern efi_status efi_filesystem_file_path(efi_domain*domain,void*state,file*f,void**path,size_t*size,uintn_t*device,size_t*matched);

static inline uintn_t efi_file_stub(const efi_file_state*state,efi_file_method method){
	return state->stubs+(uintn_t)method*EFI_PROVIDER_STUB_SIZE;
}

#endif
