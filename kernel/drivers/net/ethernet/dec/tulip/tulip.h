/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef _KERNEL_DRIVERS_NET_ETHERNET_DEC_TULIP_H
#define _KERNEL_DRIVERS_NET_ETHERNET_DEC_TULIP_H

#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/driver.h>
#include<kernel/mm/mmio.h>
#include<kernel/net/netdevice.h>
#include<kernel/pci/pci.h>
#include<kernel/soc/dma.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>

#define TULIP_IO_SIZE             0x80U
#define TULIP_RX_RING_SIZE        128U
#define TULIP_TX_RING_SIZE        32U
#define TULIP_BUFFER_SIZE         1536U
#define TULIP_SETUP_FRAME_SIZE    192U
#define TULIP_RX_BUDGET           32U
#define TULIP_WAIT_TX_LOOPS       5000U
#define TULIP_ETH_HLEN            14U
#define TULIP_MIN_MTU             68U
#define TULIP_MAX_MTU             1500U

#define TULIP_CSR0                0x00U
#define TULIP_CSR1                0x08U
#define TULIP_CSR2                0x10U
#define TULIP_CSR3                0x18U
#define TULIP_CSR4                0x20U
#define TULIP_CSR5                0x28U
#define TULIP_CSR6                0x30U
#define TULIP_CSR7                0x38U
#define TULIP_CSR8                0x40U
#define TULIP_CSR9                0x48U
#define TULIP_CSR12               0x60U
#define TULIP_CSR13               0x68U
#define TULIP_CSR14               0x70U
#define TULIP_CSR15               0x78U

#define TULIP_STATUS_TX           0x00000001U
#define TULIP_STATUS_TX_STOP      0x00000002U
#define TULIP_STATUS_TX_NOBUF     0x00000004U
#define TULIP_STATUS_TX_JABBER    0x00000008U
#define TULIP_STATUS_RX_ERROR     0x00000010U
#define TULIP_STATUS_LINK_PASS    0x00000010U
#define TULIP_STATUS_TX_UNDERFLOW 0x00000020U
#define TULIP_STATUS_RX           0x00000040U
#define TULIP_STATUS_RX_NOBUF     0x00000080U
#define TULIP_STATUS_RX_STOP      0x00000100U
#define TULIP_STATUS_LINK_FAIL    0x00001000U
#define TULIP_STATUS_ABNORMAL     0x00008000U
#define TULIP_STATUS_NORMAL       0x00010000U
#define TULIP_STATUS_LINK_CHANGED 0x08000000U
#define TULIP_STATUS_IRQ_MASK     (TULIP_STATUS_TX|TULIP_STATUS_TX_STOP|\
	TULIP_STATUS_TX_NOBUF|TULIP_STATUS_TX_JABBER|TULIP_STATUS_TX_UNDERFLOW|TULIP_STATUS_RX_ERROR|\
	TULIP_STATUS_RX|TULIP_STATUS_RX_NOBUF|TULIP_STATUS_RX_STOP|\
	TULIP_STATUS_LINK_FAIL|TULIP_STATUS_ABNORMAL|TULIP_STATUS_NORMAL|\
	TULIP_STATUS_LINK_CHANGED)

#define TULIP_STATUS_TX_STATE_MASK 0x00700000U
#define TULIP_STATUS_RX_STATE_MASK 0x000E0000U

#define TULIP_STATUS_LINK_MASK (TULIP_STATUS_LINK_PASS|TULIP_STATUS_LINK_FAIL|TULIP_STATUS_LINK_CHANGED)

#define TULIP_MODE_RX_ON          0x00000002U
#define TULIP_MODE_TX_ON          0x00002000U
#define TULIP_MODE_ACCEPT_BCAST   0x00000100U
#define TULIP_MODE_ACCEPT_MCAST   0x00000080U
#define TULIP_MODE_PROMISC        0x00000040U
#define TULIP_MODE_FULL_DUPLEX    0x00000200U
#define TULIP_MODE_TX_FIFO_MASK   0x0000C000U
#define TULIP_MODE_TX_STORE       0x00200000U
#define TULIP_MODE_TX_THRESHOLD   0x00400000U
#define TULIP_MODE_MII            0x820E0000U
#define TULIP_MODE_SIA_10         0x82420000U
#define TULIP_MODE_SIA_100        0x838E0000U
#define TULIP_MODE_MEDIA_MASK     (TULIP_MODE_MII|TULIP_MODE_SIA_10|TULIP_MODE_SIA_100|\
	TULIP_MODE_FULL_DUPLEX|TULIP_MODE_TX_THRESHOLD)

