/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _AUX_VMXNET3_H
#define _AUX_VMXNET3_H

#include<defines.h>
#include<assert.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<list.h>
#include<kernel/soc/dma.h>
#include<kernel/pci/pci.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include"vmxnet3_defs.h"

struct device;
struct net_device;

typedef struct vmxnet3_adapter{
	pci_dev*pdev;
	struct device*dma_dev;
	struct net_device*netdev;
	uint8_t*bar0;
	uint8_t*bar1;
	vmxnet3_driver_shared*shared;
	vmxnet3_queue_table*queues;
	vmxnet3_tx_desc*tx_ring;
	vmxnet3_tx_comp_desc*tx_comp_ring;
	vmxnet3_rx_desc*rx_ring[2];
	vmxnet3_rx_comp_desc*rx_comp_ring;
	uint8_t*tx_data_ring;
	uint8_t*tx_buffers;
	uint8_t*rx_buffers[2];
	dma_addr_t shared_dma;
	dma_addr_t queues_dma;
	dma_addr_t tx_ring_dma;
	dma_addr_t tx_comp_ring_dma;
	dma_addr_t rx_ring_dma[2];
	dma_addr_t rx_comp_ring_dma;
	dma_addr_t tx_data_ring_dma;
	dma_addr_t tx_buffers_dma;
	dma_addr_t rx_buffers_dma[2];
	spinlock ring_lock;
	spinlock command_lock;
	wait_queue worker_wait;
	task*worker;
	unsigned tx_prod;
	unsigned tx_clean;
	unsigned tx_used;
	unsigned tx_comp_next;
	unsigned rx_prod[2];
	unsigned rx_comp_next;
	uint8_t tx_gen;
	uint8_t tx_comp_gen;
	uint8_t rx_gen[2];
	uint8_t rx_comp_gen;
	uint8_t rx_frame[VMXNET3_MAX_FRAME_SIZE];
	size_t rx_frame_length;
	volatile unsigned irq_active;
	int irq;
	uint8_t revision;
	bool rx_assembling;
	bool rx_bad;
	bool irq_registered;
	bool vectors_allocated;
	bool running;
	bool removing;
	bool shared_published;
	bool link_up;
	bool work_pending;
	bool worker_stopping;
	bool reset_pending;
	bool resetting;
	bool reset_failed;
	volatile unsigned pending_rx_errors;
	volatile unsigned pending_tx_errors;
}vmxnet3_adapter;

extern const struct pci_device_id vmxnet3_pci_ids[];
extern int vmxnet3_probe(pci_dev*pdev,const struct pci_device_id*id);
extern int vmxnet3_pci_quiesce(pci_dev*pdev);
extern void vmxnet3_remove(pci_dev*pdev);

#endif
