/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Intel 82575 and newer igb controller definitions for AuxiliaryOS. */

#ifndef KERNEL_DRIVERS_NET_ETHERNET_INTEL_IGB_H
#define KERNEL_DRIVERS_NET_ETHERNET_INTEL_IGB_H

#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<list.h>
#include<kernel/soc/dma.h>
#include<kernel/core/driver.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/net/mdio.h>
#include<kernel/net/phy.h>
#include<kernel/net/netdevice.h>
#include<kernel/pci/pci.h>

#define IGB_VENDOR_ID             0x8086
#define IGB_BAR                   0U
#define IGB_BAR_MIN_SIZE          0x6000U
#define IGB_RING_SIZE             128U
#define IGB_BUFFER_SIZE           2048U
#define IGB_MAX_QUEUE_PAIRS       16U
#define IGB_ACTIVE_QUEUE_PAIRS    1U
#define IGB_NVM_POLL_LIMIT        100000U
#define IGB_MDIC_POLL_LIMIT       100000U

/* Main MAC registers. */
#define IGB_REG_CTRL              0x00000U
#define IGB_REG_STATUS            0x00008U
#define IGB_REG_EECD              0x00010U
#define IGB_REG_EERD              0x00014U
#define IGB_REG_CTRL_EXT          0x00018U
#define IGB_REG_MDIC              0x00020U
#define IGB_REG_ICR               0x000c0U
#define IGB_REG_IMS               0x000d0U
#define IGB_REG_IMC               0x000d8U
#define IGB_REG_IAM               0x000e0U
#define IGB_REG_RCTL              0x00100U
#define IGB_REG_TCTL              0x00400U
#define IGB_REG_GPIE              0x01514U
#define IGB_REG_EIMS              0x01524U
#define IGB_REG_EIMC              0x01528U
#define IGB_REG_EIAC              0x0152cU
#define IGB_REG_EIAM              0x01530U
#define IGB_REG_MSIXBM(_n)        (0x01600U+4U*(_n))
#define IGB_REG_EITR(_n)          (0x01680U+4U*(_n))
#define IGB_REG_IVAR0             0x01700U
#define IGB_REG_IVAR_MISC         0x01740U
#define IGB_REG_RDBAL(_n)         ((_n)<4U?0x02800U+0x100U*(_n): \
	0x0c000U+0x40U*(_n))
#define IGB_REG_RDBAH(_n)         ((_n)<4U?0x02804U+0x100U*(_n): \
	0x0c004U+0x40U*(_n))
#define IGB_REG_RDLEN(_n)         ((_n)<4U?0x02808U+0x100U*(_n): \
	0x0c008U+0x40U*(_n))
#define IGB_REG_SRRCTL(_n)        ((_n)<4U?0x0280cU+0x100U*(_n): \
	0x0c00cU+0x40U*(_n))
#define IGB_REG_RDH(_n)           ((_n)<4U?0x02810U+0x100U*(_n): \
	0x0c010U+0x40U*(_n))
#define IGB_REG_RDT(_n)           ((_n)<4U?0x02818U+0x100U*(_n): \
	0x0c018U+0x40U*(_n))
#define IGB_REG_RXDCTL(_n)        ((_n)<4U?0x02828U+0x100U*(_n): \
	0x0c028U+0x40U*(_n))
#define IGB_REG_TDBAL(_n)         ((_n)<4U?0x03800U+0x100U*(_n): \
	0x0e000U+0x40U*(_n))
#define IGB_REG_TDBAH(_n)         ((_n)<4U?0x03804U+0x100U*(_n): \
	0x0e004U+0x40U*(_n))
#define IGB_REG_TDLEN(_n)         ((_n)<4U?0x03808U+0x100U*(_n): \
	0x0e008U+0x40U*(_n))
#define IGB_REG_TDH(_n)           ((_n)<4U?0x03810U+0x100U*(_n): \
	0x0e010U+0x40U*(_n))
#define IGB_REG_TDT(_n)           ((_n)<4U?0x03818U+0x100U*(_n): \
	0x0e018U+0x40U*(_n))
