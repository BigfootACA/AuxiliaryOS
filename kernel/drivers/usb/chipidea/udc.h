/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_USB_CHIPIDEA_UDC_H
#define KERNEL_DRIVERS_USB_CHIPIDEA_UDC_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdio.h>
#include<platform.h>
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

#define CI_TD_TERMINATE BIT(0)
#define CI_TD_ADDR_MASK (0xfffffffeUL<<5)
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
	bool mapped_owned;
	bool mapped;
	bool hardware_owned;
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
	bool configured;
};

typedef struct ci_gadget{
	ci_hdrc*ci;
	device*dma_dev;
	spinlock lock;
	ci_hw_qh*qh;
	dma_addr_t qh_dma;
	ci_hw_td*tds;
	dma_addr_t tds_dma;
	uint64_t td_bitmap;
	ci_gadget_ep eps[CI_UDC_MAX_ENDPOINTS];
	unsigned ep_count;
	bool initialized;
	bool active;
}ci_gadget;

extern ci_request*ci_request_from_usb(usb_request*request);
extern ci_gadget_ep*ci_gadget_ep_from_usb(usb_ep*ep);

extern int ci_udc_init(ci_gadget*g,ci_hdrc*ci,device*dma_dev,unsigned ep_count);
extern int ci_udc_destroy(ci_gadget*g);
extern int ci_udc_activate(ci_gadget*g,bool active);
extern ci_gadget_ep*ci_udc_ep_init(
	ci_gadget*g,unsigned number,bool direction_in,uint8_t type,uint16_t maxpacket
);
extern int ci_udc_flush(ci_gadget_ep*ep);
extern int ci_udc_prime(ci_gadget_ep*ep);
extern int ci_udc_start(ci_gadget_ep*ep);
extern int ci_udc_set_halt(ci_gadget_ep*ep,bool value);
extern int ci_udc_map_request(ci_request*request);
extern void ci_udc_unmap_request(ci_request*request,bool copy_back);
extern int ci_udc_prepare_tds(ci_request*request,size_t max_tds);
extern void ci_udc_free_tds(ci_request*request);
extern int ci_udc_queue(ci_gadget_ep*ep,usb_request*request);
extern int ci_udc_dequeue(ci_gadget_ep*ep,usb_request*request);
extern int ci_udc_complete_next(ci_gadget_ep*ep,int status);
extern int ci_udc_nuke(ci_gadget_ep*ep,int status);
extern bool ci_request_done(ci_request*request,int*status,size_t*actual);

extern const usb_ep_ops ci_udc_ep_ops;

#endif
