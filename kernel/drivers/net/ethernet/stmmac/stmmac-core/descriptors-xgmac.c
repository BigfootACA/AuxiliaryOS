// SPDX-License-Identifier: (GPL-2.0 OR MIT)
/* Copyright (c) 2018 Synopsys, Inc. and/or its affiliates. */
/* Adapted from Linux dwxgmac2_descs.c for native single-buffer frames. */
#include "descriptors.h"

static void xgmac_init_rx(stmmac_desc *desc, dma_addr_t address, bool last,
			  bool interrupt)
{
	(void)last;
	memzero(desc, sizeof(*desc));
	desc->des0 = htole32((uint32_t)address);
	desc->des1 = htole32((uint32_t)(address >> 32));
	stmmac_desc_publish(&desc->des3, BIT(31) | (interrupt ? BIT(30) : 0));
}

static void xgmac_init_tx(stmmac_desc *desc, dma_addr_t address, bool last)
{
	(void)last;
	memzero(desc, sizeof(*desc));
	desc->des0 = htole32((uint32_t)address);
	desc->des1 = htole32((uint32_t)(address >> 32));
}

static void xgmac_prepare_tx(stmmac_desc *desc, dma_addr_t address,
			     size_t length, bool last, bool interrupt)
{
	xgmac_init_tx(desc, address, last);
	desc->des2 = htole32((uint32_t)length | (interrupt ? BIT(31) : 0));
	stmmac_desc_publish(&desc->des3,
			    (uint32_t)length | BIT(29) | BIT(28) | BIT(31));
}

static bool xgmac_owned(const stmmac_desc *desc)
{
	return stmmac_desc_owned(&desc->des3);
}

static void xgmac_rx_status(const stmmac_desc *desc,
			    struct stmmac_rx_status *status)
{
	uint32_t value = stmmac_desc_word(&desc->des3);

	status->length = value & 0x3fffU;
	status->flags = value & BIT(28) ? STMMAC_RX_LAST : 0;
	if (value & BIT(15))
		status->flags |= STMMAC_RX_ERROR;
	if (value & BIT(30))
		status->flags |= STMMAC_RX_CONTEXT;
}

static bool xgmac_tx_error(const stmmac_desc *desc)
{
	/* XGMAC completion has no DWMAC4-style descriptor error summary. */
	(void)desc;
	return false;
}

const struct stmmac_desc_ops stmmac_xgmac_desc_ops = {
	.address_bits = 64,
	.rx_buffer_size = STMMAC_BUFFER_SIZE,
	.tx_max_size = 0x3fff,
	.init_rx = xgmac_init_rx,
	.init_tx = xgmac_init_tx,
	.prepare_tx = xgmac_prepare_tx,
	.owned = xgmac_owned,
	.rx_status = xgmac_rx_status,
	.tx_error = xgmac_tx_error,
};
