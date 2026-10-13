/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_NET_ETHERNET_REALTEK_RTL8139_H
#define _KERNEL_DRIVERS_NET_ETHERNET_REALTEK_RTL8139_H

#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/soc/dma.h>
#include<kernel/mm/mmio.h>
#include<kernel/net/netdevice.h>
#include<kernel/pci/pci.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>

#define RTL8139_VENDOR_REALTEK 0x10ec
#define RTL8139_RX_RING_SIZE   (32U*1024U)
#define RTL8139_RX_PAD         16U
#define RTL8139_RX_WRAP_PAD    2048U
#define RTL8139_RX_ALLOC_SIZE  (RTL8139_RX_RING_SIZE+RTL8139_RX_PAD+RTL8139_RX_WRAP_PAD)
#define RTL8139_TX_SLOTS       4U
#define RTL8139_TX_BUFFER_SIZE 1792U
#define RTL8139_TX_ALLOC_SIZE  (RTL8139_TX_SLOTS*RTL8139_TX_BUFFER_SIZE)
#define RTL8139_RX_BUDGET      64U
#define RTL8139_ETH_HLEN       14U
#define RTL8139_MIN_MTU        68U
#define RTL8139_MAX_MTU        1500U
#define RTL8139_MMIO_MIN       0x80U

enum rtl8139_register{
	RTL8139_MAC0=0x00,
	RTL8139_MAR0=0x08,
	RTL8139_TX_STATUS0=0x10,
	RTL8139_TX_ADDR0=0x20,
	RTL8139_RX_BUF=0x30,
	RTL8139_CHIP_CMD=0x37,
	RTL8139_RX_BUF_PTR=0x38,
	RTL8139_INTR_MASK=0x3c,
	RTL8139_INTR_STATUS=0x3e,
	RTL8139_TX_CONFIG=0x40,
	RTL8139_RX_CONFIG=0x44,
	RTL8139_RX_MISSED=0x4c,
	RTL8139_CFG9346=0x50,
	RTL8139_CONFIG1=0x52,
	RTL8139_HLT_CLK=0x5b,
	RTL8139_MULTI_INTR=0x5c,
	RTL8139_BM_STATUS=0x64,
};

#define RTL8139_CMD_RESET       0x10U
#define RTL8139_CMD_RX_ENABLE   0x08U
#define RTL8139_CMD_TX_ENABLE   0x04U
#define RTL8139_CMD_RX_EMPTY    0x01U

#define RTL8139_INT_PCI_ERROR   0x8000U
#define RTL8139_INT_PCS_TIMEOUT 0x4000U
#define RTL8139_INT_RX_FIFO     0x0040U
#define RTL8139_INT_LINK        0x0020U
#define RTL8139_INT_RX_OVERFLOW 0x0010U
#define RTL8139_INT_TX_ERROR    0x0008U
#define RTL8139_INT_TX_OK       0x0004U
#define RTL8139_INT_RX_ERROR    0x0002U
#define RTL8139_INT_RX_OK       0x0001U
#define RTL8139_INT_RX (RTL8139_INT_RX_FIFO|RTL8139_INT_RX_OVERFLOW|RTL8139_INT_RX_OK)
#define RTL8139_INT_TX (RTL8139_INT_TX_ERROR|RTL8139_INT_TX_OK)
#define RTL8139_INT_ERROR (RTL8139_INT_PCI_ERROR|RTL8139_INT_PCS_TIMEOUT|RTL8139_INT_RX_ERROR)
#define RTL8139_INT_MASK (RTL8139_INT_PCI_ERROR|RTL8139_INT_PCS_TIMEOUT|\
	RTL8139_INT_RX_FIFO|RTL8139_INT_LINK|RTL8139_INT_RX_OVERFLOW|\
	RTL8139_INT_TX_ERROR|RTL8139_INT_TX_OK|RTL8139_INT_RX_ERROR|\
	RTL8139_INT_RX_OK)

