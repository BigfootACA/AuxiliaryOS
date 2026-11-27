/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_DRIVERS_USB_HOST_XHCI_H
#define _KERNEL_DRIVERS_USB_HOST_XHCI_H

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
#include<kernel/task/sync.h>
#include<kernel/usb/usb.h>
#include"hcd-platform.h"

#define XHCI_TRBS_PER_RING (PAGE_SIZE/16U)
#define XHCI_MAX_ENDPOINT_CONTEXTS 32
#define XHCI_MAX_SPEED_IDS 16
#define XHCI_MAX_PRIMARY_STREAMS(p) (1U<<(((((p)>>12)&0xfU)+1U)))
#define XHCI_EP_MAX_STREAMS(p)       (((uint32_t)(p)&0x1fU)<<10)
#define XHCI_EP_MAX_STREAMS_MASK     (0x1fU<<10)
#define XHCI_EP_LINEAR_STREAM_ARRAY  BIT(15)
#define XHCI_STREAM_CONTEXT_PRIMARY  (1U<<1)

#define XHCI_CMD_RUN                 BIT(0)
#define XHCI_CMD_RESET               BIT(1)
#define XHCI_CMD_INTERRUPT_ENABLE    BIT(2)
#define XHCI_CMD_INTERRUPT_MASK      (BIT(2)|BIT(3)|BIT(10))
#define XHCI_STS_HALTED              BIT(0)
#define XHCI_STS_FATAL               BIT(2)
#define XHCI_STS_EVENT_INTERRUPT     BIT(3)
#define XHCI_STS_PORT_CHANGE         BIT(4)
#define XHCI_STS_CNR                 BIT(11)
#define XHCI_MAX_HALT_MS             32U
#define XHCI_RESET_LONG_MS           10000U
#define XHCI_STS_IRQ_MASK            (XHCI_STS_FATAL|\
	XHCI_STS_EVENT_INTERRUPT|XHCI_STS_PORT_CHANGE)
#define XHCI_IMAN_PENDING            BIT(0)
#define XHCI_IMAN_ENABLE             BIT(1)
#define XHCI_PORT_CCS                BIT(0)
#define XHCI_PORT_PED                BIT(1)
#define XHCI_PORT_RESET              BIT(4)
#define XHCI_PORT_POWER              BIT(9)
#define XHCI_PORT_SPEED(v)           (((v)>>10)&0xfU)
#define XHCI_PORT_CONNECT_CHANGE     BIT(17)
#define XHCI_PORT_CHANGE_MASK        (0x7fU<<17)
#define XHCI_PORT_RO                 (BIT(0)|BIT(3)|(0xfU<<10)|BIT(30))
#define XHCI_PORT_RWS                ((0xfU<<5)|BIT(9)|(3U<<14)|(7U<<25))
#define XHCI_PORT_NEUTRAL(v)         ((v)&(XHCI_PORT_RO|XHCI_PORT_RWS))

#define XHCI_TRB_CYCLE               BIT(0)
#define XHCI_TRB_TOGGLE              BIT(1)
#define XHCI_TRB_ISP                 BIT(2)
#define XHCI_TRB_CHAIN               BIT(4)
#define XHCI_TRB_IOC                 BIT(5)
#define XHCI_TRB_IDT                 BIT(6)
#define XHCI_TRB_TBC(v)              (((uint32_t)(v)&0x3U)<<7)
#define XHCI_TRB_TLBPC(v)            (((uint32_t)(v)&0xfU)<<16)
#define XHCI_TRB_FRAME_ID(v)         (((uint32_t)(v)&0x7ffU)<<20)
#define XHCI_TRB_SIA                 BIT(31)
#define XHCI_TRB_DIR_IN              BIT(16)
#define XHCI_TRB_TYPE(n)             ((uint32_t)(n)<<10)
#define XHCI_TRB_GET_TYPE(v)         (((v)>>10)&0x3fU)
#define XHCI_TRB_SLOT(v)             ((uint8_t)((v)>>24))
#define XHCI_TRB_ENDPOINT(v)         ((uint8_t)(((v)>>16)&0x1fU))
#define XHCI_TRB_CC(v)               ((uint8_t)((v)>>24))

