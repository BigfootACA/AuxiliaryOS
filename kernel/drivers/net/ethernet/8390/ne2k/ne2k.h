/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef _KERNEL_DRIVERS_NET_ETHERNET_8390_NE2K_H
#define _KERNEL_DRIVERS_NET_ETHERNET_8390_NE2K_H

#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/driver.h>
#include<kernel/mm/mmio.h>
#include<kernel/net/netdevice.h>
#include<kernel/pci/pci.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>

#define NE2K_IO_SIZE             0x20U
#define NE2K_DATA_PORT           0x10U
#define NE2K_RESET               0x1fU
#define NE2K_TX_START_PAGE       0x40U
#define NE2K_RX_START_PAGE       0x4cU
#define NE2K_RX_STOP_PAGE        0x80U
#define NE2K_RX_STOP_PAGE_HT80229 0x60U
#define NE2K_MAX_FRAME           1518U
#define NE2K_MIN_FRAME           60U
#define NE2K_RX_BUDGET           32U

#define NE2K_CMD                 0x00U
#define NE2K_PSTART              0x01U
#define NE2K_PSTOP               0x02U
#define NE2K_BOUNDARY            0x03U
#define NE2K_TSR                0x04U
#define NE2K_TPSR               0x04U
#define NE2K_TBCR0              0x05U
#define NE2K_TBCR1              0x06U
#define NE2K_ISR                0x07U
#define NE2K_RSAR0              0x08U
#define NE2K_RSAR1              0x09U
#define NE2K_RBCR0              0x0aU
#define NE2K_RBCR1              0x0bU
#define NE2K_RCR                0x0cU
#define NE2K_TCR                0x0dU
#define NE2K_DCR                0x0eU
#define NE2K_IMR                0x0fU
#define NE2K_CURR               0x07U
#define NE2K_PAR                0x01U
#define NE2K_MAR                0x08U

#define NE2K_CMD_STOP           0x01U
#define NE2K_CMD_START          0x02U
#define NE2K_CMD_TRANS          0x04U
#define NE2K_CMD_RREAD          0x08U
#define NE2K_CMD_RWRITE         0x10U
#define NE2K_CMD_NODMA          0x20U
#define NE2K_CMD_PAGE1          0x40U

#define NE2K_ISR_RX             0x01U
#define NE2K_ISR_TX             0x02U
#define NE2K_ISR_RX_ERR         0x04U
#define NE2K_ISR_TX_ERR         0x08U
#define NE2K_ISR_OVER           0x10U
#define NE2K_ISR_COUNTERS       0x20U
#define NE2K_ISR_RDC            0x40U
#define NE2K_ISR_RESET          0x80U
#define NE2K_ISR_MASK           0x3fU

#define NE2K_RSR_RX_OK          0x01U

#define NE2K_RCR_BROADCAST      0x04U
#define NE2K_RCR_MULTICAST      0x08U
#define NE2K_RCR_PHYSICAL       0x10U
#define NE2K_RCR_PROMISC        0x1fU
#define NE2K_RCR_MONITOR        0x20U
#define NE2K_TCR_LOOPBACK       0x02U
#define NE2K_DCR_WORD           0x01U
#define NE2K_DCR_NORMAL         0x08U
#define NE2K_DCR_FIFO_8         0x40U

typedef struct ne2k_private ne2k_private;

typedef enum ne2k_data_mode{
	NE2K_DATA_8,
	NE2K_DATA_16,
	NE2K_DATA_32,
	NE2K_DATA_32_ONLY,
}ne2k_data_mode;

struct ne2k_private{
	pci_dev*pdev;
	device*dma_dev;
	net_device*netdev;
	void*io;
	spinlock lock;
	wait_queue worker_wait;
	task*worker;
	uint8_t*rx_scratch;
	uint32_t rx_mode;
	uint16_t pending;
	uint8_t rx_stop_page;
	ne2k_data_mode data_mode;
	unsigned irq;
	unsigned irq_active;
	bool running;
	bool stopping;
	bool removing;
	bool worker_active;
	bool recovering;
	bool tx_busy;
	bool irq_registered;
	bool vectors_allocated;
	bool prom_doubled;
};

static inline uint8_t ne2k_read8(ne2k_private*p,unsigned offset){
	return mmio_read8(p->io+offset);
}

static inline void ne2k_write8(ne2k_private*p,unsigned offset,uint8_t value){
	mmio_write8(p->io+offset,value);
}

static inline void ne2k_select_page(ne2k_private*p,uint8_t page){
	uint8_t state=p->running?NE2K_CMD_START:NE2K_CMD_STOP;
	ne2k_write8(p,NE2K_CMD,(uint8_t)(NE2K_CMD_NODMA|state|page));
}

static inline uint8_t ne2k_rx_config(uint32_t mode){
	if(mode&NETDEV_F_PROMISC)return NE2K_RCR_PROMISC;
	return NE2K_RCR_BROADCAST|NE2K_RCR_PHYSICAL|
		(mode&NETDEV_F_ALLMULTI?NE2K_RCR_MULTICAST:0);
}

extern int ne2k_read_prom(ne2k_private*p,uint8_t*address);
extern int ne2k_hw_init(ne2k_private*p);
extern int ne2k_hw_init_address(ne2k_private*p,const uint8_t address[6]);
extern void ne2k_program_rx_mode_locked(ne2k_private*p,uint32_t mode);
extern void ne2k_hw_stop(ne2k_private*p);
extern int ne2k_tx_start_locked(ne2k_private*p,const void*packet,size_t length);
extern bool ne2k_rx_process(ne2k_private*p);
extern bool ne2k_rx_overrun(ne2k_private*p,uint16_t pending);
extern void ne2k_tx_reclaim_locked(ne2k_private*p,uint16_t status);
extern int ne2k_quiesce_dma(ne2k_private*p);
extern int ne2k_worker(void*arg);
extern bool ne2k_interrupt(unsigned irq,void*arg);

#endif
