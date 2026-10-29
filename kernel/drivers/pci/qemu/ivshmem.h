/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_PCI_QEMU_IVSHMEM_H
#define KERNEL_DRIVERS_PCI_QEMU_IVSHMEM_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/pci/pci.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>

typedef struct ivshmem_device{
	pci_dev*pdev;
	uint8_t*mmio;
	uint8_t*shared;
	size_t shared_size;
	uint32_t position;
	unsigned index;
	unsigned irq;
	bool vectors_allocated;
	bool irq_registered;
	bool published;
	bool doorbell_only;
	bool removing;
	spinlock lock;
	mutex shm_lock;
	char path[64];
	ipcbus_kchannel*events;
	ipcbus_kmethod*doorbell;
	ipcbus_kmethod*shared_memory;
	ipcbus_kproperty*info;
	file*backing;
	work_struct irq_work;
	uint32_t pending;
}ivshmem_device;

extern int ivshmem_publish(ivshmem_device*device,const char*path);
extern void ivshmem_unpublish(ivshmem_device*device);

#endif
