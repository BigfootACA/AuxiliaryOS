/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_BLOCK_PRIVATE_H
#define KERNEL_UEFI_BLOCK_PRIVATE_H

#include"../provider-private.h"
#include"../../execution/execution-private.h"
#include<kernel/storage/block-registry.h>
#include<kernel/storage/scsi.h>
#include<kernel/storage/scsi-readonly.h>
#include<kernel/storage/nvme.h>
#include<efi/protocols/block_io.h>
#include<efi/protocols/disk_io.h>
#include<efi/protocols/partition_info.h>
#include<efi/protocols/ext_scsi_pass_thru.h>
#include<efi/protocols/nvm_express_pass_thru.h>
#include<efi/protocols/device_path.h>

#define EFI_BLOCK_DEVICE_LIMIT 256U
#define EFI_BLOCK_REQUEST_LIMIT 64U
#define EFI_BLOCK_WORKER_IDLE_MS 250U

static inline uint32_t efi_block_timeout_ms(
	uint64_t timeout,uint32_t default_ms,uint32_t maximum_ms
){
	uint64_t milliseconds;
	if(!default_ms||default_ms>maximum_ms)return 0;
	if(!timeout)return maximum_ms;
	milliseconds=timeout/10000U+(timeout%10000U!=0);
	if(milliseconds<default_ms)milliseconds=default_ms;
	if(milliseconds>maximum_ms)milliseconds=maximum_ms;
	return (uint32_t)milliseconds;
}

static inline efi_status efi_nvme_reject_status(uint8_t queue_type,uint8_t opcode){
	if(queue_type==EFI_NVM_EXPRESS_IO_QUEUE){
		switch(opcode){
			case 0x01: /* Write */
			case 0x08: /* Write Zeroes */
			case 0x09: /* Dataset Management */
				return EFI_WRITE_PROTECTED;
			default:return EFI_UNSUPPORTED;
		}
	}
	if(queue_type==EFI_NVM_EXPRESS_ADMIN_QUEUE){
		switch(opcode){
			case 0x80: /* Format NVM */
			case 0x0d: /* Namespace Management */
			case 0x15: /* Namespace Attachment */
				return EFI_WRITE_PROTECTED;
			default:return EFI_UNSUPPORTED;
		}
	}
	return EFI_UNSUPPORTED;
}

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
	EFI_EXT_SCSI_PASS_THRU,
	EFI_EXT_SCSI_GET_NEXT_TARGET_LUN,
	EFI_EXT_SCSI_BUILD_DEVICE_PATH,
	EFI_EXT_SCSI_GET_TARGET_LUN,
	EFI_EXT_SCSI_RESET_CHANNEL,
	EFI_EXT_SCSI_RESET_TARGET_LUN,
	EFI_EXT_SCSI_GET_NEXT_TARGET,
	EFI_NVM_EXPRESS_PASS_THRU,
	EFI_NVM_EXPRESS_GET_NEXT_NAMESPACE,
	EFI_NVM_EXPRESS_BUILD_DEVICE_PATH,
	EFI_NVM_EXPRESS_GET_NAMESPACE,
	EFI_BLOCK_METHOD_COUNT,
}efi_block_method;

typedef enum efi_block_interface{
	EFI_MEDIA_BLOCK,
	EFI_MEDIA_BLOCK2,
	EFI_MEDIA_DISK,
	EFI_MEDIA_DISK2,
	EFI_MEDIA_SCSI_PASS_THRU,
	EFI_MEDIA_NVM_EXPRESS_PASS_THRU,
}efi_block_interface;

typedef struct efi_block_backing{
	efi_block_io_protocol block;
	efi_block_io2_protocol block2;
	efi_disk_io_protocol disk;
	efi_disk_io2_protocol disk2;
	efi_block_io_media media;
	efi_partition_info_protocol partition;
	efi_ext_scsi_pass_thru_mode scsi_mode;
	efi_ext_scsi_pass_thru scsi;
	efi_nvm_express_mode nvme_mode;
	efi_nvm_express_pass_thru nvme;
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
	bool scsi_passthru;
	bool nvme_passthru;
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
	mutex worker_start_lock;
	spinlock queue_lock;
	list*requests;
	list*queue;
	size_t request_count;
	bool worker_present;
	bool worker_starting;
	bool stopping;
	wait_queue changed;
#ifdef CONFIG_SELFTEST
	void(*test_idle)(void*);
	void*test_idle_data;
	void(*test_worker_start)(void*);
	void*test_worker_start_data;
	unsigned test_worker_starts;
	unsigned test_read_count;
#endif
}efi_block_state;

