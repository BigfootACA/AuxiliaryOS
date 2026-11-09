/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _KERNEL_DRIVERS_USB_HOST_UHCI_HCD_H
#define _KERNEL_DRIVERS_USB_HOST_UHCI_HCD_H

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
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/soc/dma.h>
#include<kernel/mm/mmio.h>
#include<kernel/time/timer.h>
#include<kernel/usb/usb.h>
#include"../uhci.h"

#define UHCI_REG_COMMAND        0x00U
#define UHCI_REG_STATUS         0x02U
#define UHCI_REG_INTERRUPT      0x04U
#define UHCI_REG_FRAME_NUMBER   0x06U
#define UHCI_REG_FRAME_BASE     0x08U
#define UHCI_REG_SOF            0x0cU
#define UHCI_REG_PORT(n)        (0x10U+((n)-1U)*2U)

#define UHCI_COMMAND_RUN        BIT(0)
#define UHCI_COMMAND_RESET      BIT(1)
#define UHCI_COMMAND_CONFIGURED BIT(6)
#define UHCI_COMMAND_MAX_PACKET BIT(7)

#define UHCI_STATUS_INTERRUPT   BIT(0)
#define UHCI_STATUS_ERROR       BIT(1)
#define UHCI_STATUS_RESUME      BIT(2)
#define UHCI_STATUS_SYSTEM      BIT(3)
#define UHCI_STATUS_PROCESS     BIT(4)
#define UHCI_STATUS_HALTED      BIT(5)
#define UHCI_STATUS_EVENTS      (UHCI_STATUS_INTERRUPT|UHCI_STATUS_ERROR|UHCI_STATUS_RESUME|UHCI_STATUS_SYSTEM|UHCI_STATUS_PROCESS)

#define UHCI_INTERRUPT_TIMEOUT  BIT(0)
#define UHCI_INTERRUPT_RESUME   BIT(1)
#define UHCI_INTERRUPT_IOC      BIT(2)
#define UHCI_INTERRUPT_SHORT    BIT(3)
#define UHCI_INTERRUPT_ALL      (UHCI_INTERRUPT_TIMEOUT|UHCI_INTERRUPT_RESUME|UHCI_INTERRUPT_IOC|UHCI_INTERRUPT_SHORT)

#define UHCI_PORT_CONNECT       BIT(0)
#define UHCI_PORT_CONNECT_CHANGE BIT(1)
#define UHCI_PORT_ENABLE        BIT(2)
#define UHCI_PORT_ENABLE_CHANGE BIT(3)
#define UHCI_PORT_RESUME        BIT(6)
#define UHCI_PORT_RESERVED_ONE  BIT(7)
#define UHCI_PORT_LOW_SPEED     BIT(8)
#define UHCI_PORT_RESET         BIT(9)
#define UHCI_PORT_OVERCURRENT   BIT(10)
#define UHCI_PORT_OVERCURRENT_CHANGE BIT(11)
#define UHCI_PORT_SUSPEND       BIT(12)
#define UHCI_PORT_WRITE_ZERO    (BIT(13)|BIT(14)|BIT(15))
#define UHCI_PORT_CHANGE_MASK   (UHCI_PORT_CONNECT_CHANGE|UHCI_PORT_ENABLE_CHANGE|UHCI_PORT_OVERCURRENT_CHANGE)

#define UHCI_LINK_TERMINATE     1U
#define UHCI_LINK_QH            2U
#define UHCI_LINK_DEPTH         4U

#define UHCI_TD_SHORT_PACKET    BIT(29)
#define UHCI_TD_ERROR_COUNT(n)  (((uint32_t)(n)&3U)<<27)
#define UHCI_TD_LOW_SPEED       BIT(26)
#define UHCI_TD_ISOCHRONOUS     BIT(25)
#define UHCI_TD_IOC             BIT(24)
#define UHCI_TD_ACTIVE          BIT(23)
#define UHCI_TD_STALLED         BIT(22)
#define UHCI_TD_BUFFER_ERROR    BIT(21)
#define UHCI_TD_BABBLE          BIT(20)
#define UHCI_TD_NAK             BIT(19)
#define UHCI_TD_CRC_TIMEOUT     BIT(18)
#define UHCI_TD_BITSTUFF        BIT(17)
#define UHCI_TD_ACTUAL_MASK     0x7ffU
#define UHCI_TD_ERROR_MASK      (UHCI_TD_STALLED|UHCI_TD_BUFFER_ERROR|UHCI_TD_BABBLE|UHCI_TD_CRC_TIMEOUT|UHCI_TD_BITSTUFF)

