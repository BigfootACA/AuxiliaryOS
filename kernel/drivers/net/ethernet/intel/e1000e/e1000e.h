/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_NET_ETHERNET_INTEL_E1000E_H
#define KERNEL_DRIVERS_NET_ETHERNET_INTEL_E1000E_H

#include<defines.h>
#include<assert.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<list.h>
#include<kernel/soc/dma.h>
#include<kernel/pci/pci.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>

#define E1000E_VENDOR_ID       0x8086U
#define E1000E_RX_RING_SIZE    128U
#define E1000E_TX_RING_SIZE    128U
#define E1000E_BUFFER_SIZE     2048U
#define E1000E_MMIO_MIN_SIZE   0x6000U
#define E1000E_NVM_WORDS       64U

typedef enum e1000e_mac_family{
	E1000E_82571,
	E1000E_82572,
	E1000E_82573,
	E1000E_82574,
	E1000E_82583,
	E1000E_80003ES2LAN,
	E1000E_ICH8,
	E1000E_ICH9,
	E1000E_ICH10,
	E1000E_PCH,
	E1000E_PCH2,
	E1000E_PCH_LPT,
	E1000E_PCH_SPT,
	E1000E_PCH_CNP,
	E1000E_PCH_TGP,
	E1000E_PCH_ADP,
	E1000E_PCH_MTP,
	E1000E_PCH_PTP,
}e1000e_mac_family;

#define E1000E_INFO_INTEGRATED BIT(0)
#define E1000E_INFO_MSIX_IVAR  BIT(1)
#define E1000E_INFO_SERDES     BIT(2)
#define E1000E_ID_FAMILY_MASK  0xffU
#define E1000E_ID_SERDES       BIT(8)

typedef struct e1000e_info{
	const char*name;
	e1000e_mac_family family;
	uint32_t flags;
}e1000e_info;

typedef struct e1000e_rx_desc{
	uint64_t address;
	uint16_t length;
	uint16_t checksum;
	uint8_t status;
	uint8_t errors;
	uint16_t special;
}cdecl_attr_packed e1000e_rx_desc;

typedef struct e1000e_tx_desc{
	uint64_t address;
	uint16_t length;
	uint8_t checksum_offset;
	uint8_t command;
	uint8_t status;
	uint8_t checksum_start;
	uint16_t special;
}cdecl_attr_packed e1000e_tx_desc;

typedef struct e1000e_priv{
	pci_dev*pdev;
	struct device*dma_dev;
	struct net_device*netdev;
	const e1000e_info*info;
	uint32_t quirks;
	uint8_t*hw_addr;
	uint8_t*rx_buffers;
	uint8_t*tx_buffers;
	e1000e_rx_desc*rx_ring;
	e1000e_tx_desc*tx_ring;
	dma_addr_t rx_buffers_dma;
	dma_addr_t tx_buffers_dma;
	dma_addr_t rx_ring_dma;
	dma_addr_t tx_ring_dma;
	spinlock state_lock;
	wait_queue rx_wait;
	wait_queue state_wait;
	task*rx_worker;
	uint32_t irq_mask;
	unsigned rx_next;
	unsigned tx_head;
	unsigned tx_tail;
	unsigned tx_used;
	volatile unsigned irq_active;
	int irq;
	uint8_t mac[6];
	uint8_t phy_addr;
	bool irq_claimed;
	bool opened;
	bool stopping;
	bool rx_pending;
	bool link_pending;
	bool rx_active;
	volatile unsigned pending_rx_errors;
	volatile unsigned pending_tx_errors;
	bool nvm_valid;
	bool vectors_allocated;
	bool removing;
}e1000e_priv;

extern const struct pci_device_id e1000e_pci_ids[];
extern const e1000e_info*e1000e_info_for_family(e1000e_mac_family family);

extern uint32_t e1000e_read(e1000e_priv*priv,unsigned reg);
extern void e1000e_write(e1000e_priv*priv,unsigned reg,uint32_t value);
extern int e1000e_hw_reset(e1000e_priv*priv);
extern void e1000e_hw_stop(e1000e_priv*priv);
extern int e1000e_read_mac(e1000e_priv*priv,uint8_t mac[6]);
extern void e1000e_write_mac(e1000e_priv*priv,const uint8_t mac[6]);
extern int e1000e_phy_restart(e1000e_priv*priv);
extern void e1000e_update_link(e1000e_priv*priv);

extern int e1000e_probe(pci_dev*pdev,const struct pci_device_id*id);
extern int e1000e_pci_quiesce(pci_dev*pdev);
extern void e1000e_remove(pci_dev*pdev);

#endif
