/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_DRIVERS_NET_ETHERNET_AMD_PCNET_H
#define _KERNEL_DRIVERS_NET_ETHERNET_AMD_PCNET_H

#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/soc/dma.h>
#include<kernel/mm/mmio.h>
#include<kernel/net/netdevice.h>
#include<kernel/pci/pci.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>

#define PCNET_VENDOR_AMD       0x1022U
#define PCNET_DEVICE_LANCE     0x2000U
#define PCNET_DEVICE_HOME      0x2001U
#define PCNET_VENDOR_TRIDENT   0x1023U

#define PCNET_IO_SIZE          0x20U
#define PCNET_RX_RING_ORDER    5U
#define PCNET_TX_RING_ORDER    4U
#define PCNET_RX_RING_SIZE     (1U<<PCNET_RX_RING_ORDER)
#define PCNET_TX_RING_SIZE     (1U<<PCNET_TX_RING_ORDER)
#define PCNET_BUFFER_SIZE      1536U
#define PCNET_MAX_MTU          1500U
#define PCNET_MIN_MTU          68U
#define PCNET_RX_BUDGET        64U
#define PCNET_LINK_POLL_MS     UINT64_C(2000)

#define PCNET_RDP              0x10U
#define PCNET_RAP              0x12U
#define PCNET_RESET            0x14U
#define PCNET_BDP              0x16U

#define PCNET_CSR0             0U
#define PCNET_CSR1             1U
#define PCNET_CSR2             2U
#define PCNET_CSR3             3U
#define PCNET_CSR4             4U
#define PCNET_CSR5             5U
#define PCNET_CSR_MC_FILTER    8U
#define PCNET_CSR15            15U

#define PCNET_CSR0_INIT        0x0001U
#define PCNET_CSR0_START       0x0002U
#define PCNET_CSR0_STOP        0x0004U
#define PCNET_CSR0_TXPOLL      0x0008U
#define PCNET_CSR0_INTEN       0x0040U
#define PCNET_CSR0_IDON        0x0100U
#define PCNET_CSR0_TINT        0x0200U
#define PCNET_CSR0_RINT        0x0400U
#define PCNET_CSR0_MERR        0x0800U
#define PCNET_CSR0_MISS        0x1000U
#define PCNET_CSR0_CERR        0x2000U
#define PCNET_CSR0_BABL        0x4000U
#define PCNET_CSR0_ERR         0x8000U
#define PCNET_CSR0_IRQ_MASK    0x8f00U
#define PCNET_CSR0_NORMAL      (PCNET_CSR0_START|PCNET_CSR0_INTEN)

#define PCNET_CSR5_SUSPEND     0x0001U

#define PCNET_CSR15_PROMISC    0x8000U

#define PCNET_BCR4             4U
#define PCNET_BCR4_LINK_DOWN   0x00c0U
#define PCNET_BCR20            20U
#define PCNET_BCR20_32BIT      0x0002U

#define PCNET_DESC_OWN         0x8000U
#define PCNET_DESC_ERR         0x4000U
#define PCNET_DESC_STP         0x0200U
#define PCNET_DESC_ENP         0x0100U
#define PCNET_DESC_TX_DEFAULT  0x8300U
#define PCNET_DESC_TX_UFLO     0x40000000U

typedef struct pcnet_rx_desc pcnet_rx_desc;
typedef struct pcnet_tx_desc pcnet_tx_desc;
typedef struct pcnet_init_block pcnet_init_block;
typedef struct pcnet_private pcnet_private;

struct pcnet_rx_desc{
	uint32_t base;
	uint16_t buf_length;
	uint16_t status;
	uint32_t msg_length;
	uint32_t reserved;
};

struct pcnet_tx_desc{
	uint32_t base;
	uint16_t length;
	uint16_t status;
	uint32_t misc;
	uint32_t reserved;
};

struct pcnet_init_block{
	uint16_t mode;
	uint16_t tlen_rlen;
	uint8_t phys_addr[6];
	uint16_t reserved;
	uint32_t filter[2];
	uint32_t rx_ring;
	uint32_t tx_ring;
};

