/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * NVM Express PCI transport, based on the Linux NVMe host protocol.
 */

#ifndef _KERNEL_STORAGE_NVME_H
#define _KERNEL_STORAGE_NVME_H

#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/sync.h>
#include<kernel/pci/pci.h>
#include<kernel/soc/dma.h>
#include<kernel/storage/block.h>
#include"nvme-timeout.h"

#ifdef __cplusplus
extern "C"{
#endif

#define NVME_PCI_CLASS 0x010802U
#define NVME_REG_CAP 0x0000U
#define NVME_REG_VS 0x0008U
#define NVME_REG_INTMS 0x000cU
#define NVME_REG_INTMC 0x0010U
#define NVME_REG_CC 0x0014U
#define NVME_REG_CSTS 0x001cU
#define NVME_REG_AQA 0x0024U
#define NVME_REG_ASQ 0x0028U
#define NVME_REG_ACQ 0x0030U
#define NVME_REG_DBS 0x1000U

#define NVME_CC_ENABLE BIT(0)
#define NVME_CSTS_READY BIT(0)
#define NVME_CSTS_FATAL BIT(1)
#define NVME_CC_IOSQES_SHIFT 16U
#define NVME_CC_IOCQES_SHIFT 20U
#define NVME_ADMIN_IDENTIFY 0x06U
#define NVME_ADMIN_ABORT 0x08U
#define NVME_ADMIN_CREATE_SQ 0x01U
#define NVME_ADMIN_CREATE_CQ 0x05U
#define NVME_ADMIN_SET_FEATURES 0x09U
#define NVME_FEATURE_NUM_QUEUES 0x07U
#define NVME_NVM_FLUSH 0x00U
#define NVME_NVM_WRITE 0x01U
#define NVME_NVM_READ 0x02U
#define NVME_IDENTIFY_CONTROLLER 0x01U
#define NVME_IDENTIFY_NAMESPACE 0x00U
#define NVME_IDENTIFY_NAMESPACE_DESCRIPTORS 0x03U
#define NVME_PAGE_SIZE 4096U
#define NVME_ADMIN_DEPTH 32U
#define NVME_IO_DEPTH 64U
#define NVME_PRP_ENTRIES (NVME_PAGE_SIZE/sizeof(uint64_t))
#define NVME_BOUNCE_SIZE (128U*1024U)
#define NVME_MAX_NAMESPACES 64U
#define NVME_MAJOR 260U
#define NVME_MINOR_LIMIT ((1U<<20)-1U)

typedef struct nvme_command nvme_command;
typedef struct nvme_completion nvme_completion;
typedef struct nvme_lbaf nvme_lbaf;
typedef struct nvme_id_controller nvme_id_controller;
typedef struct nvme_id_namespace nvme_id_namespace;
typedef struct nvme_queue nvme_queue;
typedef struct nvme_namespace nvme_namespace;
typedef struct nvme_controller nvme_controller;

#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
#define nvme_le16(v) __builtin_bswap16((uint16_t)(v))
#define nvme_le32(v) __builtin_bswap32((uint32_t)(v))
#define nvme_le64(v) __builtin_bswap64((uint64_t)(v))
#else
#define nvme_le16(v) ((uint16_t)(v))
#define nvme_le32(v) ((uint32_t)(v))
#define nvme_le64(v) ((uint64_t)(v))
#endif

struct nvme_command{
	uint8_t opcode;
	uint8_t flags;
	uint16_t command_id;
	uint32_t nsid;
	uint32_t cdw2;
	uint32_t cdw3;
	uint64_t metadata;
	uint64_t prp1;
	uint64_t prp2;
	union{
		struct{
			uint64_t slba;
			uint16_t length;
			uint16_t control;
			uint32_t dsmgmt;
			uint32_t reftag;
			uint16_t lbat;
			uint16_t lbatm;
		}rw;
		struct{
			uint32_t cdw10;
			uint32_t cdw11;
			uint32_t cdw12;
			uint32_t cdw13;
			uint32_t cdw14;
			uint32_t cdw15;
		}admin;
	};
}cdecl_attr_packed;

struct nvme_completion{
	uint64_t result;
	uint16_t sq_head;
	uint16_t sq_id;
	uint16_t command_id;
	uint16_t status;
}cdecl_attr_packed;

struct nvme_lbaf{
	uint16_t metadata_size;
	uint8_t data_shift;
	uint8_t relative_performance;
}cdecl_attr_packed;

struct nvme_id_controller{
	uint16_t vendor_id;
	uint16_t subsystem_vendor_id;
	char serial[20];
	char model[40];
	char firmware[8];
	uint8_t rab;
	uint8_t ieee[3];
	uint8_t cmic;
	uint8_t mdts;
	uint8_t reserved_77[434];
	uint8_t sqes;
	uint8_t cqes;
	uint16_t max_command;
	uint32_t namespace_count;
	uint16_t optional_commands;
	uint8_t reserved_522[3574];
}cdecl_attr_packed;

struct nvme_id_namespace{
	uint64_t namespace_size;
	uint64_t capacity;
	uint64_t utilization;
	uint8_t features;
	uint8_t format_count;
	uint8_t format;
	uint8_t metadata_capabilities;
	uint8_t data_protection_capabilities;
	uint8_t data_protection_settings;
	uint8_t multipath_io_capabilities;
	uint8_t reservation_capabilities;
	uint8_t format_progress;
	uint8_t deallocate_logical_block_features;
	uint16_t atomic_write_unit_normal;
	uint16_t atomic_write_unit_power_fail;
	uint16_t atomic_compare_write_unit;
	uint16_t atomic_boundary_size_normal;
	uint16_t atomic_boundary_offset;
	uint16_t atomic_boundary_size_power_fail;
	uint16_t optimal_io_boundary;
	uint8_t nvm_capacity[16];
	uint16_t preferred_write_granularity;
	uint16_t preferred_write_alignment;
	uint16_t preferred_deallocate_granularity;
	uint16_t preferred_deallocate_alignment;
	uint16_t optimal_write_size;
	uint8_t reserved_74[18];
	uint32_t ana_group_id;
	uint8_t reserved_96[3];
	uint8_t namespace_attributes;
	uint16_t nvm_set_id;
	uint16_t endurance_group_id;
	uint8_t namespace_guid[16];
	uint8_t eui64[8];
	nvme_lbaf formats[64];
	uint8_t reserved_384[3712];
}cdecl_attr_packed;

static_assert(sizeof(nvme_command)==64,"NVMe command size mismatch");
static_assert(sizeof(nvme_completion)==16,"NVMe completion size mismatch");
static_assert(sizeof(nvme_id_controller)==4096,"NVMe controller identify size mismatch");
static_assert(sizeof(nvme_id_namespace)==4096,"NVMe namespace identify size mismatch");

struct nvme_queue{
	nvme_controller*controller;
	uint16_t id;
	uint16_t depth;
	uint16_t submission_tail;
	uint16_t completion_head;
	uint16_t command_id;
	uint8_t completion_phase;
	mutex lock;
	spinlock irq_lock;
	completion irq_event;
	nvme_command*submission;
	dma_addr_t submission_dma;
	nvme_completion*completion;
	dma_addr_t completion_dma;
	uint64_t*prp_list;
	dma_addr_t prp_list_dma;
#ifdef CONFIG_FULL_SELFTEST
	void(*test_before_wait)(nvme_queue*q);
#endif
};

struct nvme_namespace{
	nvme_controller*controller;
	uint32_t id;
	uint64_t native_blocks;
	uint32_t block_size;
	gendisk disk;
	request_queue queue;
};

#ifdef CONFIG_FULL_SELFTEST
#define NVME_TEST_WAIT_NORMAL INT_MIN
typedef int(*nvme_test_wait_fn)(nvme_controller*,uint32_t,uint32_t);
#endif

struct nvme_controller{
	pci_dev*pci;
	device*dma_device;
	uint8_t*bar;
	unsigned irq;
	uint64_t capabilities;
	uint32_t doorbell_stride;
	uint32_t ready_timeout;
	nvme_queue admin;
	nvme_queue io;
	void*identify_buffer;
	dma_addr_t identify_dma;
	void*namespace_buffer;
	dma_addr_t namespace_dma;
	void*data_buffer;
	dma_addr_t data_dma;
	nvme_namespace*namespaces[NVME_MAX_NAMESPACES];
	unsigned namespace_count;
	uint32_t namespace_total;
	uint32_t max_transfer;
	char serial[21];
	char model[41];
	char firmware[9];
	unsigned instance;
	mutex controller_lock;
	bool enabled;
	bool failed;
	bool recovering;
	bool stopping;
	bool vectors_allocated;
	bool irq_registered;
	bool polling;
#ifdef CONFIG_FULL_SELFTEST
	nvme_test_wait_fn test_wait_hook;
#endif
};

extern int nvme_controller_start(nvme_controller*controller);
extern int nvme_controller_quiesce(nvme_controller*controller);
extern int nvme_controller_stop(nvme_controller*controller);
extern int nvme_controller_reinitialize(nvme_controller*controller);
extern int nvme_quiesce(pci_dev*pdev);
extern bool nvme_controller_release_allowed(bool enabled,int disable_error);
#ifdef CONFIG_FULL_SELFTEST
extern void nvme_test_set_wait_hook(nvme_controller *controller,
	nvme_test_wait_fn hook);
extern bool nvme_test_irq(nvme_controller *controller);
#endif
extern void nvme_mask_irq(nvme_controller*c,bool masked);
extern bool nvme_controller_irq(unsigned irq,void*arg);
extern int nvme_namespace_dev_number(
	unsigned instance,uint32_t namespace_id,dev_t*dev
);
extern void nvme_namespace_identity(
	blk_disk_identity*identity,const nvme_id_namespace*identify,
	const void*descriptors,size_t length
);
extern int nvme_namespace_read_identity(nvme_namespace*n,const nvme_id_namespace*identify,
	blk_disk_identity*identity
);
extern int nvme_disk_passthru_identify(
	gendisk*disk,uint32_t namespace_id,uint8_t cns,void*buffer,size_t length,
	uint32_t completion[4],uint32_t*version,uint32_t timeout_ms
);
extern uint32_t nvme_disk_version(gendisk*disk);
extern int nvme_io_transfer(nvme_namespace*namespace,bio*bio);
extern int nvme_io_flush(nvme_namespace*namespace);
extern const block_device_operations nvme_block_ops;
extern int nvme_queue_command(
	nvme_queue*queue,nvme_command*command,nvme_completion*result
);
extern int nvme_queue_command_timeout(
	nvme_queue*queue,nvme_command*command,nvme_completion*result,uint32_t timeout_ms
);

#ifdef __cplusplus
}
#endif
#endif
