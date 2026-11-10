/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_BLOCK_PRIVATE_H
#define KERNEL_UEFI_BLOCK_PRIVATE_H

#include"../provider-private.h"
#include"../../execution/execution-private.h"
#include<kernel/storage/block-registry.h>
#include<efi/protocols/block_io.h>
#include<efi/protocols/disk_io.h>
#include<efi/protocols/partition_info.h>

#define EFI_BLOCK_DEVICE_LIMIT 256U
#define EFI_BLOCK_REQUEST_LIMIT 64U
#define EFI_BLOCK_WORKER_IDLE_MS 250U

typedef enum efi_block_method{
	EFI_BLOCK_RESET,
	EFI_BLOCK_READ,
	EFI_BLOCK_WRITE,
	EFI_BLOCK_FLUSH,
	EFI_BLOCK_RESET_EX,
	EFI_BLOCK_READ_EX,
	EFI_BLOCK_WRITE_EX,
	EFI_BLOCK_FLUSH_EX,
	EFI_DISK_READ,
	EFI_DISK_WRITE,
	EFI_DISK_CANCEL,
	EFI_DISK_READ_EX,
	EFI_DISK_WRITE_EX,
	EFI_DISK_FLUSH_EX,
	EFI_BLOCK_METHOD_COUNT,
}efi_block_method;

typedef enum efi_block_interface{
	EFI_MEDIA_BLOCK,
	EFI_MEDIA_BLOCK2,
	EFI_MEDIA_DISK,
	EFI_MEDIA_DISK2,
}efi_block_interface;

typedef struct efi_block_backing{
	efi_block_io_protocol block;
	efi_block_io2_protocol block2;
	efi_disk_io_protocol disk;
	efi_disk_io2_protocol disk2;
	efi_block_io_media media;
	efi_partition_info_protocol partition;
	uint8_t path[128];
}efi_block_backing;

typedef struct efi_block_device{
	list node;
	uint64_t id;
	uint64_t root_id;
	uintn_t backing;
	uint32_t media_id;
	blk_disk_record record;
	size_t path_size;
	bool present;
	bool seen;
}efi_block_device;

typedef enum efi_block_action{
	EFI_MEDIA_READ,
	EFI_MEDIA_WRITE,
	EFI_MEDIA_FLUSH,
	EFI_MEDIA_RESET,
}efi_block_action;

typedef enum efi_block_request_state{
	EFI_MEDIA_PENDING,
	EFI_MEDIA_RUNNING,
	EFI_MEDIA_COMPLETING,
	EFI_MEDIA_DONE,
}efi_block_request_state;

typedef struct efi_block_request{
	list node;
	list queue_node;
	unsigned refs;
	efi_domain*domain;
	struct efi_block_state*owner;
	efi_block_device*device;
	gendisk*disk;
	efi_block_action action;
	efi_block_request_state state;
	uint64_t generation;
	uint64_t offset;
	uintn_t buffer;
	size_t size;
	unsigned block_size;
	unsigned io_align;
	uintn_t token;
	efi_domain_event*event;
	bool cancelled;
	bool extended;
	efi_status status;
	completion done;
}efi_block_request;

typedef struct efi_block_state{
	efi_domain*domain;
	mutex devices_lock;
	list*devices;
	size_t device_count;
	uintn_t stubs;
	uint64_t generation;
	spinlock queue_lock;
	list*requests;
	list*queue;
	size_t request_count;
	bool worker_present;
	bool stopping;
	wait_queue changed;
#ifdef CONFIG_SELFTEST
	void(*test_idle)(void*);
	void*test_idle_data;
#endif
}efi_block_state;

extern efi_status efi_block_errno(int error);
extern int efi_block_device_path(efi_block_device*device,const efi_block_device*parent);
extern void efi_block_partition_info(efi_block_device*device);
extern void efi_block_media_update(efi_block_device*device,gendisk*disk,const blk_disk_record*record);
extern efi_block_device*efi_block_find(efi_block_state*state,uintn_t interface,efi_block_interface type);
extern efi_status efi_block_invoke(efi_domain*domain,void*state,unsigned method,const uint64_t*args);
extern efi_status efi_block_transfer(efi_block_request*request);
extern efi_status efi_block_submit(efi_block_state*state,efi_block_request*request,bool asynchronous);
extern void efi_block_request_put(efi_block_request*request);
extern void efi_block_cancel(efi_block_state*state,const efi_block_device*device,bool whole);
extern void efi_block_quiesce(efi_domain*domain,void*state);
extern efi_status efi_block_device_handle(efi_domain*domain,uint64_t id,uintn_t*handle,void**path,size_t*size);
extern efi_status efi_block_device_by_dev(efi_domain*domain,dev_t dev,uint64_t*id,uintn_t*handle,void**path,size_t*size);

static inline uintn_t efi_block_stub(const efi_block_state*state,efi_block_method method){
	return state->stubs+(uintn_t)method*EFI_PROVIDER_STUB_SIZE;
}

static inline uintn_t efi_block_address(const efi_block_device*device,efi_block_interface type){
	switch(type){
		case EFI_MEDIA_BLOCK:return device->backing+offsetof(efi_block_backing,block);
		case EFI_MEDIA_BLOCK2:return device->backing+offsetof(efi_block_backing,block2);
		case EFI_MEDIA_DISK:return device->backing+offsetof(efi_block_backing,disk);
		case EFI_MEDIA_DISK2:return device->backing+offsetof(efi_block_backing,disk2);
	}
	return 0;
}

#endif
