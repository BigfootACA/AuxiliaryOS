// SPDX-License-Identifier: GPL-2.0-only
/* Adapted from Linux stmmac_mdio.c, Copyright 2007-2009 STMicroelectronics. */
#include "dwxgmac2.h"

static int dwxgmac_mdio_clock(stmmac_priv *priv, uint32_t *out)
{
	uint64_t rate = priv->plat->csr_clock_rate;
	unsigned int divider;

	if (!rate && priv->clock)
		rate = clk_get_rate(priv->clock);
	if (!rate || rate > 505000000)
		return EINVAL;
	divider = rate > 400000000 ? 5 :
		  rate > 350000000 ? 4 :
		  rate > 300000000 ? 3 :
		  rate > 250000000 ? 2 :
		  rate > 150000000 ? 1 : 0;
	*out = divider << 19;
	return 0;
}

static int dwxgmac_mdio_transfer(stmmac_priv *priv, int addr, int devad,
				 uint16_t reg, bool c45, bool write,
				 uint16_t data)
{
	uint32_t command, ports, address;
	unsigned int version;
	int r;

	if (addr < 0 || addr >= PHY_MAX_ADDR ||
	    (c45 && (devad < 0 || devad >= 32)) || (!c45 && reg >= 32))
		return -EINVAL;
	r = dwxgmac_mdio_clock(priv, &command);
	if (r)
		return -r;
	version = stmmac_read(priv, XGMAC_VERSION) & 0xffU;
	if (!c45 && version < 0x22 && addr > 3)
		return -ENODEV;
	r = dwxgmac_wait_clear(priv, XGMAC_MDIO_DATA, XGMAC_MDIO_BUSY);
	if (r)
		return -r;
	ports = stmmac_read(priv, XGMAC_MDIO_C22P);
	if (c45)
		ports &= ~BIT(addr);
	else
		ports = (version < 0x22 ? ports & ~0xfU : 0) | BIT(addr);
	stmmac_write(priv, XGMAC_MDIO_C22P, ports);
	address = ((uint32_t)addr << 16) | reg;
	if (c45)
		address |= (uint32_t)devad << 21;
	command |= XGMAC_MDIO_BUSY | (write ? XGMAC_MDIO_WRITE : XGMAC_MDIO_READ);
	if (write) {
		command |= data;
		if (!c45)
			command |= XGMAC_MDIO_SADDR;
	}
	stmmac_write(priv, XGMAC_MDIO_ADDR, address);
	stmmac_write(priv, XGMAC_MDIO_DATA, command);
	r = dwxgmac_wait_clear(priv, XGMAC_MDIO_DATA, XGMAC_MDIO_BUSY);
	if (r)
		return -r;
	if (write)
		return 0;
	data = stmmac_read(priv, XGMAC_MDIO_DATA) & 0xffffU;
	return dwxgmac_io_error(priv) ? -dwxgmac_io_error(priv) : data;
}

int dwxgmac_mdio_read(stmmac_priv *priv, int addr, int reg)
{
	if (reg < 0 || reg >= 32)
		return -EINVAL;
	return dwxgmac_mdio_transfer(priv, addr, 0, reg, false, false, 0);
}

int dwxgmac_mdio_write(stmmac_priv *priv, int addr, int reg, uint16_t value)
{
	if (reg < 0 || reg >= 32)
		return -EINVAL;
	return dwxgmac_mdio_transfer(priv, addr, 0, reg, false, true, value);
}

int dwxgmac_mdio_read_c45(stmmac_priv *priv, int addr, int devad, uint16_t reg)
{
	return dwxgmac_mdio_transfer(priv, addr, devad, reg, true, false, 0);
}

int dwxgmac_mdio_write_c45(stmmac_priv *priv, int addr, int devad,
			  uint16_t reg, uint16_t value)
{
	return dwxgmac_mdio_transfer(priv, addr, devad, reg, true, true, value);
}
