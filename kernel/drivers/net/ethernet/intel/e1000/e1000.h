/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Intel 8254x PCI/PCI-X Ethernet definitions. */

#ifndef KERNEL_DRIVERS_NET_ETHERNET_INTEL_E1000_H
#define KERNEL_DRIVERS_NET_ETHERNET_INTEL_E1000_H

#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<list.h>
#include<kernel/soc/dma.h>
#include<kernel/mm/mmio.h>
#include<kernel/pci/pci.h>
#include<kernel/net/netdevice.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>

#define E1000_VENDOR_ID 0x8086

#define E1000_DEV_ID_82542                       0x1000
#define E1000_DEV_ID_82543GC_FIBER               0x1001
#define E1000_DEV_ID_82543GC_COPPER              0x1004
#define E1000_DEV_ID_82544EI_COPPER              0x1008
#define E1000_DEV_ID_82544EI_FIBER               0x1009
#define E1000_DEV_ID_82544GC_COPPER              0x100c
#define E1000_DEV_ID_82544GC_LOM                 0x100d
#define E1000_DEV_ID_82540EM                     0x100e
#define E1000_DEV_ID_82545EM_COPPER              0x100f
#define E1000_DEV_ID_82546EB_COPPER              0x1010
#define E1000_DEV_ID_82545EM_FIBER               0x1011
#define E1000_DEV_ID_82546EB_FIBER               0x1012
#define E1000_DEV_ID_82541EI                     0x1013
#define E1000_DEV_ID_82541ER_LOM                 0x1014
#define E1000_DEV_ID_82540EM_LOM                 0x1015
#define E1000_DEV_ID_82540EP_LOM                 0x1016
#define E1000_DEV_ID_82540EP                     0x1017
#define E1000_DEV_ID_82541EI_MOBILE              0x1018
#define E1000_DEV_ID_82547EI                     0x1019
#define E1000_DEV_ID_82547EI_MOBILE              0x101a
#define E1000_DEV_ID_82546EB_QUAD_COPPER         0x101d
#define E1000_DEV_ID_82540EP_LP                  0x101e
#define E1000_DEV_ID_82545GM_COPPER              0x1026
#define E1000_DEV_ID_82545GM_FIBER               0x1027
#define E1000_DEV_ID_82545GM_SERDES              0x1028
#define E1000_DEV_ID_82547GI                     0x1075
#define E1000_DEV_ID_82541GI                     0x1076
#define E1000_DEV_ID_82541GI_MOBILE              0x1077
#define E1000_DEV_ID_82541ER                     0x1078
#define E1000_DEV_ID_82546GB_COPPER              0x1079
#define E1000_DEV_ID_82546GB_FIBER               0x107a
#define E1000_DEV_ID_82546GB_SERDES              0x107b
#define E1000_DEV_ID_82541GI_LF                  0x107c
#define E1000_DEV_ID_82546GB_PCIE                0x108a
#define E1000_DEV_ID_82546GB_QUAD_COPPER         0x1099
#define E1000_DEV_ID_82546GB_QUAD_COPPER_KSP3    0x10b5
#define E1000_DEV_ID_INTEL_CE4100_GBE            0x2e6e

#define E1000_BAR                 0U
#define E1000_MMIO_MIN            0x6000U
#define E1000_RING_SIZE           64U
#define E1000_BUFFER_SIZE         2048U
#define E1000_RX_BUDGET           E1000_RING_SIZE
#define E1000_ETH_HLEN            14U
#define E1000_ETH_MIN_MTU         68U
#define E1000_ETH_MAX_MTU         1500U

#define E1000_CTRL                0x00000U
#define E1000_STATUS              0x00008U
#define E1000_EECD                0x00010U
#define E1000_EERD                0x00014U
#define E1000_CTRL_EXT            0x00018U
#define E1000_MDIC                0x00020U
#define E1000_FCAL                0x00028U
#define E1000_FCAH                0x0002cU
#define E1000_FCT                 0x00030U
#define E1000_VET                 0x00038U
#define E1000_ICR                 0x000c0U
#define E1000_ITR                 0x000c4U
#define E1000_IMS                 0x000d0U
#define E1000_IMC                 0x000d8U
#define E1000_RCTL                0x00100U
#define E1000_FCTTV               0x00170U
#define E1000_TXCW                0x00178U
#define E1000_TCTL                0x00400U
#define E1000_TIPG                0x00410U
#define E1000_PBA                 0x01000U
#define E1000_RDBAL               0x02800U
#define E1000_RDBAH               0x02804U
#define E1000_RDLEN               0x02808U
#define E1000_RDH                 0x02810U
#define E1000_RDT                 0x02818U
#define E1000_RDTR                0x02820U
#define E1000_RXDCTL              0x02828U
#define E1000_RADV                0x0282cU
#define E1000_TDBAL               0x03800U
#define E1000_TDBAH               0x03804U
#define E1000_TDLEN               0x03808U
#define E1000_TDH                 0x03810U
#define E1000_TDT                 0x03818U
#define E1000_TIDV                0x03820U
#define E1000_TXDCTL              0x03828U
#define E1000_TADV                0x0382cU
#define E1000_MTA                 0x05200U
#define E1000_RAL                 0x05400U
#define E1000_RAH                 0x05404U

