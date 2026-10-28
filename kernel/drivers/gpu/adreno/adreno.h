/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_DRIVERS_GPU_ADRENO_H
#define KERNEL_DRIVERS_GPU_ADRENO_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/spinlock.h>

#define ADRENO_HFI_QUEUE_COUNT 3U
#define ADRENO_HFI_QUEUE_BYTES 0x1000U
#define ADRENO_GMU_FW_HEADER_BYTES 16U
#define ADRENO_HFI_BUFFER_BYTES ((ADRENO_HFI_QUEUE_COUNT+1U)*ADRENO_HFI_QUEUE_BYTES)

typedef struct adreno_gmu_fw_region{
	uint32_t address;
	size_t size;
}adreno_gmu_fw_region;

typedef int(*adreno_gmu_fw_write_fn)(
	void*context,unsigned region,size_t offset,const void*data,size_t size
);

typedef struct adreno_hfi_table_header{
	uint32_t version;
	uint32_t size;
	uint32_t qhdr0_offset;
	uint32_t qhdr_size;
	uint32_t num_queues;
	uint32_t active_queues;
}adreno_hfi_table_header;

typedef struct adreno_hfi_queue_header{
	uint32_t status;
	uint32_t iova;
	uint32_t type;
	uint32_t size;
	uint32_t msg_size;
	uint32_t dropped;
	uint32_t rx_watermark;
	uint32_t tx_watermark;
	uint32_t rx_request;
	uint32_t tx_request;
	uint32_t read_index;
	uint32_t write_index;
}adreno_hfi_queue_header;

typedef struct adreno_hfi_queue{
	volatile adreno_hfi_queue_header*header;
	volatile uint32_t*data;
	spinlock lock;
	uint32_t sequence;
	bool align_messages;
}adreno_hfi_queue;

typedef struct adreno_hfi{
	adreno_hfi_queue queues[ADRENO_HFI_QUEUE_COUNT];
	void*buffer;
	size_t buffer_size;
}adreno_hfi;


extern int adreno_gmu_fw_load(
	const void*image,size_t image_size,const adreno_gmu_fw_region*regions,
	unsigned region_count,adreno_gmu_fw_write_fn write,void*context
);
extern int adreno_gmu_fw_load_legacy(const void*image,size_t size,adreno_gmu_fw_write_fn write,void*context);
/* Memory must be coherent and initialization requires a stopped GMU. */
extern int adreno_hfi_init(
	adreno_hfi*hfi,void*buffer,size_t buffer_size,uint64_t dma_address,
	bool align_messages
);
extern int adreno_hfi_queue_write(
	adreno_hfi_queue*queue,uint32_t id,const uint32_t*message,
	unsigned words,uint32_t*sequence
);
extern int adreno_hfi_queue_read(
	adreno_hfi_queue*queue,uint32_t*message,unsigned capacity,unsigned*words
);


#endif