#define XHCI_COMP_SUCCESS            1U
#define XHCI_COMP_DATA_BUFFER_ERROR  2U
#define XHCI_COMP_BABBLE             3U
#define XHCI_COMP_USB_TRANSACTION    4U
#define XHCI_COMP_STALL              6U
#define XHCI_COMP_SHORT_PACKET       13U
#define XHCI_COMP_RING_UNDERRUN      14U
#define XHCI_COMP_RING_OVERRUN       15U
#define XHCI_COMP_BANDWIDTH_OVERRUN  18U
#define XHCI_COMP_INCOMPATIBLE       22U
#define XHCI_COMP_MISSED_SERVICE     23U
#define XHCI_COMP_STOPPED            26U
#define XHCI_COMP_STOPPED_INVALID    27U
#define XHCI_COMP_STOPPED_SHORT      28U
#define XHCI_COMP_ISOCH_OVERRUN      31U
#define XHCI_COMP_SPLIT_TRANSACTION  36U

#define XHCI_HCC_CFC                 BIT(11)
#define XHCI_MFINDEX_MASK            0x3fffU

enum xhci_trb_type{
	XHCI_TRB_NORMAL=1,
	XHCI_TRB_SETUP=2,
	XHCI_TRB_DATA=3,
	XHCI_TRB_STATUS=4,
	XHCI_TRB_ISOCH=5,
	XHCI_TRB_LINK=6,
	XHCI_TRB_ENABLE_SLOT=9,
	XHCI_TRB_DISABLE_SLOT=10,
	XHCI_TRB_ADDRESS_DEVICE=11,
	XHCI_TRB_CONFIGURE_ENDPOINT=12,
	XHCI_TRB_EVALUATE_CONTEXT=13,
	XHCI_TRB_RESET_ENDPOINT=14,
	XHCI_TRB_STOP_ENDPOINT=15,
	XHCI_TRB_SET_DEQUEUE=16,
	XHCI_TRB_RESET_DEVICE=17,
	XHCI_TRB_TRANSFER_EVENT=32,
	XHCI_TRB_COMMAND_COMPLETION=33,
	XHCI_TRB_PORT_STATUS=34,
};

typedef struct xhci_trb{
	uint32_t parameter_lo;
	uint32_t parameter_hi;
	uint32_t status;
	uint32_t control;
}__attribute__((packed,aligned(16)))xhci_trb;

typedef struct xhci_ring{
	xhci_trb*trbs;
	dma_addr_t dma;
	unsigned enqueue;
	unsigned dequeue;
	unsigned count;
	uint8_t cycle;
	bool linked;
}xhci_ring;

typedef struct xhci_stream_context{
	uint64_t stream_ring;
	uint32_t reserved[2];
}__attribute__((packed,aligned(16)))xhci_stream_context;

typedef struct xhci_stream_info{
	xhci_stream_context*contexts;
	dma_addr_t contexts_dma;
	void*contexts_allocation;
	dma_addr_t contexts_allocation_dma;
	size_t contexts_allocation_size;
	xhci_ring*rings;
	unsigned context_count;
	unsigned stream_count;
}xhci_stream_info;

typedef struct xhci_erst_entry{
	uint64_t address;
	uint32_t size;
	uint32_t reserved;
}__attribute__((packed,aligned(16)))xhci_erst_entry;

typedef struct xhci_endpoint{
	xhci_ring ring;
	xhci_stream_info*stream_info;
	usb_endpoint*host_endpoint;
	mutex transfer_lock;
	void*bounce_cpu;
	dma_addr_t bounce_dma;
	uint8_t dci;
	uint8_t address;
	uint8_t type;
	uint8_t max_burst;
	uint8_t mult;
	uint8_t interval;
	uint16_t max_packet;
	uint16_t max_esit_payload;
	bool configured;
}xhci_endpoint;

