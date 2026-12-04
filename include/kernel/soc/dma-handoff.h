/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Machine handoff of a platform device's DMA, for drivers with no bus participant. */

#ifndef _KERNEL_DMA_HANDOFF_H
#define _KERNEL_DMA_HANDOFF_H

#include<kernel/core/device-handoff.h>

struct device;

typedef struct device_dma_handoff {
	device_handoff_participant participant;
	device_handoff_participant *suppliers[2];
	struct device *dev;
	/* Stops the hardware's DMA and confirms it; NULL if only the CPU uses it. */
	int (*stop)(struct device *dev);
	struct device_dma_handoff *next;
} device_dma_handoff;

/*
 * Registers after the device's IOMMU, which then outlives it at handoff.
 * Stop runs with tasks frozen: it must not sleep, allocate or take mutexes.
 */
extern int device_dma_handoff_register(device_dma_handoff *handoff, struct device *dev,
				       int (*stop)(struct device *dev));
/* Orders this device's stop before an extra supplier, such as its bus host. */
extern int device_dma_handoff_register_after(device_dma_handoff *handoff, struct device *dev,
					     int (*stop)(struct device *dev),
					     device_dma_handoff *supplier);
/* For an IOMMU: stops after every DMA producer, including those that do not
 * name it as a supplier, so its stop sees which of them stopped mastering. */
extern int device_dma_handoff_register_translator(device_dma_handoff *handoff, struct device *dev,
						  int (*stop)(struct device *dev));
extern int device_dma_handoff_unregister(device_dma_handoff *handoff);

typedef enum device_dma_handoff_mode {
	DEVICE_DMA_HANDOFF_DEFAULT,
	DEVICE_DMA_HANDOFF_IDENTITY,
	DEVICE_DMA_HANDOFF_UNMAP,
} device_dma_handoff_mode;

extern device_dma_handoff_mode device_dma_handoff_get_mode(void);
extern void device_dma_handoff_set_mode(device_dma_handoff_mode mode);
extern bool device_dma_handoff_engine_identity(void);

#endif
