/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * HFI shared-memory queues: one table header, then a header per queue
 * (command, message, debug), then the rings. Indices count dwords; the first
 * dword of every packet is its size in bytes. Gen1 and gen2 differ only in
 * the table header size, the ring size and when the doorbell is due.
 */
#ifndef QCOM_VCODEC_HFI_QUEUE_H
#define QCOM_VCODEC_HFI_QUEUE_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define VCODEC_QUEUE_CMD 0U
#define VCODEC_QUEUE_MSG 1U
#define VCODEC_QUEUE_DBG 2U
#define VCODEC_QUEUES 3U
/* Firmware never sends or takes a packet larger than this. */
#define VCODEC_PKT_MAX 4096U
#define VCODEC_QHDR_TYPE_V1 0x0101U

typedef struct vcodec_qhdr{
	uint32_t status;
	uint32_t start_addr;
	uint32_t type;		/* gen2: queue type | header type << 16 */
	uint32_t q_size;	/* dwords */
	uint32_t pkt_size;	/* 0: variable */
	uint32_t pkt_drop_cnt;
	uint32_t rx_wm,tx_wm;
	uint32_t rx_req,tx_req;
	uint32_t rx_irq_status,tx_irq_status;
	uint32_t read_idx,write_idx;
}vcodec_qhdr;
_Static_assert(sizeof(vcodec_qhdr)==56,"queue header");

typedef struct vcodec_queue_layout{
	size_t table_header;	/* bytes before the first queue header */
	uint32_t queue_bytes;	/* ring size of each queue */
	bool doorbell_on_rx_req;/* gen1: ring only when the reader asked for it */
}vcodec_queue_layout;

extern const vcodec_queue_layout vcodec_queue_layout_gen1;
extern const vcodec_queue_layout vcodec_queue_layout_gen2;

typedef struct vcodec_queue{
	vcodec_qhdr*hdr;
	uint32_t*ring;
	uint32_t dwords;
	bool rx_want;		/* its reader wants an interrupt per packet: not the debug queue */
	bool flow;		/* gen1 flow control: rx_req and tx_req as Venus keeps them */
}vcodec_queue;

/* Bytes of shared memory a layout needs (table, three headers, three rings), page aligned. */
extern size_t vcodec_queue_mem_size(const vcodec_queue_layout*layout);
/*
 * Lay out the table and queue headers in mem (as seen by the CPU) for a
 * device address iova, and fill q[VCODEC_QUEUES]. mem must be mem_size bytes.
 */
extern int vcodec_queue_init(const vcodec_queue_layout*layout,void*mem,size_t mem_size,
	uint64_t iova,vcodec_queue q[VCODEC_QUEUES]);
/*
 * Append one packet (its first dword is its byte size). Returns ENOSPC when
 * it does not fit now (gen1 then sets tx_req, for an interrupt once there
 * is room), EINVAL when it is malformed. *doorbell tells whether
 * the reader must be interrupted; the new index is visible to the device
 * before this returns, so the doorbell may be rung right after.
 */
extern int vcodec_queue_write(vcodec_queue*q,const vcodec_queue_layout*layout,
	const void*pkt,size_t bytes,bool*doorbell);
/*
 * Take one packet into buf (cap bytes), keeping the reader's interrupt
 * request (rx_req) up to date. ENOENT when empty; EPROTO when the
 * indices or the size word are corrupt (nothing consumed); EMSGSIZE when it
 * is larger than cap (nothing consumed). A size that is not a multiple of 4
 * is copied as is and takes up whole dwords of the ring.
 */
extern int vcodec_queue_read(vcodec_queue*q,void*buf,size_t cap,size_t*bytes);
/*
 * Selftests: every queue barrier and shared access reports to the hook, in
 * order: r rmb, w wmb, m mb, p payload written, i write index stored,
 * c payload copied, x read index stored, d the doorbell rung (hfi.c).
 */
#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
extern void(*vcodec_queue_trace_hook)(char step);
extern void vcodec_queue_trace(char step);
#else
static inline void vcodec_queue_trace(char step){(void)step;}
#endif
/* Whether the writer asked to be interrupted once the reader has made room (gen1). */
extern bool vcodec_queue_tx_req(vcodec_queue*q);

#endif
