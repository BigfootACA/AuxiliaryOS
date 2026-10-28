/* SPDX-License-Identifier: (GPL-2.0 OR MIT) */
/* Copyright (c) 2018 Synopsys, Inc. and/or its affiliates. */
#ifndef STMMAC_DWXGMAC2_H
#define STMMAC_DWXGMAC2_H

#include "../stmmac-core/stmmac-core.h"

#define XGMAC_TX_CONFIG 0x0000U
#define XGMAC_TX_SPEED_MASK UINT32_C(0xe0000000)
#define XGMAC_TX_JD BIT(16)
#define XGMAC_TX_ENABLE BIT(0)
#define XGMAC_RX_CONFIG 0x0004U
#define XGMAC_RX_GPSL_MASK UINT32_C(0x3fff0000)
#define XGMAC_RX_IPC BIT(9)
#define XGMAC_RX_JE BIT(8)
#define XGMAC_RX_WD BIT(7)
#define XGMAC_RX_GPSLCE BIT(6)
#define XGMAC_RX_CST BIT(2)
#define XGMAC_RX_ACS BIT(1)
#define XGMAC_RX_ENABLE BIT(0)
#define XGMAC_PACKET_FILTER 0x0008U
#define XGMAC_FILTER_PCF BIT(7)
#define XGMAC_FILTER_HPF BIT(10)
#define XGMAC_FILTER_PM BIT(4)
#define XGMAC_FILTER_PR BIT(0)
#define XGMAC_TX_FLOW 0x0070U
#define XGMAC_RX_FLOW 0x0090U
#define XGMAC_RXQ_CTRL0 0x00a0U
#define XGMAC_RXQ_CTRL1 0x00a4U
#define XGMAC_RXQ_CTRL2 0x00a8U
#define XGMAC_RXQ_CTRL3 0x00acU
#define XGMAC_INT_STATUS 0x00b0U
#define XGMAC_INT_ENABLE 0x00b4U
#define XGMAC_VERSION 0x0110U
#define XGMAC_HW_FEATURE1 0x0120U
#define XGMAC_MDIO_ADDR 0x0200U
#define XGMAC_MDIO_DATA 0x0204U
#define XGMAC_MDIO_C22P 0x0220U
#define XGMAC_MDIO_BUSY BIT(22)
#define XGMAC_MDIO_SADDR BIT(18)
#define XGMAC_MDIO_WRITE (1U << 16)
#define XGMAC_MDIO_READ (3U << 16)
#define XGMAC_ADDR_HIGH 0x0300U
#define XGMAC_ADDR_LOW 0x0304U
#define XGMAC_ADDR_ENABLE BIT(31)
#define XGMAC_MTL_OPMODE 0x1000U
#define XGMAC_MTL_RXQ_DMA_MAP0 0x1030U
#define XGMAC_MTL_TXQ_OPMODE 0x1100U
#define XGMAC_MTL_TXQ_WEIGHT 0x1118U
#define XGMAC_MTL_RXQ_OPMODE 0x1140U
#define XGMAC_MTL_RXQ_RSF BIT(5)
#define XGMAC_MTL_INT_ENABLE 0x1170U
#define XGMAC_DMA_MODE 0x3000U
#define XGMAC_DMA_SWR BIT(0)
#define XGMAC_DMA_SYSBUS 0x3004U
#define XGMAC_DMA_BLEN_MASK UINT32_C(0xfe)
#define XGMAC_DMA_AAL BIT(12)
#define XGMAC_DMA_EAME BIT(11)
#define XGMAC_DMA_DEBUG0 0x3020U
#define XGMAC_DMA_DEBUG_TX 0x3024U
#define XGMAC_DMA_DEBUG_RX 0x302cU
#define XGMAC_DMA_IDLE_MASK UINT32_C(0xff03)
#define XGMAC_DMA_CHANNEL 0x3100U
#define XGMAC_DMA_PBLX8 BIT(16)
#define XGMAC_DMA_TX_CONTROL 0x3104U
#define XGMAC_DMA_RX_CONTROL 0x3108U
#define XGMAC_DMA_START BIT(0)
#define XGMAC_DMA_TX_BASE_HIGH 0x3110U
#define XGMAC_DMA_TX_BASE_LOW 0x3114U
#define XGMAC_DMA_RX_BASE_HIGH 0x3118U
#define XGMAC_DMA_RX_BASE_LOW 0x311cU
#define XGMAC_DMA_TX_TAIL 0x3124U
#define XGMAC_DMA_RX_TAIL 0x312cU
#define XGMAC_DMA_TX_RING_LEN 0x3130U
#define XGMAC_DMA_RX_RING_LEN 0x3134U
#define XGMAC_DMA_INT_ENABLE 0x3138U
#define XGMAC_DMA_RX_WATCHDOG 0x313cU
#define XGMAC_DMA_RX_WATCHDOG_MASK UINT32_C(0xff)
#define XGMAC_DMA_STATUS 0x3160U
#define XGMAC_DMA_NIS BIT(15)
#define XGMAC_DMA_AIS BIT(14)
#define XGMAC_DMA_FBE BIT(12)
#define XGMAC_DMA_CDE BIT(13)
#define XGMAC_DMA_DDE BIT(9)
#define XGMAC_DMA_RPS BIT(8)
#define XGMAC_DMA_RBU BIT(7)
#define XGMAC_DMA_RI BIT(6)
#define XGMAC_DMA_TBU BIT(2)
#define XGMAC_DMA_TPS BIT(1)
#define XGMAC_DMA_TI BIT(0)
#define XGMAC_DMA_RX_STATUS (XGMAC_DMA_RBU | XGMAC_DMA_RI)
#define XGMAC_DMA_TX_STATUS (XGMAC_DMA_TBU | XGMAC_DMA_TI)
#define XGMAC_DMA_FATAL_STATUS \
	(XGMAC_DMA_FBE | XGMAC_DMA_TPS | XGMAC_DMA_RPS | XGMAC_DMA_DDE | XGMAC_DMA_CDE)