#define IGB_REG_TXDCTL(_n)        ((_n)<4U?0x03828U+0x100U*(_n): \
	0x0e028U+0x40U*(_n))
#define IGB_REG_RXCSUM            0x05000U
#define IGB_REG_MTA(_n)           (0x05200U+4U*(_n))
#define IGB_REG_RAL(_n)           (0x05400U+8U*(_n))
#define IGB_REG_RAH(_n)           (0x05404U+8U*(_n))
#define IGB_REG_VFTA(_n)          (0x05600U+4U*(_n))
#define IGB_REG_MRQC              0x05818U

/* CTRL, CTRL_EXT and STATUS. */
#define IGB_CTRL_SLU              BIT(6)
#define IGB_CTRL_RST              BIT(26)
#define IGB_CTRL_EXT_LINK_MASK    (BIT(22)|BIT(23))
#define IGB_CTRL_EXT_LINK_KX      BIT(22)
#define IGB_CTRL_EXT_LINK_SGMII   BIT(23)
#define IGB_CTRL_EXT_LINK_SERDES  (BIT(22)|BIT(23))
#define IGB_CTRL_EXT_EIAME        BIT(24)
#define IGB_CTRL_EXT_DRV_LOAD     BIT(28)
#define IGB_CTRL_EXT_IRCA         BIT(0)
#define IGB_CTRL_EXT_PBA_CLR      BIT(31)
#define IGB_STATUS_FD             BIT(0)
#define IGB_STATUS_LU             BIT(1)
#define IGB_STATUS_SPEED_100      BIT(6)
#define IGB_STATUS_SPEED_1000     BIT(7)

/* Interrupt causes and extended queue causes. */
#define IGB_ICR_TXDW              BIT(0)
#define IGB_ICR_LSC               BIT(2)
#define IGB_ICR_RXSEQ             BIT(3)
#define IGB_ICR_RXDMT0            BIT(4)
#define IGB_ICR_RXT0              BIT(7)
#define IGB_ICR_DOUTSYNC          BIT(28)
#define IGB_ICR_DRSTA             BIT(30)
#define IGB_ICR_INT_ASSERTED      BIT(31)
#define IGB_IRQ_CAUSES            (IGB_ICR_TXDW|IGB_ICR_LSC|IGB_ICR_RXSEQ| \
	IGB_ICR_RXDMT0|IGB_ICR_RXT0|IGB_ICR_DOUTSYNC|IGB_ICR_DRSTA)
#define IGB_EICR_RX_QUEUE0        BIT(0)
#define IGB_EICR_TX_QUEUE0        BIT(8)
#define IGB_EICR_OTHER            BIT(31)
#define IGB_IVAR_VALID            BIT(7)
#define IGB_GPIE_NSICR            BIT(0)
#define IGB_GPIE_MSIX_MODE        BIT(4)
#define IGB_GPIE_EIAME            BIT(30)
#define IGB_GPIE_PBA              BIT(31)

/* Receive/transmit datapath controls. */
#define IGB_RCTL_EN                BIT(1)
#define IGB_RCTL_UPE               BIT(3)
#define IGB_RCTL_MPE               BIT(4)
#define IGB_RCTL_LPE               BIT(5)
#define IGB_RCTL_BAM               BIT(15)
#define IGB_RCTL_SECRC             BIT(26)
#define IGB_TCTL_EN                BIT(1)
#define IGB_TCTL_PSP               BIT(3)
#define IGB_TCTL_CT                (0xffU<<4)
#define IGB_TCTL_COLD              (0x3ffU<<12)
#define IGB_TCTL_RTLC              BIT(24)
#define IGB_QUEUE_ENABLE           BIT(25)
#define IGB_SRRCTL_BSIZE_2048      (IGB_BUFFER_SIZE>>10)
#define IGB_SRRCTL_ADV_ONEBUF      BIT(25)
#define IGB_RAH_AV                 BIT(31)