#define E1000_82542_RDBAL         0x00110U
#define E1000_82542_RDBAH         0x00114U
#define E1000_82542_RDLEN         0x00118U
#define E1000_82542_RDH           0x00120U
#define E1000_82542_RDT           0x00128U
#define E1000_82542_RDTR          0x00108U
#define E1000_82542_TDBAL         0x00420U
#define E1000_82542_TDBAH         0x00424U
#define E1000_82542_TDLEN         0x00428U
#define E1000_82542_TDH           0x00430U
#define E1000_82542_TDT           0x00438U

#define E1000_CTRL_FD             BIT(0)
#define E1000_CTRL_LRST           BIT(3)
#define E1000_CTRL_ASDE           BIT(5)
#define E1000_CTRL_SLU            BIT(6)
#define E1000_CTRL_RST            BIT(26)
#define E1000_CTRL_RFCE           BIT(27)
#define E1000_CTRL_TFCE           BIT(28)
#define E1000_CTRL_SWDPIN1        BIT(19)
#define E1000_CTRL_MDIO           BIT(20)
#define E1000_CTRL_MDC            BIT(21)
#define E1000_CTRL_MDIO_DIR       BIT(24)
#define E1000_CTRL_MDC_DIR        BIT(25)

#define E1000_STATUS_FD           BIT(0)
#define E1000_STATUS_LU           BIT(1)
#define E1000_STATUS_FUNC_1       BIT(2)
#define E1000_STATUS_TBIMODE      BIT(5)
#define E1000_STATUS_SPEED_MASK   (BIT(6)|BIT(7))
#define E1000_STATUS_SPEED_100    BIT(6)
#define E1000_STATUS_SPEED_1000   BIT(7)
#define E1000_STATUS_PCIX_MODE    BIT(13)

#define E1000_EECD_SK             BIT(0)
#define E1000_EECD_CS             BIT(1)
#define E1000_EECD_DI             BIT(2)
#define E1000_EECD_DO             BIT(3)
#define E1000_EECD_REQ            BIT(6)
#define E1000_EECD_GNT            BIT(7)
#define E1000_EECD_SIZE           BIT(9)
#define E1000_EECD_ADDR_BITS      BIT(10)
#define E1000_EECD_TYPE           BIT(13)

#define E1000_EERD_START          BIT(0)
#define E1000_EERD_DONE           BIT(4)
#define E1000_EERD_ADDR_SHIFT     8U
#define E1000_EERD_DATA_SHIFT     16U

#define E1000_MDIC_REG_SHIFT      16U
#define E1000_MDIC_PHY_SHIFT      21U
#define E1000_MDIC_OP_WRITE       BIT(26)
#define E1000_MDIC_OP_READ        BIT(27)
#define E1000_MDIC_READY          BIT(28)
#define E1000_MDIC_ERROR          BIT(30)

#define E1000_ICR_TXDW            BIT(0)
#define E1000_ICR_LSC             BIT(2)
#define E1000_ICR_RXSEQ           BIT(3)
#define E1000_ICR_RXDMT0          BIT(4)
#define E1000_ICR_RXO             BIT(6)
#define E1000_ICR_RXT0            BIT(7)
#define E1000_INT_MASK (E1000_ICR_TXDW|E1000_ICR_LSC|E1000_ICR_RXSEQ|\
	E1000_ICR_RXDMT0|E1000_ICR_RXO|E1000_ICR_RXT0)

#define E1000_RCTL_EN             BIT(1)
#define E1000_RCTL_UPE            BIT(3)
#define E1000_RCTL_MPE            BIT(4)
#define E1000_RCTL_BAM            BIT(15)
#define E1000_RCTL_SECRC          BIT(26)

#define E1000_TCTL_EN             BIT(1)
#define E1000_TCTL_PSP            BIT(3)
#define E1000_TCTL_CT_SHIFT       4U
#define E1000_TCTL_COLD_SHIFT     12U
#define E1000_TCTL_RTLC           BIT(24)

#define E1000_TXCW_FD             BIT(5)
#define E1000_TXCW_PAUSE_MASK     (BIT(7)|BIT(8))
#define E1000_TXCW_ANE            BIT(31)