typedef struct xhci_device{
	usb_device*udev;
	struct xhci_device*quarantine_next;
	uint8_t slot_id;
	void*input_context;
	dma_addr_t input_dma;
	void*device_context;
	dma_addr_t device_dma;
	void*quarantine_cpu;
	dma_addr_t quarantine_dma;
	size_t quarantine_length;
	xhci_endpoint endpoints[XHCI_MAX_ENDPOINT_CONTEXTS];
	uint8_t speed_id;
	bool quarantined;
}xhci_device;

typedef struct xhci_port_protocol{
	usb_speed speed[XHCI_MAX_SPEED_IDS];
	uint64_t bitrate[XHCI_MAX_SPEED_IDS];
	uint8_t major;
	uint8_t minor;
	uint8_t psi_count;
	bool valid;
}xhci_port_protocol;

typedef struct xhci_controller{
	usb_hcd hcd;
	device*dev;
	pci_dev*pdev;
	uint8_t*base;
	uint8_t*op;
	uint8_t*runtime;
	uint8_t*doorbells;
	size_t length;
	uint16_t version;
	unsigned max_slots;
	unsigned max_ports;
	unsigned context_size;
	unsigned page_size;
	unsigned scratchpad_count;
	uint32_t hcc_params;
	xhci_port_protocol*port_protocols;
	xhci_ring command_ring;
	xhci_ring event_ring;
	mutex submission_lock;
	mutex command_lock;
	mutex event_lock;
	xhci_trb*pending_events;
	unsigned pending_event_count;
	unsigned pending_event_capacity;
	xhci_erst_entry*erst;
	dma_addr_t erst_dma;
	uint64_t*dcbaa;
	dma_addr_t dcbaa_dma;
	uint64_t*scratchpad_array;
	dma_addr_t scratchpad_array_dma;
	void**scratchpads;
	xhci_device*quarantined_devices;
	usb_hcd_resources resources;
	usb_hcd_irq irq;
	uint8_t max_endpoint_interval;
	bool running;
	bool dma_quiesced;
	bool dma_retained;
	bool dead;
	bool irq_quiescing;
	bool submissions_blocked;
	bool platform_resources;
	bool pci_enabled;
	bool force_32bit_dma;
	bool trb_overfetch;
	unsigned interrupt_readers;
}xhci_controller;

enum xhci_failure_trace_kind {
	XHCI_TRACE_ALLOC,
	XHCI_TRACE_ADDRESS,
	XHCI_TRACE_COMMAND,
	XHCI_TRACE_KINDS,
};

extern bool xhci_failure_trace_allowed(enum xhci_failure_trace_kind kind);

/* OS handoff only: retire ordinary task publishers before drain/stop. Existing
 * URBs remain owned; these methods never unregister devices or free DMA. */
extern int xhci_handoff_prepare(xhci_controller*xhci,void**prepared);
extern int xhci_handoff_drain(void*prepared,uint64_t timeout_ms);
extern void xhci_handoff_rollback(void*prepared);
extern void xhci_handoff_release(void*prepared);
extern int xhci_handoff_stop(void*prepared,uint64_t timeout_ms);

extern int xhci_controller_init(xhci_controller*xhci,device*dev,pci_dev*pdev,void*base,size_t length,const char*name);
extern int xhci_controller_destroy(xhci_controller*xhci);
extern bool xhci_pci_should_retain(const xhci_controller*xhci);
extern bool xhci_pci_remove_retains(xhci_controller*xhci);
extern int xhci_scan_ports(xhci_controller*xhci);
extern int xhci_parse_protocols(xhci_controller*xhci);
extern usb_speed xhci_speed_from_id(const xhci_controller*xhci,unsigned port,unsigned speed_id);
extern int xhci_reset_root_port(xhci_controller*xhci,unsigned port,usb_speed*speed);
extern uint8_t xhci_device_speed_id(xhci_controller*xhci,const usb_device*udev);