#define RTL8139_TX_HOST_OWNS  0x00002000U
#define RTL8139_TX_UNDERRUN   0x00004000U
#define RTL8139_TX_OK         0x00008000U
#define RTL8139_TX_WINDOW     0x20000000U
#define RTL8139_TX_ABORTED    0x40000000U
#define RTL8139_TX_COMPLETE (RTL8139_TX_OK|RTL8139_TX_UNDERRUN|RTL8139_TX_ABORTED)

#define RTL8139_RX_OK           0x0001U
#define RTL8139_RX_ERROR_BITS   0x003eU
#define RTL8139_RX_ACCEPT_ALL   0x01U
#define RTL8139_RX_ACCEPT_PHYS  0x02U
#define RTL8139_RX_ACCEPT_MCAST 0x04U
#define RTL8139_RX_ACCEPT_BCAST 0x08U
#define RTL8139_RX_NO_WRAP      0x0080U
#define RTL8139_RX_32K          0x1000U
#define RTL8139_RX_FIFO_NONE    (7U<<13)
#define RTL8139_RX_DMA_BURST    (7U<<8)
#define RTL8139_TX_DMA_BURST    (6U<<8)
#define RTL8139_TX_RETRY        (8U<<4)
#define RTL8139_TX_IFG96        (3U<<24)
#define RTL8139_TX_FIFO         (256U<<11)
#define RTL8139_CFG_UNLOCK      0xc0U
#define RTL8139_LINK_STATUS     0x0004U

typedef struct rtl8139_private{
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
	uint8_t*rx_ring;
	dma_addr_t rx_dma;
	uint8_t*tx_buffers;
	dma_addr_t tx_dma;
	uint32_t cur_rx;
	uint32_t tx_next;
	uint32_t tx_clean;
	uint32_t tx_used;
	uint32_t tx_threshold;
	uint16_t pending;
	unsigned irq_active;
	volatile unsigned pending_rx_errors;
	volatile unsigned pending_tx_errors;
	bool running;
	bool removing;
	bool worker_stopping;
	bool recovering;
	bool irq_registered;
	bool vectors_allocated;
	bool link_up;
}rtl8139_private;

static inline uint8_t rtl8139_read8(rtl8139_private*p,unsigned reg){
	return mmio_read8(p->mmio+reg);
}

static inline uint16_t rtl8139_read16(rtl8139_private*p,unsigned reg){
	return mmio_read16(p->mmio+reg);
}

static inline uint32_t rtl8139_read32(rtl8139_private*p,unsigned reg){
	return mmio_read32(p->mmio+reg);
}

static inline void rtl8139_write8(rtl8139_private*p,unsigned reg,uint8_t value){
	mmio_write8(p->mmio+reg,value);
}

static inline void rtl8139_write16(rtl8139_private*p,unsigned reg,uint16_t value){
	mmio_write16(p->mmio+reg,value);
}

static inline void rtl8139_write32(rtl8139_private*p,unsigned reg,uint32_t value){
	mmio_write32(p->mmio+reg,value);
}

static inline void rtl8139_flush(rtl8139_private*p){
	(void)rtl8139_read8(p,RTL8139_CHIP_CMD);
}

extern int rtl8139_quiesce_dma(rtl8139_private*p);
extern void rtl8139_program_mac(rtl8139_private*p,const uint8_t*mac);
extern void rtl8139_free_buffers(rtl8139_private*p);
extern int rtl8139_alloc_buffers(rtl8139_private*p);
extern uint32_t rtl8139_rx_mode(rtl8139_private*p,uint32_t flags);
extern int rtl8139_hw_start(rtl8139_private*p);
extern void rtl8139_tx_reclaim_locked(rtl8139_private*p);
extern void rtl8139_update_link(rtl8139_private*p);
extern int rtl8139_worker(void*arg);
extern bool rtl8139_interrupt(unsigned irq,void*arg);

#endif
