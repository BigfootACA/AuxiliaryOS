/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_NET_ETHERNET_BROADCOM_GENET_BCMGENET_H
#define KERNEL_DRIVERS_NET_ETHERNET_BROADCOM_GENET_BCMGENET_H

#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/soc/dma.h>
#include<kernel/core/spinlock.h>
#include<kernel/soc/clock.h>
#include<kernel/net/mdio.h>
#include<kernel/net/phy.h>
#include<kernel/task/task.h>

#define GENET_DESC_COUNT 256U
#define GENET_RING_INDEX 0U
#define GENET_RX_BUF_LEN 2048U
#define GENET_TX_BUF_LEN 2048U
#define GENET_STATUS_LEN 64U
#define GENET_RX_OFFSET  66U

#define GENET_SYS_OFF     0x0000U
#define GENET_EXT_OFF     0x0080U
#define GENET_INTRL2_0_OFF 0x0200U
#define GENET_INTRL2_1_OFF 0x0240U
#define GENET_RBUF_OFF    0x0300U
#define GENET_UMAC_OFF    0x0800U

#define SYS_REV_CTRL       0x00U
#define SYS_PORT_CTRL      0x04U
#define SYS_RBUF_FLUSH_CTRL 0x08U
#define PORT_MODE_INT_EPHY 0U
#define PORT_MODE_INT_GPHY 1U
#define PORT_MODE_EXT_EPHY 2U
#define PORT_MODE_EXT_GPHY 3U
#define PORT_MODE_EXT_RVMII_25 (4U|BIT(4))
#define PORT_MODE_EXT_RVMII_50 4U

#define EXT_RGMII_OOB_CTRL 0x0cU
#define RGMII_MODE_EN_V123 BIT(0)
#define RGMII_LINK         BIT(4)
#define OOB_DISABLE        BIT(5)
#define RGMII_MODE_EN      BIT(6)
#define ID_MODE_DIS        BIT(16)

#define RBUF_CTRL          0x00U
#define RBUF_64B_EN        BIT(0)
#define RBUF_ALIGN_2B      BIT(1)
#define RBUF_CHK_CTRL      0x14U
#define RBUF_L3_PARSE_DIS  BIT(5)
#define RBUF_TBUF_SIZE_CTRL 0xb4U
#define RBUF_FLUSH_CTRL_V1 0x04U
#define TBUF_CTRL          0x00U
#define TBUF_64B_EN        BIT(0)
#define TBUF_CTRL_V1       0x80U

#define UMAC_CMD           0x008U
#define CMD_TX_EN          BIT(0)
#define CMD_RX_EN          BIT(1)
#define CMD_SPEED_10       0U
#define CMD_SPEED_100      1U
#define CMD_SPEED_1000     2U
#define CMD_SPEED_SHIFT    2U
#define CMD_SPEED_MASK     3U
#define CMD_PROMISC        BIT(4)
#define CMD_RX_PAUSE_IGNORE BIT(8)
#define CMD_HD_EN          BIT(10)
#define CMD_SW_RESET       BIT(13)
#define CMD_TX_PAUSE_IGNORE BIT(28)
#define UMAC_MAC0          0x00cU
#define UMAC_MAC1          0x010U
#define UMAC_MAX_FRAME_LEN 0x014U
#define UMAC_MIB_CTRL      0x580U
#define MIB_RESET_RX       BIT(0)
#define MIB_RESET_RUNT     BIT(1)
#define MIB_RESET_TX       BIT(2)
#define UMAC_MDIO_CMD      0x614U
#define MDIO_START_BUSY    BIT(29)
#define MDIO_READ_FAIL     BIT(28)
#define MDIO_RD            (2U<<26)
#define MDIO_WR            (1U<<26)
#define MDIO_PMD_SHIFT     21U
#define MDIO_REG_SHIFT     16U