#define XGMAC_DMA_NORMAL_STATUS \
	(XGMAC_DMA_TX_STATUS | XGMAC_DMA_RI)
#define XGMAC_DMA_ABNORMAL_STATUS \
	(XGMAC_DMA_FATAL_STATUS | XGMAC_DMA_RBU)
#define XGMAC_DMA_STATUS_MASK \
	(XGMAC_DMA_NORMAL_STATUS | XGMAC_DMA_ABNORMAL_STATUS | \
	 XGMAC_DMA_NIS | XGMAC_DMA_AIS)
#define XGMAC_DMA_IRQ_MASK \
	(XGMAC_DMA_NIS | XGMAC_DMA_AIS | XGMAC_DMA_RBU | \
	 XGMAC_DMA_RI | XGMAC_DMA_TI)
#define XGMAC_MMIO_SIZE (XGMAC_DMA_STATUS + 4U)
#define XGMAC_TIMEOUT_MS 100U

static inline int dwxgmac_io_error(stmmac_priv *priv)
{
	return __atomic_load_n(&priv->io_error, __ATOMIC_ACQUIRE);
}

int dwxgmac_wait_clear(stmmac_priv *priv, unsigned int reg, uint32_t mask);
int dwxgmac_dma_reset(stmmac_priv *priv);
int dwxgmac_dma_init(stmmac_priv *priv);
int dwxgmac_start(stmmac_priv *priv);
int dwxgmac_quiesce(stmmac_priv *priv);
void dwxgmac_kick_tx(stmmac_priv *priv, dma_addr_t tail);
void dwxgmac_kick_rx(stmmac_priv *priv, dma_addr_t tail);
uint32_t dwxgmac_irq(stmmac_priv *priv, uint32_t causes);
void dwxgmac_rx_irq_enable(stmmac_priv *priv, bool enable);
int dwxgmac_mdio_read(stmmac_priv *priv, int addr, int reg);
int dwxgmac_mdio_write(stmmac_priv *priv, int addr, int reg, uint16_t value);
int dwxgmac_mdio_read_c45(stmmac_priv *priv, int addr, int devad, uint16_t reg);
int dwxgmac_mdio_write_c45(stmmac_priv *priv, int addr, int devad,
			  uint16_t reg, uint16_t value);

#endif
