/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_USB_CHIPIDEA_UDC_H
#define KERNEL_DRIVERS_USB_CHIPIDEA_UDC_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdio.h>
#include<platform.h>
#include<kernel/core/irq-thread.h>
#include<kernel/core/spinlock.h>
#include<kernel/soc/dma.h>
#include<kernel/usb/usb-gadget.h>
#include"ci.h"

#define CI_UDC_MAX_ENDPOINTS 32U
#define CI_UDC_TD_POOL_COUNT 64U
#define CI_UDC_PAGE_SIZE 4096U
#define CI_UDC_TD_PAGES 5U
#define CI_UDC_POLL_COUNT 10000U
#define CI_UDC_DMA_LIMIT UINT32_MAX
#define CI_UDC_EP0_MAXPACKET 64U
#define CI_UDC_SETUP_RESPONSE 256U

#define CI_TD_TERMINATE BIT(0)
#define CI_TD_ADDR_MASK 0xffffffc0U
#define CI_TD_STATUS (0xffUL<<0)
#define CI_TD_STATUS_TR_ERR BIT(3)
#define CI_TD_STATUS_DT_ERR BIT(5)
#define CI_TD_STATUS_HALTED BIT(6)
#define CI_TD_STATUS_ACTIVE BIT(7)
#define CI_TD_MULTO(n) (((uint32_t)(n)&3U)<<10)
#define CI_TD_IOC BIT(15)
#define CI_TD_TOTAL_BYTES(n) (((uint32_t)(n)&0x7fffU)<<16)
#define CI_TD_TOTAL_BYTES_MASK (0x7fffU<<16)

#define CI_QH_IOS BIT(15)
#define CI_QH_MAX_PKT(n) (((uint32_t)(n)&0x7ffU)<<16)
#define CI_QH_ZLT BIT(29)
#define CI_QH_MULT(n) (((uint32_t)(n)&3U)<<30)

typedef struct ci_hw_td{
	uint32_t next;
	uint32_t token;
	uint32_t page[CI_UDC_TD_PAGES];
}__attribute__((packed,aligned(4)))ci_hw_td;

typedef struct ci_td_slot{
	ci_hw_td td;
}__attribute__((aligned(64)))ci_td_slot;

typedef struct ci_hw_qh{
	uint32_t cap;
	uint32_t curr;
	ci_hw_td td;
	uint32_t reserved;
	usb_ctrlrequest setup;
	uint8_t padding[12];
}__attribute__((packed,aligned(64)))ci_hw_qh;

typedef struct ci_td_node{
	ci_hw_td*ptr;
	dma_addr_t dma;
	size_t length;
	unsigned index;
}ci_td_node;

typedef struct ci_gadget_ep ci_gadget_ep;
typedef struct ci_request{
	usb_request request;
	ci_gadget_ep*ep;
	ci_td_node*tds;
	size_t td_count;
	size_t td_capacity;
	dma_addr_t dma;
	void*bounce;
	dma_addr_t bounce_dma;
	size_t bounce_length;
	bool direction_in;
	bool control_data;
	bool control_status;
	bool set_address;
	bool mapped_owned;
	bool mapped;
	bool hardware_owned;
	uint8_t address;
}ci_request;

struct ci_gadget_ep{
	usb_ep ep;
	ci_gadget*controller;
	ci_hw_qh*qh;
	dma_addr_t qh_dma;
	list_queue requests;
	ci_request*active;
	char name[16];
	unsigned number;
	uint8_t type;
	bool direction_in;
	bool control;
	bool configured;
};

typedef enum ci_ep0_phase{
	CI_EP0_IDLE,
	CI_EP0_DATA,
	CI_EP0_STATUS,
	CI_EP0_DELAYED,
}ci_ep0_phase;

