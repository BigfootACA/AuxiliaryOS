/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Intel PRO/100 8255x Ethernet controller definitions. */

#ifndef _KERNEL_DRIVERS_NET_ETHERNET_INTEL_E100_H
#define _KERNEL_DRIVERS_NET_ETHERNET_INTEL_E100_H

#include<defines.h>
#include<assert.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/mmio.h>
#include<kernel/net/netdevice.h>
#include<kernel/pci/pci.h>
#include<kernel/soc/dma.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>

#define E100_VENDOR_INTEL       0x8086U
#define E100_BAR                 0U
#define E100_CSR_MIN             0x20U
#define E100_RX_RING_SIZE        32U
#define E100_TX_RING_SIZE        32U
#define E100_BUFFER_SIZE         2048U
#define E100_RX_BUDGET           64U
#define E100_MIN_MTU             68U
#define E100_MAX_MTU             1500U
#define E100_ETH_HLEN            14U
#define E100_WAIT_SCB_LOOPS      2000U
#define E100_WAIT_CB_LOOPS       5000U

enum e100_csr_offset{
	E100_SCB_STATUS=0x00,
	E100_SCB_STAT_ACK=0x01,
	E100_SCB_CMD_LO=0x02,
	E100_SCB_CMD_HI=0x03,
	E100_SCB_GEN_PTR=0x04,
	E100_PORT=0x08,
	E100_EEPROM_CTRL=0x0e,
};

#define E100_SCB_RUS_NO_RES       0x08U
#define E100_SCB_STAT_SW_GEN      0x04U
#define E100_SCB_STAT_RNR         0x10U
#define E100_SCB_STAT_CU_IDLE     0x20U
#define E100_SCB_STAT_FRAME_RX    0x40U
#define E100_SCB_STAT_CB_DONE     0x80U
#define E100_SCB_STAT_RX          (E100_SCB_STAT_SW_GEN|E100_SCB_STAT_RNR|E100_SCB_STAT_FRAME_RX)
#define E100_SCB_STAT_TX          (E100_SCB_STAT_CU_IDLE|E100_SCB_STAT_CB_DONE)
#define E100_SCB_STAT_IRQ         (E100_SCB_STAT_RX|E100_SCB_STAT_TX)

#define E100_IRQ_ENABLE            0x00U
#define E100_IRQ_DISABLE           0x01U

#define E100_CUC_NOP               0x00U
#define E100_RUC_START             0x01U
#define E100_RUC_LOAD_BASE         0x06U
#define E100_CUC_START             0x10U
#define E100_CUC_RESUME            0x20U
#define E100_CUC_LOAD_BASE         0x60U

#define E100_PORT_RESET            0x00000000U
#define E100_PORT_SELECTIVE_RESET  0x00000002U

#define E100_EEPROM_SK             0x01U
#define E100_EEPROM_CS             0x02U
#define E100_EEPROM_DI             0x04U
#define E100_EEPROM_DO             0x08U
#define E100_EEPROM_READ           0x06U
#define E100_EEPROM_ADDR_BITS      6U

#define E100_CB_COMPLETE           0x8000U
#define E100_CB_OK                 0x2000U
#define E100_CB_IAADDR             0x0001U
#define E100_CB_CONFIG             0x0002U
#define E100_CB_TX                 0x0004U
#define E100_CB_TX_SF              0x0008U
#define E100_CB_S                  0x4000U
#define E100_CB_I                  0x2000U
#define E100_CB_EL                 0x8000U

typedef struct e100_rfd e100_rfd;
typedef struct e100_tbd e100_tbd;
typedef struct e100_cb e100_cb;
typedef struct e100_private e100_private;

struct e100_rfd{
	uint16_t status;
	uint16_t command;
	uint32_t link;
	uint32_t rbd;
	uint16_t actual_size;
	uint16_t size;
};

struct e100_tbd{
	uint32_t buffer_addr;
	uint16_t size;
	uint16_t eol;
};

struct e100_cb{
	uint16_t status;
	uint16_t command;
	uint32_t link;
	union{
		uint8_t iaaddr[6];
		struct{
			uint32_t tbd_array;
			uint16_t byte_count;
			uint8_t threshold;
			uint8_t tbd_count;
			e100_tbd tbd;
		}tcb;
		uint8_t config[24];
	}u;
};

static_assert(sizeof(e100_rfd)==16,"e100 RFD ABI mismatch");
static_assert(sizeof(e100_tbd)==8,"e100 TBD ABI mismatch");
static_assert(sizeof(e100_cb)==32,"e100 command block ABI mismatch");

#define E100_RX_STRIDE (sizeof(e100_rfd)+E100_BUFFER_SIZE)

struct e100_private{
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
	e100_rfd*rx_ring;
	dma_addr_t rx_ring_dma;
	e100_cb*tx_ring;
	dma_addr_t tx_ring_dma;
	uint8_t*tx_buffers;
	dma_addr_t tx_buffers_dma;
	unsigned rx_next;
	unsigned tx_next;
	unsigned tx_clean;
	unsigned tx_used;
	uint16_t pending;
	unsigned irq_active;
	bool running;
	bool stopping;
	bool removing;
	bool irq_registered;
	bool vectors_allocated;
};

static inline e100_rfd*e100_rx_rfd(e100_private*p,unsigned index){
	return (e100_rfd*)((uint8_t*)p->rx_ring+index*E100_RX_STRIDE);
}

static inline uint8_t*e100_rx_buffer(e100_private*p,unsigned index){
	return (uint8_t*)e100_rx_rfd(p,index)+sizeof(e100_rfd);
}

static inline uint16_t e100_cpu_to_le16(uint16_t value){
#if __BYTE_ORDER__==__ORDER_LITTLE_ENDIAN__
	return value;
#else
	return __builtin_bswap16(value);
#endif
}

static inline uint32_t e100_cpu_to_le32(uint32_t value){
#if __BYTE_ORDER__==__ORDER_LITTLE_ENDIAN__
	return value;
#else
	return __builtin_bswap32(value);
#endif
}

static inline uint16_t e100_le16_to_cpu(uint16_t value){
	return e100_cpu_to_le16(value);
}

static inline uint32_t e100_le32_to_cpu(uint32_t value){
	return e100_cpu_to_le32(value);
}

static inline uint8_t e100_read8(e100_private*p,unsigned offset){
	return mmio_read8((uint8_t*)p->mmio+offset);
}

static inline uint32_t e100_read32(e100_private*p,unsigned offset){
	return mmio_read32((uint8_t*)p->mmio+offset);
}

static inline void e100_write8(e100_private*p,unsigned offset,uint8_t value){
	mmio_write8((uint8_t*)p->mmio+offset,value);
}

static inline void e100_write32(e100_private*p,unsigned offset,uint32_t value){
	mmio_write32((uint8_t*)p->mmio+offset,value);
}

extern int e100_alloc_buffers(e100_private*p);
extern void e100_free_buffers(e100_private*p);
extern int e100_read_mac(e100_private*p,uint8_t mac[6]);
extern int e100_hw_start(e100_private*p);
extern int e100_quiesce_dma(e100_private*p);
extern int e100_program_mac(e100_private*p,const uint8_t address[6]);
extern int e100_program_rx_mode(e100_private*p,uint32_t flags);
extern int e100_xmit(e100_private*p,const void*packet,size_t length);
extern void e100_tx_reclaim_locked(e100_private*p);
extern void e100_rx_process(e100_private*p);
extern int e100_worker(void*arg);
extern bool e100_interrupt(unsigned irq,void*arg);

#endif
