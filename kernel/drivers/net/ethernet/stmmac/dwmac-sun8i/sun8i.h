/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_NET_ETHERNET_STMMAC_DWMAC_SUN8I_H
#define _KERNEL_DRIVERS_NET_ETHERNET_STMMAC_DWMAC_SUN8I_H

#include<defines.h>
#include<stdbool.h>
#include<kernel/power/regulator.h>
#include"../stmmac.h"

#define EMAC_BASIC_CTL0       0x00
#define EMAC_BASIC_CTL1       0x04
#define EMAC_INT_STA          0x08
#define EMAC_INT_EN           0x0c
#define EMAC_TX_CTL0          0x10
#define EMAC_TX_CTL1          0x14
#define EMAC_TX_FLOW_CTL      0x1c
#define EMAC_TX_DESC_LIST     0x20
#define EMAC_RX_CTL0          0x24
#define EMAC_RX_CTL1          0x28
#define EMAC_RX_DESC_LIST     0x34
#define EMAC_RX_FRM_FLT       0x38
#define EMAC_MDIO_CMD         0x48
#define EMAC_MDIO_DATA        0x4c
#define EMAC_MACADDR_HI(n)    (0x50+(n)*8)
#define EMAC_MACADDR_LO(n)    (0x54+(n)*8)

#define EMAC_CTL1_RESET       BIT(0)
#define EMAC_CTL1_BURST8      (8U<<24)
#define EMAC_DUPLEX_FULL      BIT(0)
#define EMAC_SPEED_MASK       (3U<<2)
#define EMAC_SPEED_100        (3U<<2)
#define EMAC_SPEED_10         (2U<<2)
#define EMAC_FRM_FLT_RXALL    BIT(0)
#define EMAC_FRM_FLT_CTL      BIT(13)
#define EMAC_FRM_FLT_MULTI    BIT(16)
#define EMAC_RX_MD            BIT(1)
#define EMAC_RX_DMA_EN        BIT(30)
#define EMAC_RX_DMA_START     BIT(31)
#define EMAC_TX_MD            BIT(1)
#define EMAC_TX_NEXT_FRM      BIT(2)
#define EMAC_TX_DMA_EN        BIT(30)
#define EMAC_TX_DMA_START     BIT(31)
#define EMAC_RX_ENABLE        BIT(31)
#define EMAC_RX_DO_CRC        BIT(27)
#define EMAC_TX_ENABLE        BIT(31)
#define EMAC_TX_INT           BIT(0)
#define EMAC_TX_DMA_STOP      BIT(1)
#define EMAC_TX_BUF_UA        BIT(2)
#define EMAC_TX_TIMEOUT       BIT(3)
#define EMAC_TX_UNDERFLOW     BIT(4)
#define EMAC_RX_INT           BIT(8)
#define EMAC_RX_BUF_UA        BIT(9)
#define EMAC_RX_DMA_STOP      BIT(10)
#define EMAC_RX_TIMEOUT       BIT(11)
#define EMAC_RX_OVERFLOW      BIT(12)
#define EMAC_RGMII_STA        BIT(16)
#define EMAC_INT_MASK (EMAC_TX_INT|EMAC_TX_DMA_STOP|EMAC_TX_BUF_UA|\
	EMAC_TX_TIMEOUT|EMAC_TX_UNDERFLOW|EMAC_RX_INT|EMAC_RX_BUF_UA|\
	EMAC_RX_DMA_STOP|EMAC_RX_TIMEOUT|EMAC_RX_OVERFLOW|EMAC_RGMII_STA)

#define H3_EPHY_ADDR_SHIFT    20
#define H3_EPHY_CLK_SEL       BIT(18)
#define H3_EPHY_LED_POL       BIT(17)
#define H3_EPHY_SHUTDOWN      BIT(16)
#define H3_EPHY_SELECT        BIT(15)
#define SYSCON_RMII_EN        BIT(13)
#define SYSCON_ETXDC_SHIFT    10
#define SYSCON_ERXDC_SHIFT    5
#define SYSCON_EPIT           BIT(2)
#define SYSCON_ETCS_MASK      3U
#define SYSCON_ETCS_EXT_GMII  1U
#define SYSCON_ETCS_INT_GMII  2U

#define SUN8I_MDIO_BUSY       BIT(0)
#define SUN8I_MDIO_WRITE      BIT(1)

typedef struct sun8i_variant{
	unsigned syscon_reg;
	unsigned rx_delay_max;
	unsigned tx_delay_max;
	bool internal_phy;
	bool mii;
	bool rmii;
	bool rgmii;
}sun8i_variant;

typedef struct sun8i_glue{
	const sun8i_variant*variant;
	uint8_t*syscon;
	uint32_t syscon_saved;
	clk*ephy_clock;
	reset_control*ephy_reset;
	regulator*phy_supply;
	device phy_consumer;
	uintn_t syscon_mapping;
	size_t syscon_mapping_size;
	bool internal_phy;
	bool supply_enabled;
}sun8i_glue;

extern const sun8i_variant sun8i_h3;
extern const sun8i_variant sun8i_v3s;
extern const sun8i_variant sun8i_a83t;
extern const sun8i_variant sun8i_r40;
extern const sun8i_variant sun50i_a64;
extern const sun8i_variant sun50i_h6;
extern const sun8i_variant sun50i_h616_emac1;
extern const stmmac_hw_ops stmmac_sun8i_ops;
extern int sun8i_setup(stmmac_priv*priv);
extern int sun8i_teardown(stmmac_priv*priv);
extern void sun8i_cleanup(stmmac_priv*priv);

#endif
