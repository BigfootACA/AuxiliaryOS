/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_ROCKER_PRIVATE_H
#define _KERNEL_ROCKER_PRIVATE_H

#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/irq.h>
#include<kernel/core/initdata.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/mmio.h>
#include<kernel/net/ethernet.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/switchdev.h>
#include<kernel/pci/pci.h>
#include<kernel/soc/dma.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include"rocker-hw.h"

typedef struct rocker rocker;
typedef struct rocker_port rocker_port;
typedef struct rocker_ring rocker_ring;

typedef struct rocker_wait{
	wait_queue queue;
	bool done;
	bool nowait;
}rocker_wait;

typedef enum rocker_pending_event_type{
	ROCKER_PENDING_EVENT_LINK,
	ROCKER_PENDING_EVENT_FDB,
}rocker_pending_event_type;

typedef struct rocker_pending_event{
	rocker_pending_event_type type;
	rocker_port*port;
	union{
		bool linkup;
		struct{
			uint8_t address[6];
			uint16_t vid;
		}fdb;
	}data;
}rocker_pending_event;

struct rocker_ring{
	rocker*owner;
	uint32_t type;
	uint32_t size;
	uint32_t head;
	uint32_t tail;
	bool consumer;
	spinlock lock;
	rocker_desc*desc;
	dma_addr_t desc_dma;
	uint8_t*data;
	dma_addr_t data_dma;
	uint8_t*packets;
	dma_addr_t packets_dma;
	size_t data_size;
	size_t packet_size;
	rocker_wait*waits;
};

struct rocker_port{
	rocker*owner;
	net_device*netdev;
	unsigned number;
	unsigned pport;
	unsigned tx_irq;
	unsigned rx_irq;
	rocker_ring tx_ring;
	rocker_ring rx_ring;
	spinlock lock;
	wait_queue rx_wait;
	task*rx_worker;
	uint32_t rx_pending[ROCKER_DMA_RING_PORT_SIZE];
	bool rx_pending_valid[ROCKER_DMA_RING_PORT_SIZE];
	unsigned rx_pending_head;
	unsigned rx_pending_tail;
	unsigned rx_pending_count;
	bool rx_worker_stopping;
	bool rx_worker_active;
	bool tx_irq_registered;
	bool rx_irq_registered;
	bool running;
	bool ofdpa_ready;
	uint16_t internal_vlan;
};

struct rocker{
	pci_dev*pdev;
	device*dma_dev;
	void*mmio;
	unsigned port_count;
	unsigned vector_count;
	unsigned*irqs;
	rocker_ring cmd_ring;
	rocker_ring event_ring;
	rocker_port**ports;
	mutex command_lock;
	spinlock test_lock;
	wait_queue test_wait;
	wait_queue event_wait;
	task*event_worker;
	rocker_pending_event event_pending[ROCKER_DMA_RING_EVENT_SIZE];
	unsigned event_pending_head;
	unsigned event_pending_tail;
	unsigned event_pending_count;
	bool event_worker_stopping;
	bool test_done;
	bool test_irq_registered;
	bool command_irq_registered;
	bool event_irq_registered;
};

typedef struct rocker_tlv_cursor{
	uint8_t*data;
	size_t length;
	size_t capacity;
}rocker_tlv_cursor;

extern int rocker_tlv_put(
	rocker_tlv_cursor*cursor,uint32_t type,const void*data,size_t length
);
extern size_t rocker_tlv_nest_start(rocker_tlv_cursor*cursor,uint32_t type);
extern int rocker_tlv_nest_end(rocker_tlv_cursor*cursor,size_t offset);
extern const rocker_tlv*rocker_tlv_find(
	const void*data,size_t length,uint32_t type
);
extern const rocker_tlv*rocker_tlv_find_nested(
	const rocker_tlv*parent,uint32_t type
);
extern size_t rocker_tlv_payload_length(const rocker_tlv*tlv);
extern const void*rocker_tlv_payload(const rocker_tlv*tlv);
extern uint8_t rocker_tlv_get_u8(const rocker_tlv*tlv);
extern uint16_t rocker_tlv_get_u16(const rocker_tlv*tlv);
extern uint32_t rocker_tlv_get_u32(const rocker_tlv*tlv);
extern uint64_t rocker_tlv_get_u64(const rocker_tlv*tlv);

extern int rocker_ring_create(
	rocker*owner,rocker_ring*ring,uint32_t type,uint32_t size,
	size_t data_size,size_t packet_size,bool consumer,bool waits
);
extern void rocker_ring_destroy(rocker_ring*ring);
extern void rocker_ring_prepare(rocker_ring*ring,uint32_t index);
extern int rocker_ring_submit(rocker_ring*ring,uint32_t index);
extern int rocker_ring_recycle(rocker_ring*ring,uint32_t index);
extern rocker_desc*rocker_ring_complete(rocker_ring*ring,uint32_t*index);
extern void rocker_ring_credit(rocker_ring*ring,uint32_t credits);
extern int rocker_command(
	rocker_port*port,int(*prepare)(rocker_port*port,rocker_tlv_cursor*cursor,void*arg),
	int(*process)(rocker_port*port,const uint8_t*data,size_t length,void*arg),
	void*arg,uint64_t timeout_ms
);
extern bool rocker_command_irq(unsigned irq,void*arg);
extern bool rocker_event_irq(unsigned irq,void*arg);
extern int rocker_event_worker(void*arg);
extern bool rocker_port_tx_irq(unsigned irq,void*arg);
extern bool rocker_port_rx_irq(unsigned irq,void*arg);
extern int rocker_port_rx_worker(void*arg);

extern int rocker_ofdpa_port_init(rocker_port*port);
extern void rocker_ofdpa_port_fini(rocker_port*port);

extern int rocker_prepare_rx_desc(rocker_port*port,uint32_t index);
extern bool rocker_ring_full(const rocker_ring*ring);

#endif