extern int xhci_alloc_controller_memory(xhci_controller*xhci);
extern void xhci_free_controller_memory(xhci_controller*xhci);
extern int xhci_ring_alloc(xhci_controller*xhci,xhci_ring*ring,bool linked);
extern void xhci_ring_free(xhci_controller*xhci,xhci_ring*ring);
extern xhci_trb*xhci_ring_enqueue(
	xhci_controller*xhci,xhci_ring*ring,uint64_t parameter,uint32_t status,uint32_t control,dma_addr_t*trb_dma
);
extern xhci_trb*xhci_ring_enqueue_staged(
	xhci_controller*xhci,xhci_ring*ring,uint64_t parameter,uint32_t status,uint32_t control,dma_addr_t*trb_dma
);
extern bool xhci_ring_trb_is_staged(const xhci_ring*ring,dma_addr_t trb_dma,uint8_t producer_cycle);
extern void xhci_ring_rollback(
	xhci_controller*xhci,xhci_ring*ring,unsigned enqueue,uint8_t cycle,
	dma_addr_t first,unsigned count
);
extern int xhci_ring_publish(xhci_controller*xhci,xhci_ring*ring,dma_addr_t trb_dma);
extern void xhci_reinitialize_ring(xhci_controller*xhci,xhci_ring*ring);
extern void xhci_free_stream_info(xhci_controller*xhci,xhci_stream_info*info);
extern void xhci_clear_endpoint_state(xhci_controller*xhci,xhci_endpoint*ep);
extern int xhci_command(xhci_controller*xhci,uint64_t parameter,uint32_t status,uint32_t control,xhci_trb*completion);
extern int xhci_wait_transfer(
	xhci_controller*xhci,uint8_t slot,uint8_t dci,dma_addr_t expected,
	const xhci_ring*ring,dma_addr_t first,dma_addr_t last,
	xhci_trb*event,usb_urb*urb,unsigned timeout_ms
);
extern int xhci_discard_endpoint_events(xhci_controller*xhci,uint8_t slot,uint8_t dci);
extern int xhci_discard_slot_events(xhci_controller*xhci,uint8_t slot);
extern int xhci_collect_events(xhci_controller*xhci);
extern int xhci_submit_urb(usb_hcd*hcd,usb_urb*urb);

extern int xhci_alloc_device(xhci_controller*xhci,usb_device*udev);
extern void xhci_free_usb_device(xhci_controller*xhci,usb_device*udev);
extern void xhci_free_quarantined_devices(xhci_controller*xhci);
extern int xhci_address_device(xhci_controller*xhci,xhci_device*xdev,bool bsr);
extern int xhci_configure_endpoint(xhci_controller*xhci,xhci_device*xdev,usb_endpoint*endpoint);
extern int xhci_update_ep0(xhci_controller*xhci,xhci_device*xdev);
extern int xhci_drop_endpoints(xhci_controller*xhci,xhci_device*xdev);
extern int xhci_reset_endpoint(xhci_controller*xhci,xhci_device*xdev,uint8_t address);
extern int xhci_abort_endpoint(xhci_controller*xhci,xhci_device*xdev,uint8_t dci,unsigned stream_id);
extern int xhci_alloc_streams(usb_hcd*hcd,usb_device*udev,usb_endpoint**endpoints,unsigned endpoint_count,unsigned stream_count);
extern int xhci_free_streams(usb_hcd*hcd,usb_device*udev,usb_endpoint**endpoints,unsigned endpoint_count);
extern int xhci_configure_hub(xhci_controller*xhci,xhci_device*xdev,unsigned ports,unsigned tt_think_time,bool multi_tt);

#endif