#define E1000_RAH_AV              BIT(31)
#define E1000_RXD_STAT_DD         BIT(0)
#define E1000_RXD_STAT_EOP        BIT(1)
#define E1000_RXD_ERR_FRAME       0x97U
#define E1000_TXD_CMD_EOP         BIT(0)
#define E1000_TXD_CMD_IFCS        BIT(1)
#define E1000_TXD_CMD_RS          BIT(3)
#define E1000_TXD_CMD_RPS         BIT(4)
#define E1000_TXD_STAT_DD         BIT(0)
#define E1000_TXD_STAT_ERRORS     (BIT(1)|BIT(2)|BIT(3))

typedef enum e1000_mac_type{
	E1000_MAC_82542,
	E1000_MAC_82543,
	E1000_MAC_82544,
	E1000_MAC_82540,
	E1000_MAC_82545,
	E1000_MAC_82545_REV3,
	E1000_MAC_82546,
	E1000_MAC_82546_REV3,
	E1000_MAC_82541,
	E1000_MAC_82541_REV2,
	E1000_MAC_82547,
	E1000_MAC_82547_REV2,
	E1000_MAC_CE4100,
}e1000_mac_type;

typedef enum e1000_media_type{
	E1000_MEDIA_COPPER,
	E1000_MEDIA_FIBER,
	E1000_MEDIA_SERDES,
}e1000_media_type;

typedef enum e1000_nvm_type{
	E1000_NVM_NONE,
	E1000_NVM_MICROWIRE,
	E1000_NVM_SPI,
}e1000_nvm_type;

typedef struct e1000_rx_desc{
	uint64_t buffer_addr;
	uint16_t length;
	uint16_t checksum;
	uint8_t status;
	uint8_t errors;
	uint16_t special;
}__attribute__((packed,aligned(16)))e1000_rx_desc;

typedef struct e1000_tx_desc{
	uint64_t buffer_addr;
	uint16_t length;
	uint8_t checksum_offset;
	uint8_t command;
	uint8_t status;
	uint8_t checksum_start;
	uint16_t special;
}__attribute__((packed,aligned(16)))e1000_tx_desc;

static_assert(sizeof(e1000_rx_desc)==16,"e1000 RX descriptor size mismatch");
static_assert(sizeof(e1000_tx_desc)==16,"e1000 TX descriptor size mismatch");

typedef struct e1000_adapter{
	pci_dev*pdev;
	struct device*dma_dev;
	net_device*netdev;
	uint8_t*hw_addr;
	uint64_t mmio_size;
	e1000_mac_type mac_type;
	e1000_media_type media_type;
	e1000_nvm_type nvm_type;
	unsigned nvm_address_bits;
	unsigned nvm_delay_us;
	unsigned nvm_word_size;
	spinlock ring_lock;
	e1000_rx_desc*rx_desc;
	e1000_tx_desc*tx_desc;
	dma_addr_t rx_desc_dma;
	dma_addr_t tx_desc_dma;
	uint8_t*rx_buffers;
	uint8_t*tx_buffers;
	dma_addr_t rx_buffers_dma;
	dma_addr_t tx_buffers_dma;
	unsigned rx_next;
	unsigned tx_next;
	unsigned tx_clean;
	unsigned tx_used;
	/* A packet may occupy two descriptors on 82544 PCI-X.  The bit is set
	 * only on the descriptor which carries the completion (RS/RPS) status. */
	bool tx_packet_end[E1000_RING_SIZE];
	volatile unsigned pending_rx_errors;
	volatile unsigned pending_tx_errors;
	wait_queue worker_wait;
	task*rx_worker;
	int irq;
	volatile unsigned irq_active;
	bool irq_vector_allocated;
	bool irq_registered;
	bool running;
	bool removing;
	bool link_up;
	bool rx_pending;
	bool link_pending;
	bool worker_stopping;
}e1000_adapter;

static inline uint32_t e1000_read(e1000_adapter*a,unsigned reg){
	return mmio_read32(a->hw_addr+reg);
}

static inline void e1000_write(e1000_adapter*a,unsigned reg,uint32_t value){
	mmio_write32(a->hw_addr+reg,value);
}

static inline void e1000_flush(e1000_adapter*a){
	(void)e1000_read(a,E1000_STATUS);
}

extern int e1000_identify(e1000_adapter*a,uintptr_t type);
extern int e1000_reset(e1000_adapter*a);
extern int e1000_read_mac(e1000_adapter*a,uint8_t address[6]);
extern void e1000_program_mac(e1000_adapter*a,const uint8_t address[6]);
extern int e1000_mdio_read(e1000_adapter*a,unsigned phy,unsigned reg,uint16_t*value);
extern int e1000_mdio_write(e1000_adapter*a,unsigned phy,unsigned reg,uint16_t value);
extern void e1000_setup_link(e1000_adapter*a);

#endif
