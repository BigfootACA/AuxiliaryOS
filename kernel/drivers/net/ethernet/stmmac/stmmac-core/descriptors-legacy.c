// SPDX-License-Identifier: LGPL-3.0-or-later
/* Normal DWMAC descriptors; ring control and addresses are 32-bit. */
#include "descriptors.h"

#define LEGACY_RX_SIZE (STMMAC_BUFFER_SIZE - 1)
#define LEGACY_END BIT(25)

static void legacy_init_rx(stmmac_desc *desc, dma_addr_t address, bool last,
			   bool interrupt)
{
	(void)interrupt;
	memzero(desc, sizeof(*desc));
	desc->des1 = htole32(LEGACY_RX_SIZE | (last ? LEGACY_END : 0));
	desc->des2 = htole32((uint32_t)address);
	stmmac_desc_publish(&desc->des0, BIT(31));
}

static void legacy_init_tx(stmmac_desc *desc, dma_addr_t address, bool last)
{
	memzero(desc, sizeof(*desc));
	desc->des1 = htole32(last ? LEGACY_END : 0);
	desc->des2 = htole32((uint32_t)address);
}

static void legacy_prepare_tx(stmmac_desc *desc, dma_addr_t address,
			      size_t length, bool last, bool interrupt)
{
	legacy_init_tx(desc, address, last);
	desc->des1 = htole32((uint32_t)length | BIT(29) | BIT(30) |
			     (interrupt ? BIT(31) : 0) |
			     (last ? LEGACY_END : 0));
	stmmac_desc_publish(&desc->des0, BIT(31));
}

static bool legacy_owned(const stmmac_desc *desc)
{
	return stmmac_desc_owned(&desc->des0);
}

static void legacy_rx_status(const stmmac_desc *desc,
			     struct stmmac_rx_status *status)
{
	uint32_t value = stmmac_desc_word(&desc->des0);

	status->length = (value >> 16) & 0x3fffU;
	status->flags = value & BIT(8) ? STMMAC_RX_LAST : 0;
	if ((value & BIT(15)) || !(value & BIT(9)))
		status->flags |= STMMAC_RX_ERROR;
}

static bool legacy_tx_error(const stmmac_desc *desc)
{
	return !!(stmmac_desc_word(&desc->des0) & BIT(15));
}

const struct stmmac_desc_ops stmmac_legacy_desc_ops = {
	.address_bits = 32,
	.rx_buffer_size = LEGACY_RX_SIZE,
	.tx_max_size = 0x7ff,
	.init_rx = legacy_init_rx,
	.init_tx = legacy_init_tx,
	.prepare_tx = legacy_prepare_tx,
	.owned = legacy_owned,
	.rx_status = legacy_rx_status,
	.tx_error = legacy_tx_error,
};
