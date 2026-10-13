/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_SOC_QCOM_SMEM_QCOM_SMEM_H
#define KERNEL_DRIVERS_SOC_QCOM_SMEM_QCOM_SMEM_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/fault.h>
#include<kernel/core/spinlock.h>
#include<kernel/soc/hwspinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/qcom/smem.h>
#include<platform.h>

#define SMEM_MASTER_SBL_VERSION_INDEX 7U
#define SMEM_GLOBAL_HEAP_VERSION      11U
#define SMEM_GLOBAL_PART_VERSION      12U
#define SMEM_ITEM_LAST_FIXED          8U
#define SMEM_ITEM_COUNT               512U
#define SMEM_HOST_APPS                0U
#define SMEM_GLOBAL_HOST              0xfffeU
#define SMEM_HOST_COUNT               25U
#define SMEM_TOC_SIZE                 4096U
#define SMEM_HWLOCK_TIMEOUT_MS        1000U
#define SMEM_PRIVATE_CANARY           0xa5a5U
#define SMEM_AUX_BASE_MASK            UINT32_C(0xfffffffc)
#define SMEM_SOCINFO_ITEM             137U
#define SMEM_SOCINFO_FEATURE_OFFSET   180U
#define SMEM_SOCINFO_MIN_FEATURE_SIZE 184U
#define SMEM_SOCINFO_VERSION_16       16U
#define SMEM_SOCINFO_FEATURE_MAX      0x100U
#define SMEM_MAX_ITEM_COUNT           65536U

typedef struct __attribute__((packed)) smem_global_entry{
	uint8_t allocated[4];
	uint8_t offset[4];
	uint8_t size[4];
	uint8_t aux_base[4];
}smem_global_entry;

typedef struct __attribute__((packed)) smem_header{
	uint8_t proc_comm[64];
	uint8_t version[32][4];
	uint8_t initialized[4];
	uint8_t free_offset[4];
	uint8_t available[4];
	uint8_t reserved[4];
	smem_global_entry toc[SMEM_ITEM_COUNT];
}smem_header;

typedef struct __attribute__((packed)) smem_ptable_entry{
	uint8_t offset[4];
	uint8_t size[4];
	uint8_t flags[4];
	uint8_t host0[2];
	uint8_t host1[2];
	uint8_t cacheline[4];
	uint8_t reserved[7][4];
}smem_ptable_entry;

typedef struct __attribute__((packed)) smem_ptable_header{
	uint8_t magic[4];
	uint8_t version[4];
	uint8_t num_entries[4];
	uint8_t reserved[5][4];
}smem_ptable_header;

typedef struct __attribute__((packed)) smem_partition_header{
	uint8_t magic[4];
	uint8_t host0[2];
	uint8_t host1[2];
	uint8_t size[4];
	uint8_t offset_free_uncached[4];
	uint8_t offset_free_cached[4];
	uint8_t reserved[3][4];
}smem_partition_header;

typedef struct __attribute__((packed)) smem_private_entry{
	uint8_t canary[2];
	uint8_t item[2];
	uint8_t size[4];
	uint8_t padding_data[2];
	uint8_t padding_header[2];
	uint8_t reserved[4];
}smem_private_entry;

typedef struct __attribute__((packed)) smem_info{
	uint8_t magic[4];
	uint8_t size[4];
	uint8_t base_addr[4];
	uint8_t reserved[4];
	uint8_t num_items[2];
}smem_info;

typedef struct __attribute__((packed)) smem_target_info{
	uint8_t identifier[4];
	uint8_t size[4];
	uint8_t physical[8];
	uint8_t max_items[4];
}smem_target_info;

typedef struct smem_region{
	uint8_t*base;
	void*mapping;
	size_t mapping_size;
	uint64_t physical;
	size_t size;
	bool owned_mapping;
}smem_region;

typedef struct smem_partition{
	uint8_t*base;
	uint64_t physical;
	size_t size;
	size_t cacheline;
}smem_partition;

typedef struct qcom_smem{
	device*dev;
	hwspinlock*hwlock;
	spinlock allocation_lock;
	smem_region*regions;
	unsigned region_capacity;
	unsigned region_count;
	uint8_t*ptable;
	unsigned ptable_entries;
	size_t global_heap_size;
	uint32_t item_count;
	smem_partition global_partition;
	smem_partition partitions[SMEM_HOST_COUNT];
	unsigned api_users;
	bool ready;
	bool removing;
}qcom_smem;

extern spinlock smem_registry_lock;
extern qcom_smem*smem_active;
extern int smem_unavailable;
extern uint16_t smem_read_le16(const void*pointer);
extern uint32_t smem_read_le32(const void*pointer);
extern void smem_write_le16(void*pointer,uint16_t value);
extern void smem_write_le32(void*pointer,uint32_t value);
extern bool smem_range_valid(size_t total,uint64_t offset,uint64_t length);
extern int smem_begin(qcom_smem**out);
extern void smem_end(qcom_smem*smem);
extern void*smem_pointer_error(int error);
extern int smem_map_physical(smem_region*region,uint64_t physical,uint64_t length);
extern int smem_resolve_region(qcom_smem*smem,const char*property,smem_region*region);
extern void smem_unmap_regions(qcom_smem*smem);
extern int smem_parse_ptable(qcom_smem*smem);
extern int smem_read_item_count(qcom_smem*smem,uint32_t*count);
extern int smem_private_find(const smem_partition*partition,unsigned item,void**pointer,size_t*item_size);

#endif