static_assert(sizeof(pcnet_rx_desc)==16,"PCnet RX descriptor ABI mismatch");
static_assert(sizeof(pcnet_tx_desc)==16,"PCnet TX descriptor ABI mismatch");
static_assert(sizeof(pcnet_init_block)==28,"PCnet init block ABI mismatch");

struct pcnet_private{
	pci_dev*pdev;
	device*dma_dev;
	net_device*netdev;
	void*io;
	spinlock lock;
	wait_queue worker_wait;
	task*worker;
	pcnet_init_block*init;
	pcnet_rx_desc*rx_ring;
	pcnet_tx_desc*tx_ring;
	uint8_t*rx_buffers;
	uint8_t*tx_buffers;
	dma_addr_t init_dma;
	dma_addr_t rx_ring_dma;
	dma_addr_t tx_ring_dma;
	dma_addr_t rx_buffers_dma;
	dma_addr_t tx_buffers_dma;
	unsigned rx_index;
	unsigned tx_next;
	unsigned tx_clean;
	unsigned tx_used;
	uint16_t pending;
	unsigned irq;
	unsigned irq_active;
	bool running;
	bool stopping;
	bool removing;
	bool worker_active;
	bool link_up;
	bool link_known;
	bool irq_registered;
	bool vectors_allocated;
};

static inline uint16_t pcnet_cpu_to_le16(uint16_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap16(value);
#else
	return value;
#endif
}

static inline uint32_t pcnet_cpu_to_le32(uint32_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap32(value);
#else
	return value;
#endif
}

static inline uint16_t pcnet_le16_to_cpu(uint16_t value){
	return pcnet_cpu_to_le16(value);
}

static inline uint32_t pcnet_le32_to_cpu(uint32_t value){
	return pcnet_cpu_to_le32(value);
}

static inline uint16_t pcnet_io_read16(pcnet_private*p,unsigned offset){
	uint16_t value=mmio_read16(p->io+offset);
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap16(value);
#else
	return value;
#endif
}

static inline void pcnet_io_write16(pcnet_private*p,unsigned offset,uint16_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	value=__builtin_bswap16(value);
#endif
	mmio_write16(p->io+offset,value);
}

static inline uint8_t pcnet_io_read8(pcnet_private*p,unsigned offset){
	return mmio_read8(p->io+offset);
}

static inline void pcnet_select_csr(pcnet_private*p,unsigned csr){
	pcnet_io_write16(p,PCNET_RAP,csr);
}

static inline uint16_t pcnet_read_csr(pcnet_private*p,unsigned csr){
	pcnet_select_csr(p,csr);
	return pcnet_io_read16(p,PCNET_RDP);
}

static inline void pcnet_write_csr(pcnet_private*p,unsigned csr,uint16_t value){
	pcnet_select_csr(p,csr);
	pcnet_io_write16(p,PCNET_RDP,value);
}

static inline void pcnet_write_bcr(pcnet_private*p,unsigned bcr,uint16_t value){
	pcnet_select_csr(p,bcr);
	pcnet_io_write16(p,PCNET_BDP,value);
}

static inline uint16_t pcnet_read_bcr(pcnet_private*p,unsigned bcr){
	pcnet_select_csr(p,bcr);
	return pcnet_io_read16(p,PCNET_BDP);
}

extern int pcnet_alloc_buffers(pcnet_private*p);
extern void pcnet_free_buffers(pcnet_private*p);
extern int pcnet_hw_start(pcnet_private*p);
extern int pcnet_hw_start_address(pcnet_private*p,const uint8_t address[6]);
extern int pcnet_quiesce_dma(pcnet_private*p);
extern int pcnet_program_rx_mode_locked(pcnet_private*p,uint32_t flags);
extern bool pcnet_link_up_locked(pcnet_private*p);
extern bool pcnet_tx_reclaim_locked(pcnet_private*p);
extern bool pcnet_rx_process(pcnet_private*p);
extern int pcnet_worker(void*arg);
extern bool pcnet_interrupt(unsigned irq,void*arg);

#endif