static inline efi_status efi_block_errno(int error){
	switch(error){
		case 0:return EFI_SUCCESS;
		case ENOMEM:case ENOSPC:case EAGAIN:return EFI_OUT_OF_RESOURCES;
		case EROFS:case EBUSY:return EFI_WRITE_PROTECTED;
		case ENODEV:case ENOMEDIUM:return EFI_NO_MEDIA;
		case ESTALE:return EFI_MEDIA_CHANGED;
		case ECANCELED:return EFI_ABORTED;
		case ETIMEDOUT:return EFI_TIMEOUT;
		case EINVAL:case EFAULT:case EOVERFLOW:case ERANGE:return EFI_INVALID_PARAMETER;
		case ENOTSUP:return EFI_UNSUPPORTED;
		default:return EFI_DEVICE_ERROR;
	}
}

static inline efi_status efi_scsi_passthru_result(
	int error,uint8_t status,size_t transferred,efi_ext_scsi_request_packet*packet
){
	packet->in_transfer_length=0;
	packet->sense_data_length=0;
	packet->host_adapter_status=0;
	packet->target_status=SCSI_STATUS_GOOD;
	if(!error){
		packet->in_transfer_length=(uint32_t)transferred;
		return EFI_SUCCESS;
	}
	if(error==EIO&&status==SCSI_STATUS_CHECK_CONDITION){
		packet->target_status=SCSI_STATUS_CHECK_CONDITION;
		return EFI_SUCCESS;
	}
	switch(error){
		case ETIMEDOUT:packet->host_adapter_status=0x09;return EFI_TIMEOUT;
		case EFAULT:packet->host_adapter_status=0;return EFI_INVALID_PARAMETER;
		case ENODEV:case ENOMEDIUM:packet->host_adapter_status=0x11;return EFI_NO_MEDIA;
		case EBUSY:packet->host_adapter_status=0x7f;
			packet->target_status=SCSI_STATUS_BUSY;return EFI_NOT_READY;
		case ECONNRESET:packet->host_adapter_status=0x0e;return EFI_DEVICE_ERROR;
		case EPROTO:packet->host_adapter_status=0x0f;return EFI_DEVICE_ERROR;
		case EOVERFLOW:packet->host_adapter_status=0x12;return EFI_DEVICE_ERROR;
		default:packet->host_adapter_status=0x7f;return efi_block_errno(error);
	}
}

extern int efi_block_device_path(efi_block_device*device,const efi_block_device*parent);
extern void efi_block_partition_info(efi_block_device*device);
extern void efi_block_media_update(efi_domain*domain,efi_block_device*device,gendisk*disk,const blk_disk_record*record);
extern efi_block_device*efi_block_find(efi_block_state*state,uintn_t interface,efi_block_interface type);
extern efi_status efi_block_invoke(efi_domain*domain,void*state,unsigned method,const uint64_t*args);
extern efi_status efi_block_passthru_invoke(
	efi_domain*domain,efi_block_state*state,unsigned method,const uint64_t*args
);
/* Asked when a call comes in, and again when a worker gets to it. */
extern efi_status efi_block_access(efi_domain*domain,const gendisk*disk,efi_block_action action);
extern efi_status efi_block_transfer(efi_block_request*request);
extern efi_status efi_block_submit(efi_block_state*state,efi_block_request*request,bool asynchronous);
extern void efi_block_request_put(efi_block_request*request);
extern void efi_block_cancel(efi_block_state*state,const efi_block_device*device,bool whole);
extern void efi_block_cancel_domain(efi_domain*domain,void*state);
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
		case EFI_MEDIA_SCSI_PASS_THRU:return device->backing+offsetof(efi_block_backing,scsi);
		case EFI_MEDIA_NVM_EXPRESS_PASS_THRU:return device->backing+offsetof(efi_block_backing,nvme);
	}
	return 0;
}

#endif