/* NVM and MDIO commands. */
#define IGB_EECD_AUTO_RD           BIT(9)
#define IGB_EERD_START             BIT(0)
#define IGB_EERD_DONE              BIT(1)
#define IGB_EERD_ADDR_SHIFT        2U
#define IGB_EERD_DATA_SHIFT        16U
#define IGB_MDIC_DATA_MASK         0xffffU
#define IGB_MDIC_REG_SHIFT         16U
#define IGB_MDIC_PHY_SHIFT         21U
#define IGB_MDIC_OP_WRITE          BIT(26)
#define IGB_MDIC_OP_READ           BIT(27)
#define IGB_MDIC_READY             BIT(28)
#define IGB_MDIC_ERROR             BIT(30)

/* Advanced receive and transmit descriptor status/commands. */
#define IGB_RXD_STAT_DD            BIT(0)
#define IGB_RXD_STAT_EOP           BIT(1)
#define IGB_RXD_ERR_MASK           (BIT(24)|BIT(25)|BIT(26)|BIT(28)|BIT(31))
#define IGB_TXD_DTYP_DATA          0x00300000U
#define IGB_TXD_DCMD_EOP           BIT(24)
#define IGB_TXD_DCMD_IFCS          BIT(25)
#define IGB_TXD_DCMD_RS            BIT(27)
#define IGB_TXD_DCMD_DEXT          BIT(29)
#define IGB_TXD_PAYLEN_SHIFT       14U
#define IGB_TXD_STAT_DD            BIT(0)

typedef enum igb_mac_type{
	IGB_MAC_82575,
	IGB_MAC_82576,
	IGB_MAC_82580,
	IGB_MAC_I350,
	IGB_MAC_I354,
	IGB_MAC_I210,
	IGB_MAC_I211,
}igb_mac_type;

typedef enum igb_media_type{
	IGB_MEDIA_COPPER,
	IGB_MEDIA_SGMII,
	IGB_MEDIA_SERDES,
}igb_media_type;

typedef struct igb_info{
	const char*name;
	igb_mac_type mac;
	igb_media_type media;
	unsigned max_queues;
}igb_info;

typedef union igb_rx_desc{
	struct{
		uint64_t packet_addr;
		uint64_t header_addr;
	}read;
	struct{
		uint64_t lower;
		uint32_t status_error;
		uint16_t length;
		uint16_t vlan;
	}writeback;
}cdecl_attr_packed igb_rx_desc;

typedef union igb_tx_desc{
	struct{
		uint64_t buffer_addr;
		uint32_t cmd_type_len;
		uint32_t olinfo_status;
	}read;
	struct{
		uint64_t reserved;
		uint32_t sequence;
		uint32_t status;
	}writeback;
}cdecl_attr_packed igb_tx_desc;

typedef struct igb_buffer{
	uint8_t*cpu;
	dma_addr_t dma;
}igb_buffer;

typedef struct igb_ring{
	igb_rx_desc*rx_desc;
	igb_tx_desc*tx_desc;
	dma_addr_t rx_desc_dma;
	dma_addr_t tx_desc_dma;
	igb_buffer rx_buffer[IGB_RING_SIZE];
	igb_buffer tx_buffer[IGB_RING_SIZE];
	unsigned queue;
	unsigned rx_next;
	unsigned tx_next;
	unsigned tx_clean;
	unsigned tx_used;
}igb_ring;

typedef struct igb_adapter{
	pci_dev*pdev;
	device*dma_dev;
	uint8_t*io;
	const igb_info*info;
	igb_media_type media;
	net_device*netdev;
	mii_bus*mdiobus;
	phy_device*phydev;
	igb_ring ring[IGB_ACTIVE_QUEUE_PAIRS];
	spinlock state_lock;
	wait_queue work_wait;
	task*worker;
	unsigned irq;
	unsigned generation;
	uint32_t irq_mask;
	uint8_t mac[6];
	bool device_enabled;
	bool irq_registered;
	bool opened;
	bool work_pending;
	bool worker_active;
	bool stopping;
	volatile unsigned pending_rx_errors;
	volatile unsigned pending_tx_errors;
	volatile unsigned pending_rx_drops;
	bool reset_done;
}igb_adapter;

#endif
