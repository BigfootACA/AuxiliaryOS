// SPDX-License-Identifier: (GPL-2.0 OR MIT)
/* Copyright (c) 2018 Synopsys, Inc. and/or its affiliates. */
/* Adapted from Linux dwxgmac2_core.c for a native single-queue MAC. */
#include "dwxgmac2.h"

static int dwxgmac_init(stmmac_priv *priv)
{
	uint32_t value;
	int r = dwxgmac_dma_init(priv);

	if (r)
		return r;
	value = stmmac_read(priv, XGMAC_TX_CONFIG);
	stmmac_write(priv, XGMAC_TX_CONFIG,
		     (value & ~XGMAC_TX_ENABLE) | XGMAC_TX_JD);
	value = stmmac_read(priv, XGMAC_RX_CONFIG);
	/* Common RX accounts for the FCS and provides no checksum offload. */
	value &= ~(XGMAC_RX_GPSL_MASK | XGMAC_RX_CST | XGMAC_RX_ACS |
		   XGMAC_RX_IPC | XGMAC_RX_JE | XGMAC_RX_ENABLE);
	value |= ((ETH_FRAME_LEN + ETH_FCS_LEN) << 16) |
		 XGMAC_RX_GPSLCE | XGMAC_RX_WD;
	stmmac_write(priv, XGMAC_RX_CONFIG, value);
	stmmac_write(priv, XGMAC_INT_ENABLE, 0);
	stmmac_write(priv, XGMAC_TX_FLOW, 0);
	stmmac_write(priv, XGMAC_RX_FLOW, 0);
	stmmac_write(priv, XGMAC_RXQ_CTRL0, 2);
	stmmac_write(priv, XGMAC_RXQ_CTRL1, BIT(15));
	stmmac_write(priv, XGMAC_RXQ_CTRL2, 0xff);
	stmmac_write(priv, XGMAC_RXQ_CTRL3, 0);
	return dwxgmac_io_error(priv);
}

static void dwxgmac_set_mac(stmmac_priv *priv, const uint8_t mac[ETH_ALEN])
{
	uint32_t high = (uint32_t)mac[4] | ((uint32_t)mac[5] << 8);
	uint32_t low = (uint32_t)mac[0] | ((uint32_t)mac[1] << 8) |
		       ((uint32_t)mac[2] << 16) | ((uint32_t)mac[3] << 24);

	/* The low word commits the address filter entry. */
	stmmac_write(priv, XGMAC_ADDR_HIGH, high | XGMAC_ADDR_ENABLE);
	stmmac_write(priv, XGMAC_ADDR_LOW, low);
}

static void dwxgmac_set_filter(stmmac_priv *priv, uint32_t flags)
{
	uint32_t value = XGMAC_FILTER_PCF | XGMAC_FILTER_HPF;

	if (flags & NETDEV_F_PROMISC)
		value |= XGMAC_FILTER_PR;
	if (flags & NETDEV_F_ALLMULTI)
		value |= XGMAC_FILTER_PM;
	stmmac_write(priv, XGMAC_PACKET_FILTER, value);
}

static int dwxgmac_set_link(stmmac_priv *priv, int speed, int duplex)
{
	phy_interface_t interface = priv->phydev ? priv->phydev->interface :
						PHY_INTERFACE_MODE_NA;
	uint32_t encoding, value;

	if (duplex != DUPLEX_FULL)
		goto unsupported;
	switch (speed) {
	case SPEED_10:
	case SPEED_100:
		if ((stmmac_read(priv, XGMAC_VERSION) & 0xffU) < 0x22)
			goto unsupported;
		encoding = speed == SPEED_10 ? 7U : 4U;
		break;
	case SPEED_1000:
		encoding = 3;
		break;
	case SPEED_2500:
		encoding = interface == PHY_INTERFACE_MODE_USXGMII ||
				   interface == PHY_INTERFACE_MODE_XGMII ||
				   interface == PHY_INTERFACE_MODE_10GBASER ?
				   6U : 2U;
		break;
	case SPEED_5000:
		encoding = 5;
		break;
	case SPEED_10000:
		encoding = 0;
		break;
	default:
		goto unsupported;
	}
	value = stmmac_read(priv, XGMAC_TX_CONFIG) & ~XGMAC_TX_SPEED_MASK;
	stmmac_write(priv, XGMAC_TX_CONFIG, value | (encoding << 29));
	return dwxgmac_io_error(priv);
unsupported:
	return ENOTSUP;
}

const stmmac_hw_ops stmmac_dwxgmac2_ops = {
	.rx_tail_next = true,
	.name = "Synopsys XGMAC",
	.descs = &stmmac_xgmac_desc_ops,
	.dma_64bit = true,
	.tail_32bit = true,
	.min_mmio_size = XGMAC_MMIO_SIZE,
	.reset = dwxgmac_dma_reset,
	.init = dwxgmac_init,
	.start_checked = dwxgmac_start,
	.quiesce = dwxgmac_quiesce,
	.kick_tx = dwxgmac_kick_tx,
	.kick_rx = dwxgmac_kick_rx,
	.irq_status_masked = dwxgmac_irq,
	.rx_irq_enable = dwxgmac_rx_irq_enable,
	.set_mac = dwxgmac_set_mac,
	.set_filter = dwxgmac_set_filter,
	.set_link_checked = dwxgmac_set_link,
	.mdio_read = dwxgmac_mdio_read,
	.mdio_write = dwxgmac_mdio_write,
	.mdio_read_c45 = dwxgmac_mdio_read_c45,
	.mdio_write_c45 = dwxgmac_mdio_write_c45,
};
