/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_NET_ETHERNET_REALTEK_R8169_H
#define _KERNEL_DRIVERS_NET_ETHERNET_REALTEK_R8169_H

#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/soc/dma.h>
#include<kernel/mm/mmio.h>
#include<kernel/net/netdevice.h>
#include<kernel/pci/pci.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>

#define R8169_VENDOR_REALTEK 0x10ec
#define R8169_TX_RING_SIZE   64U
#define R8169_RX_RING_SIZE   64U
#define R8169_BUFFER_SIZE    2048U
#define R8169_ETH_HLEN       14U
#define R8169_MIN_MTU        68U
#define R8169_MAX_MTU        1500U
#define R8169_RX_BUDGET      64U
#define R8169_MMIO_MIN       0x100U

enum r8169_register{
	R8169_MAC0=0x00,
	R8169_MAC4=0x04,
	R8169_MAR0=0x08,
	R8169_TX_DESC_LOW=0x20,
	R8169_TX_DESC_HIGH=0x24,
	R8169_CHIP_CMD=0x37,
	R8169_TX_POLL=0x38,
	R8169_INTR_MASK=0x3c,
	R8169_INTR_STATUS=0x3e,
	R8169_TX_CONFIG=0x40,
	R8169_RX_CONFIG=0x44,
	R8169_CFG9346=0x50,
	R8169_PHY_STATUS=0x6c,
	R8169_RX_MAX_SIZE=0xda,
	R8169_CPLUS_CMD=0xe0,
	R8169_INTR_MITIGATE=0xe2,
	R8169_RX_DESC_LOW=0xe4,
	R8169_RX_DESC_HIGH=0xe8,
	R8169_TX_THRESHOLD=0xec,
};

#define R8169_CMD_STOP_REQ    0x80U
#define R8169_CMD_RESET       0x10U
#define R8169_CMD_RX_ENABLE   0x08U
#define R8169_CMD_TX_ENABLE   0x04U
#define R8169_TX_POLL_NPQ     0x40U
#define R8169_INT_SYS_ERROR   0x8000U
#define R8169_INT_PCS_TIMEOUT 0x4000U
#define R8169_INT_TX_DESC     0x0080U
#define R8169_INT_RX_FIFO     0x0040U
#define R8169_INT_LINK        0x0020U
#define R8169_INT_RX_OVERFLOW 0x0010U
#define R8169_INT_TX_ERROR    0x0008U
#define R8169_INT_TX_OK       0x0004U
#define R8169_INT_RX_ERROR    0x0002U
#define R8169_INT_RX_OK       0x0001U
#define R8169_INT_RX (R8169_INT_RX_FIFO|R8169_INT_RX_OVERFLOW|R8169_INT_RX_ERROR|R8169_INT_RX_OK)
#define R8169_INT_TX (R8169_INT_TX_DESC|R8169_INT_TX_ERROR|R8169_INT_TX_OK)
#define R8169_INT_ERROR (R8169_INT_SYS_ERROR|R8169_INT_PCS_TIMEOUT)
#define R8169_INT_MASK (R8169_INT_SYS_ERROR|R8169_INT_PCS_TIMEOUT|\
	R8169_INT_TX_DESC|R8169_INT_RX_FIFO|R8169_INT_LINK|R8169_INT_RX_OVERFLOW|\
	R8169_INT_TX_ERROR|R8169_INT_TX_OK|R8169_INT_RX_ERROR|R8169_INT_RX_OK)

#define R8169_DESC_OWN        0x80000000U
#define R8169_DESC_RING_END   0x40000000U
#define R8169_DESC_FIRST      0x20000000U
#define R8169_DESC_LAST       0x10000000U
#define R8169_DESC_RX_ERROR   0x00200000U
#define R8169_DESC_RX_RUNT    0x00100000U
#define R8169_DESC_RX_CRC     0x00080000U
#define R8169_DESC_LENGTH     0x00003fffU
#define R8169_RX_ACCEPT_ALL   0x01U
#define R8169_RX_ACCEPT_PHYS  0x02U
#define R8169_RX_ACCEPT_MCAST 0x04U
#define R8169_RX_ACCEPT_BCAST 0x08U
#define R8169_RX_FIFO_NONE    (7U<<13)
#define R8169_RX_DMA_BURST    (7U<<8)
#define R8169_TX_DMA_BURST    (7U<<8)
#define R8169_TX_IFG96        (3U<<24)
#define R8169_CPLUS_MULTI_RW  0x0008U
#define R8169_CPLUS_DAC       0x0010U
#define R8169_CFG_UNLOCK      0xc0U
#define R8169_PHY_LINK        0x02U
#define R8169_PHY_10          0x04U
#define R8169_PHY_100         0x08U
#define R8169_PHY_1000        0x10U
#define R8169_PHY_FULL        0x01U

typedef struct r8169_desc{
	uint32_t opts1;
	uint32_t opts2;
	uint64_t address;
}r8169_desc;

typedef struct r8169_private{
	pci_dev*pdev;
	device*dma_dev;
	net_device*netdev;
	void*mmio;
	uint64_t mmio_size;
	unsigned bar;
	int irq;
	spinlock lock;
	wait_queue worker_wait;
	task*worker;
	r8169_desc*rx_desc;
	dma_addr_t rx_desc_dma;
	r8169_desc*tx_desc;
	dma_addr_t tx_desc_dma;
	uint8_t*rx_buffers;
	dma_addr_t rx_buffers_dma;
	uint8_t*tx_buffers;
	dma_addr_t tx_buffers_dma;
	uint32_t rx_next;
	uint32_t tx_next;
	uint32_t tx_clean;
	uint32_t tx_used;
	uint16_t pending;
	unsigned irq_active;
	volatile unsigned pending_rx_errors;
	volatile unsigned pending_tx_errors;
	bool running;
	bool removing;
	bool worker_stopping;
	bool irq_registered;
	bool vectors_allocated;
	bool link_up;
}r8169_private;

static inline uint8_t r8169_read8(r8169_private*p,unsigned reg){
	return mmio_read8(p->mmio+reg);
}

static inline uint16_t r8169_read16(r8169_private*p,unsigned reg){
	return mmio_read16(p->mmio+reg);
}

static inline uint32_t r8169_read32(r8169_private*p,unsigned reg){
	return mmio_read32(p->mmio+reg);
}

static inline void r8169_write8(r8169_private*p,unsigned reg,uint8_t value){
	mmio_write8(p->mmio+reg,value);
}

static inline void r8169_write16(r8169_private*p,unsigned reg,uint16_t value){
	mmio_write16(p->mmio+reg,value);
}

static inline void r8169_write32(r8169_private*p,unsigned reg,uint32_t value){
	mmio_write32(p->mmio+reg,value);
}

static inline void r8169_flush(r8169_private*p){
	(void)r8169_read8(p,R8169_CHIP_CMD);
}

extern int r8169_quiesce_dma(r8169_private*p,bool*safe);
extern void r8169_program_mac(r8169_private*p,const uint8_t*mac);
extern void r8169_free_rings(r8169_private*p);
extern int r8169_alloc_rings(r8169_private*p);
extern void r8169_init_rings(r8169_private*p);
extern uint32_t r8169_rx_mode(uint32_t flags);
extern int r8169_hw_start(r8169_private*p);
extern void r8169_tx_reclaim_locked(r8169_private*p);
extern void r8169_update_link(r8169_private*p);
extern int r8169_worker(void*arg);

#endif