#define INTRL2_CPU_STAT        0x00U
#define INTRL2_CPU_CLEAR       0x08U
#define INTRL2_CPU_MASK_STATUS 0x0cU
#define INTRL2_CPU_MASK_SET    0x10U
#define INTRL2_CPU_MASK_CLEAR  0x14U
#define UMAC_IRQ_LINK_UP       BIT(4)
#define UMAC_IRQ_LINK_DOWN     BIT(5)
#define UMAC_IRQ_MDIO_DONE     BIT(23)
#define UMAC_IRQ_MDIO_ERROR    BIT(24)
#define UMAC_IRQ1_TX_RING0     BIT(0)
#define UMAC_IRQ1_RX_RING0     BIT(16)

#define DMA_DESC_LENGTH_STATUS 0x00U
#define DMA_DESC_ADDRESS_LO    0x04U
#define DMA_DESC_ADDRESS_HI    0x08U
#define DMA_BUFLENGTH_SHIFT    16U
#define DMA_SOP                0x2000U
#define DMA_EOP                0x4000U
#define DMA_TX_APPEND_CRC      0x0040U
#define DMA_RX_CRC_ERROR       0x0002U
#define DMA_RX_OV              0x0001U
#define DMA_RX_NO              0x0008U
#define DMA_RX_LG              0x0010U
#define DMA_RX_RXER            0x0004U
#define DMA_RX_ERRORS (DMA_RX_CRC_ERROR|DMA_RX_OV|DMA_RX_NO|DMA_RX_LG|DMA_RX_RXER)

#define DMA_RING_SIZE          0x40U
#define DMA_RINGS_SIZE         (DMA_RING_SIZE*17U)
#define DMA_RING_CFG           0x00U
#define DMA_CTRL               0x04U
#define DMA_SCB_BURST_SIZE     0x0cU
#define DMA_RING_BUF_EN_SHIFT  1U
#define DMA_EN                 BIT(0)
#define DMA_RW_INDEX_MASK      0xffffU
#define DMA_RING_SIZE_SHIFT    16U
#define DMA_XOFF_THRESHOLD_SHIFT 16U

typedef enum bcmgenet_version{
	GENET_V1=1,GENET_V2,GENET_V3,GENET_V4,GENET_V5,
}bcmgenet_version;

typedef struct bcmgenet_hw_params{
	bcmgenet_version version;
	uint32_t rdma_offset;
	uint32_t tdma_offset;
	uint8_t words_per_bd;
	uint8_t dma_ring_buf_size;
	uint8_t dma_start_addr;
	uint8_t dma_end_addr;
	uint8_t dma_done_thresh;
	uint8_t dma_flow_period;
	uint8_t dma_read_ptr;
	uint8_t dma_write_ptr;
	uint8_t dma_cons_index;
	uint8_t dma_prod_index;
	uint8_t dma_ctrl;
	uint8_t dma_burst;
	uint8_t qtag_mask;
	bool address_40bit;
}bcmgenet_hw_params;

typedef struct bcmgenet_plat_data{
	const bcmgenet_hw_params*hw;
	uint8_t dma_burst;
}bcmgenet_plat_data;

typedef struct bcmgenet_buffer{
	uint8_t*cpu;
	dma_addr_t dma;
}bcmgenet_buffer;

typedef struct bcmgenet_priv{
	uint8_t*base;
	struct device*device;
	struct net_device*netdev;
	const bcmgenet_plat_data*pdata;
	clk*clock;
	mii_bus*mdiobus;
	phy_device*phydev;
	spinlock ring_lock;
	unsigned irq0;
	unsigned irq1;
	irq_type irq0_type;
	irq_type irq1_type;
	uint16_t rx_cons;
	uint16_t tx_prod;
	uint16_t tx_cons;
	uint16_t tx_used;
	bcmgenet_buffer rx[GENET_DESC_COUNT];
	bcmgenet_buffer tx[GENET_DESC_COUNT];
	/* IRQs only enqueue work; protocol processing runs in this task context. */
	wait_queue event_wait;
	task*worker;
	bool rx_pending;
	bool tx_pending;
	bool worker_stopping;
	bool rx_active;
	bool buffers_allocated;
	bool irq0_registered;
	bool irq1_registered;
	bool running;
}bcmgenet_priv;

#endif
