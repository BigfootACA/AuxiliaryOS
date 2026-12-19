/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_BASE_DMA_PRIVATE_H
#define KERNEL_DRIVERS_BASE_DMA_PRIVATE_H

#include <defines.h>
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/mm/cache.h>
#include <kernel/core/kernel.h>
#include <kernel/mm/memory.h>
#include <kernel/core/fdt.h>
#include <kernel/mm/fault.h>
#include <kernel/core/of.h>
#include <kernel/core/driver.h>
#include <kernel/soc/dma.h>
#include <kernel/soc/iommu.h>
#include <platform.h>

extern spinlock dma_devices_lock;
extern dma_device*dma_devices;

typedef enum dma_iommu_test_event{
	DMA_IOMMU_TEST_DOMAIN_PINNED,
}dma_iommu_test_event;
typedef void(*dma_iommu_test_hook)(device*dev,dma_iommu_test_event event,void*data);
extern void dma_iommu_test_set_hook(dma_iommu_test_hook hook,void*data);

#endif