#define UHCI_TOKEN_SETUP        0x2dU
#define UHCI_TOKEN_IN           0x69U
#define UHCI_TOKEN_OUT          0xe1U
#define UHCI_TOKEN_DEVICE(n)    (((uint32_t)(n)&0x7fU)<<8)
#define UHCI_TOKEN_ENDPOINT(n)  (((uint32_t)(n)&0xfU)<<15)
#define UHCI_TOKEN_TOGGLE       BIT(19)
#define UHCI_TOKEN_LENGTH(n)    ((((uint32_t)(n)-1U)&0x7ffU)<<21)

#define UHCI_PCI_LEGACY         0xc0U
#define UHCI_PCI_LEGACY_DEFAULT 0x2000U

typedef struct uhci_bounce{
	void*cpu;
	dma_addr_t dma;
	size_t length;
	dma_direction direction;
}uhci_bounce;

typedef struct uhci_transfer{
	void*block;
	dma_addr_t dma;
	size_t block_size;
	uhci_qh*qh;
	uhci_td*tds;
	size_t*lengths;
	unsigned td_count;
	unsigned data_first;
	unsigned data_count;
	unsigned status_index;
	unsigned interval;
	unsigned phase;
	bool control;
	bool in;
	bool periodic;
	bool isochronous;
	bool linked;
}uhci_transfer;

static inline void*uhci_setup_packet_cpu(uhci_transfer*transfer){
	return (uint8_t*)transfer->block+transfer->block_size-sizeof(usb_ctrlrequest);
}

static inline dma_addr_t uhci_setup_packet_dma(uhci_transfer*transfer){
	return transfer->dma+(dma_addr_t)((uint8_t*)uhci_setup_packet_cpu(transfer)-
		(uint8_t*)transfer->block);
}

extern uint8_t uhci_readb(uhci_controller*uhci,unsigned offset);
extern uint16_t uhci_readw(uhci_controller*uhci,unsigned offset);
extern uint32_t uhci_readl(uhci_controller*uhci,unsigned offset);
extern void uhci_writeb(uhci_controller*uhci,unsigned offset,uint8_t value);
extern void uhci_writew(uhci_controller*uhci,unsigned offset,uint16_t value);
extern void uhci_writel(uhci_controller*uhci,unsigned offset,uint32_t value);
extern bool uhci_irq_handler(unsigned irq,void*arg);
extern int uhci_wait16(uhci_controller*uhci,unsigned offset,uint16_t mask,uint16_t expected,unsigned timeout_ms);
extern bool uhci_dma32(dma_addr_t dma,size_t size);
extern unsigned uhci_frame_number(uhci_controller*uhci);
extern void uhci_frame_list_clear(uhci_controller*uhci);
extern int uhci_start(usb_hcd*hcd);
extern void uhci_enable_interrupts(uhci_controller*uhci);
extern void uhci_stop(usb_hcd*hcd);
extern uhci_device_state*uhci_device_state_get(usb_device*udev,bool allocate);
extern int uhci_reset_root_port(uhci_controller*uhci,unsigned port,usb_speed*speed);
extern int uhci_reset_device(usb_hcd*hcd,usb_device*udev);
extern void uhci_free_device(usb_hcd*hcd,usb_device*udev);
extern int uhci_bounce_map(uhci_controller*uhci,usb_urb*urb,bool in,uhci_bounce*bounce);
extern void uhci_bounce_unmap(uhci_controller*uhci,usb_urb*urb,uhci_bounce*bounce,bool in,bool copy);
extern void uhci_bounce_unmap_iso(uhci_controller*uhci,usb_urb*urb,uhci_bounce*bounce,bool in);
extern dma_addr_t uhci_td_dma(const uhci_transfer*transfer,unsigned index);
extern int uhci_alloc_transfer(uhci_controller*uhci,usb_urb*urb,uhci_bounce*bounce,uhci_transfer*transfer,uhci_device_state*state);
extern void uhci_free_transfer(uhci_controller*uhci,uhci_transfer*transfer);
extern int uhci_schedule(uhci_controller*uhci,uhci_transfer*transfer,usb_urb*urb,bool enable);
extern int uhci_wait_transfer(uhci_controller*uhci,uhci_transfer*transfer,usb_urb*urb);
extern void uhci_collect_transfer(uhci_controller*uhci,uhci_transfer*transfer,usb_urb*urb);
extern void uhci_update_toggle(uhci_controller*uhci,usb_urb*urb,uhci_transfer*transfer,uhci_device_state*state,int result);
extern void uhci_control_state(usb_urb*urb,uhci_device_state*state,int result);
extern const usb_hcd_ops uhci_ops;

#endif
