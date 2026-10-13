/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _KERNEL_DRIVERS_USB_HOST_UHCI_H
#define _KERNEL_DRIVERS_USB_HOST_UHCI_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<platform.h>
#include<kernel/soc/dma.h>
#include<kernel/pci/pci.h>
#include<kernel/usb/usb.h>
#include"hcd-platform.h"

#define UHCI_NUM_FRAMES     1024U
#define UHCI_MAX_ROOT_PORTS 7U

typedef struct uhci_td{
	uint32_t link;
	uint32_t status;
	uint32_t token;
	uint32_t buffer;
}__attribute__((aligned(16)))uhci_td;

typedef struct uhci_qh{
	uint32_t link;
	uint32_t element;
	uint32_t reserved[2];
}__attribute__((aligned(16)))uhci_qh;

typedef struct uhci_device_state{
	uint16_t toggle[2];
}uhci_device_state;

typedef struct uhci_controller{
	usb_hcd hcd;
	device*dev;
	pci_dev*pdev;
	uint8_t*base;
	size_t length;
	uint32_t*frame_list;
	dma_addr_t frame_dma;
	void*terminal_block;
	dma_addr_t terminal_dma;
	uhci_qh*terminal_qh;
	uhci_td*terminal_td;
	unsigned max_ports;
	usb_hcd_irq irq;
	bool running;
	bool dma_quiesced;
	bool irq_ready;
	bool pci_enabled;
	bool oc_low;
	bool wait_for_hp;
}uhci_controller;

extern int uhci_controller_init(uhci_controller*uhci,device*dev,pci_dev*pdev,void*base,size_t length,const char*name);
extern int uhci_controller_destroy(uhci_controller*uhci);
extern int uhci_scan_ports(uhci_controller*uhci);

#endif