typedef struct ci_gadget{
	ci_hdrc*ci;
	device*dma_dev;
	spinlock lock;
	ci_hw_qh*qh;
	dma_addr_t qh_dma;
	ci_td_slot*tds;
	dma_addr_t tds_dma;
	uint64_t td_bitmap;
	ci_gadget_ep eps[CI_UDC_MAX_ENDPOINTS];
	ci_gadget_ep*ep0;
	usb_gadget gadget;
	usb_request*ep0_data;
	usb_request*ep0_status;
	uint8_t ep0_response[CI_UDC_SETUP_RESPONSE];
	char gadget_name[32];
	unsigned ep_count;
	uint32_t pending_status;
	irq_thread*irq_thread;
	unsigned setup_count;
	unsigned irq_trace_count;
	size_t ep0_host_length;
	size_t ep0_response_length;
	ci_ep0_phase ep0_phase;
	uint8_t ep0_address;
	bool ep0_setaddr;
	bool registered;
	bool irq_registered;
	bool initialized;
	bool active;
}ci_gadget;

extern ci_request*ci_request_from_usb(usb_request*request);
extern ci_gadget_ep*ci_gadget_ep_from_usb(usb_ep*ep);
extern uint32_t ci_udc_read_reg(ci_gadget*g,size_t offset);
extern int ci_udc_write_reg(ci_gadget*g,size_t offset,uint32_t value);
extern unsigned ci_udc_qh_index(ci_gadget*g,unsigned number,bool direction_in);
extern unsigned ci_udc_prime_bit(unsigned number,bool direction_in);
extern unsigned ci_udc_complete_bit(ci_gadget*g,unsigned physical);
extern ci_gadget_ep*ci_udc_ep_for_index(ci_gadget*g,unsigned index);

extern int ci_udc_init(ci_gadget*g,ci_hdrc*ci,device*dma_dev,unsigned ep_count);
extern int ci_udc_destroy(ci_gadget*g);
extern int ci_udc_activate(ci_gadget*g,bool active);
extern void ci_udc_ep_set_dir(ci_gadget_ep*ep,bool direction_in);
extern ci_gadget_ep*ci_udc_ep_init(
	ci_gadget*g,unsigned number,bool direction_in,uint8_t type,uint16_t maxpacket
);
extern ci_gadget_ep*ci_udc_ep_init_control(ci_gadget*g,uint16_t maxpacket);
extern int ci_udc_ep_hw_enable(ci_gadget_ep*ep);
extern int ci_udc_ep_hw_disable(ci_gadget_ep*ep);
extern bool ci_udc_ep_idle(ci_gadget_ep*ep,int*pending);
extern int ci_udc_flush(ci_gadget_ep*ep);
extern int ci_udc_prime(ci_gadget_ep*ep);
extern int ci_udc_start(ci_gadget_ep*ep);
extern bool ci_udc_extend(ci_gadget_ep*ep,dma_addr_t last,dma_addr_t first);
extern int ci_udc_set_halt(ci_gadget_ep*ep,bool value);
extern int ci_udc_map_request(ci_request*request);
extern void ci_udc_unmap_request(ci_request*request,bool copy_back);
extern int ci_udc_prepare_tds(ci_request*request,size_t max_tds);
extern void ci_udc_free_tds(ci_request*request);
extern int ci_udc_queue(ci_gadget_ep*ep,usb_request*request);
extern int ci_udc_dequeue(ci_gadget_ep*ep,usb_request*request);
extern int ci_udc_complete_next(ci_gadget_ep*ep,int status);
extern int ci_udc_nuke(ci_gadget_ep*ep,int status);
extern bool ci_request_failed(const ci_request*request);
extern bool ci_request_done(ci_request*request,int*status,size_t*actual);

extern int ci_core_hw_ep_count(ci_hdrc*ci,unsigned*count);
extern int ci_core_controller_reset(ci_hdrc*ci);
extern int ci_core_device_mode(ci_hdrc*ci);
extern int ci_core_host_mode(ci_hdrc*ci);
extern int ci_core_host_config(ci_hdrc*ci);
extern int ci_core_device_reset(ci_hdrc*ci);

extern int ci_udc_control_setup(ci_gadget*g);
extern void ci_udc_control_request_done(ci_gadget*g,ci_request*request,int status);
extern void ci_udc_control_reset(ci_gadget*g,bool complete_delayed);

extern const usb_ep_ops ci_udc_ep_ops;
extern const usb_gadget_ops ci_gadget_ops;

#endif