#define TULIP_DESC_OWN            0x80000000U
#define TULIP_DESC_FIRST          0x20000000U
#define TULIP_DESC_LAST           0x40000000U
#define TULIP_DESC_INTERRUPT      0xE0000000U
#define TULIP_DESC_IC             0x80000000U
#define TULIP_DESC_SETUP          0x08000000U
#define TULIP_DESC_RING_END       0x02000000U
#define TULIP_DESC_TX_ERROR       0x00008000U
#define TULIP_DESC_RX_ERROR       0x00008000U
#define TULIP_DESC_RX_LENGTH_MASK 0x3FFF0000U

#define TULIP_EE_SHIFT_CLK        0x02U
#define TULIP_EE_CS               0x01U
#define TULIP_EE_DATA_WRITE      0x04U
#define TULIP_EE_DATA_READ       0x08U
#define TULIP_EE_ENABLE          (0x4800U|TULIP_EE_CS)
#define TULIP_EE_READ_CMD        6U

#define TULIP_LINK_POLL_MS        1000U

typedef enum tulip_chip{
	TULIP_CHIP_DC21140=1,
	TULIP_CHIP_DC21143,
}tulip_chip;

typedef struct tulip_desc tulip_desc;
typedef struct tulip_private tulip_private;

struct tulip_desc{
	uint32_t status;
	uint32_t length;
	uint32_t buffer1;
	uint32_t buffer2;
};

static_assert(sizeof(tulip_desc)==16,"Tulip descriptor ABI mismatch");

static inline uint32_t tulip_cpu_to_le32(uint32_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap32(value);
#else
	return value;
#endif
}

static inline uint32_t tulip_le32_to_cpu(uint32_t value){
	return tulip_cpu_to_le32(value);
}

struct tulip_private{
	pci_dev*pdev;
	device*dma_dev;
	net_device*netdev;
	void*io;
	unsigned bar;
	spinlock lock;
	wait_queue worker_wait;
	task*worker;
	tulip_desc*rx_ring;
	tulip_desc*tx_ring;
	uint8_t*rx_buffers;
	uint8_t*tx_buffers;
	dma_addr_t rx_ring_dma;
	dma_addr_t tx_ring_dma;
	dma_addr_t rx_buffers_dma;
	dma_addr_t tx_buffers_dma;
	unsigned rx_next;
	unsigned tx_next;
	unsigned tx_clean;
	unsigned tx_used;
	uint32_t pending;
	uint32_t media_mode;
	unsigned irq;
	unsigned irq_active;
	tulip_chip chip;
	uint8_t phy_address;
	uint32_t link_speed;
	uint8_t link_duplex;
	bool has_mii;
	bool link_up;
	bool link_known;
	bool running;
	bool stopping;
	bool removing;
	bool device_lost;
	bool irq_registered;
	bool vectors_allocated;
};

static inline uint32_t tulip_read32(tulip_private*p,unsigned offset){
	return mmio_read32(p->io+offset);
}

static inline void tulip_write32(tulip_private*p,unsigned offset,uint32_t value){
	mmio_write32(p->io+offset,value);
}

extern int tulip_read_mac(tulip_private*p,uint8_t*address);
extern int tulip_alloc_rings(tulip_private*p);
extern void tulip_free_rings(tulip_private*p);
extern int tulip_hw_start(tulip_private*p);
extern int tulip_program_mac(tulip_private*p,const uint8_t address[6]);
extern int tulip_media_init(tulip_private*p);
extern void tulip_media_update(tulip_private*p);
extern void tulip_hw_stop(tulip_private*p);
extern void tulip_restart_rxtx_locked(tulip_private*p,bool underflow);
extern int tulip_quiesce_dma(tulip_private*p);
extern void tulip_tx_reclaim_locked(tulip_private*p);
extern bool tulip_rx_process(tulip_private*p);
extern int tulip_tx_start_locked(tulip_private*p,const void*packet,size_t length);
extern int tulip_worker(void*arg);
extern bool tulip_interrupt(unsigned irq,void*arg);

#endif
