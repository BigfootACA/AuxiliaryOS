// SPDX-License-Identifier: LGPL-3.0-or-later
/* DWMAC4 read and write-back formats. */
#include "descriptors.h"

static void v4_init_rx(stmmac_desc *desc, dma_addr_t address, bool last,
		       bool interrupt)
{
	(void)last;
	(void)interrupt;
	memzero(desc, sizeof(*desc));
	desc->des0 = htole32((uint32_t)address);
	desc->des1 = htole32((uint32_t)(address >> 32));
	stmmac_desc_publish(&desc->des3, BIT(31) | BIT(30) | BIT(24));
}

static void v4_init_tx(stmmac_desc *desc, dma_addr_t address, bool last)
{
	(void)last;
	memzero(desc, sizeof(*desc));
	desc->des0 = htole32((uint32_t)address);
	desc->des1 = htole32((uint32_t)(address >> 32));
}

static void v4_prepare_tx(stmmac_desc *desc, dma_addr_t address, size_t length,
			  bool last, bool interrupt)
{
	v4_init_tx(desc, address, last);
	desc->des2 = htole32((uint32_t)length | (interrupt ? BIT(31) : 0));
	stmmac_desc_publish(&desc->des3,
			    (uint32_t)length | BIT(29) | BIT(28) | BIT(31));
}

static bool v4_owned(const stmmac_desc *desc)
{
	return stmmac_desc_owned(&desc->des3);
}

static void v4_rx_status(const stmmac_desc *desc,
			 struct stmmac_rx_status *status)
{
	uint32_t value = stmmac_desc_word(&desc->des3);

	status->length = value & 0x7fffU;
	status->flags = value & BIT(28) ? STMMAC_RX_LAST : 0;
	if ((value & BIT(15)) || !(value & BIT(29)))
		status->flags |= STMMAC_RX_ERROR;
	if (value & BIT(30))
		status->flags |= STMMAC_RX_CONTEXT;
}

static bool v4_tx_error(const stmmac_desc *desc)
{
	return !!(stmmac_desc_word(&desc->des3) & BIT(15));
}

const struct stmmac_desc_ops stmmac_v4_desc_ops = {
	.address_bits = 64,
	.rx_buffer_size = STMMAC_BUFFER_SIZE,
	.tx_max_size = 0x3fff,
	.init_rx = v4_init_rx,
	.init_tx = v4_init_tx,
	.prepare_tx = v4_prepare_tx,
	.owned = v4_owned,
	.rx_status = v4_rx_status,
	.tx_error = v4_tx_error,
};
