// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "stmmac-dma"
#include "stmmac-core.h"

int stmmac_dma_encode(stmmac_priv *priv, dma_addr_t address, size_t length,
		      dma_addr_t *out)
{
	dma_addr_t encoded = address;
	uint64_t mask;
	int r;

	if (out)
		*out = 0;
	if (!priv || !priv->hw || !priv->descs || !out || !length ||
	    !priv->dma_mask)
		return EINVAL;
	if (address > priv->dma_mask || length - 1 > priv->dma_mask - address)
		return ERANGE;
	if (priv->encode_dma) {
		r = priv->encode_dma(priv->encode_context, address, length,
				     &encoded);
		if (r)
			return r < 0 ? -r : r;
	}
	mask = priv->hw->dma_64bit && priv->descs->address_bits == 64 ?
		       UINT64_MAX :
		       UINT32_MAX;
	if (encoded > mask || length - 1 > mask - encoded)
		return ERANGE;
	*out = encoded;
	return 0;
}

static int stmmac_encode_ring(stmmac_priv *priv, dma_addr_t dma, size_t length,
			      dma_addr_t *out)
{
	int r = stmmac_dma_encode(priv, dma, length, out);

	if (r)
		return r;
	if ((*out & (sizeof(stmmac_desc) - 1)) ||
	    (priv->hw->tail_32bit && (*out > UINT64_MAX - length ||
				      (*out >> 32) != ((*out + length) >> 32))))
		return ERANGE;
	return 0;
}

int stmmac_alloc_dma(stmmac_priv *priv)
{
	size_t rx_bytes = STMMAC_RX_RING_SIZE * sizeof(stmmac_desc);
	size_t tx_bytes = STMMAC_TX_RING_SIZE * sizeof(stmmac_desc);
	int r;

	if (!priv || !priv->dma_dev || priv->rx_desc || priv->tx_desc ||
	    priv->hw_active)
		return EBUSY;
	/* A stopped full ring must always contain a completion interrupt. */
	if (priv->plat->dma_config &&
	    priv->plat->dma_config->tx_coal_frames > STMMAC_TX_RING_SIZE)
		return EINVAL;
	for (unsigned int i = 0; i < STMMAC_RX_RING_SIZE; i++)
		if (priv->rx_buf[i].cpu)
			return EBUSY;
	for (unsigned int i = 0; i < STMMAC_TX_RING_SIZE; i++)
		if (priv->tx_buf[i].cpu)
			return EBUSY;
	priv->rx_desc =
		dma_alloc_coherent(priv->dma_dev, rx_bytes, &priv->rx_desc_dma);
	if (!priv->rx_desc)
		return ENOMEM;
	priv->rx_desc_coherent =
		dma_coherent_is_cpu_coherent(priv->dma_dev, priv->rx_desc);
	r = stmmac_encode_ring(priv, priv->rx_desc_dma, rx_bytes,
			       &priv->rx_desc_hw);
	if (r)
		return r;
	priv->tx_desc =
		dma_alloc_coherent(priv->dma_dev, tx_bytes, &priv->tx_desc_dma);
	if (!priv->tx_desc)
		return ENOMEM;
	priv->tx_desc_coherent =
		dma_coherent_is_cpu_coherent(priv->dma_dev, priv->tx_desc);
	r = stmmac_encode_ring(priv, priv->tx_desc_dma, tx_bytes,
			       &priv->tx_desc_hw);
	if (r)
		return r;
	for (unsigned int i = 0; i < STMMAC_RX_RING_SIZE + STMMAC_TX_RING_SIZE;
	     i++) {
		stmmac_buffer *buffer =
			i < STMMAC_RX_RING_SIZE ?
				&priv->rx_buf[i] :
				&priv->tx_buf[i - STMMAC_RX_RING_SIZE];

		buffer->cpu = dma_alloc_coherent(
			priv->dma_dev, STMMAC_BUFFER_SIZE, &buffer->dma);
		if (!buffer->cpu)
			return ENOMEM;
		buffer->cpu_coherent =
			dma_coherent_is_cpu_coherent(priv->dma_dev, buffer->cpu);
		r = stmmac_dma_encode(priv, buffer->dma, STMMAC_BUFFER_SIZE,
				      &buffer->hw);
		if (r)
			return r;
		if (i < STMMAC_RX_RING_SIZE && !buffer->cpu_coherent)
			dma_sync_single_for_device(priv->dma_dev, buffer->dma,
						   STMMAC_BUFFER_SIZE, DMA_FROM_DEVICE);
	}
	return 0;
}

int stmmac_free_dma(stmmac_priv *priv)
{
	int r;

	if (!priv || !priv->dma_dev)
		return EINVAL;
	if (priv->hw_active)
		return EBUSY;
	for (unsigned int i = 0; i < STMMAC_TX_RING_SIZE + STMMAC_RX_RING_SIZE;
	     i++) {
		stmmac_buffer *buffer =
			i < STMMAC_TX_RING_SIZE ?
				&priv->tx_buf[i] :
				&priv->rx_buf[i - STMMAC_TX_RING_SIZE];

		if (!buffer->cpu)
			continue;
		r = dma_free_coherent_checked(priv->dma_dev, STMMAC_BUFFER_SIZE,
					      buffer->cpu, buffer->dma);
		if (r)
			return r;
		memzero(buffer, sizeof(*buffer));
	}
	if (priv->tx_desc) {
		r = dma_free_coherent_checked(priv->dma_dev,
					      STMMAC_TX_RING_SIZE *
						      sizeof(stmmac_desc),
					      priv->tx_desc, priv->tx_desc_dma);
		if (r)
			return r;
		priv->tx_desc = NULL;
		priv->tx_desc_coherent = false;
		priv->tx_desc_dma = priv->tx_desc_hw = 0;
	}
	if (priv->rx_desc) {
		r = dma_free_coherent_checked(priv->dma_dev,
					      STMMAC_RX_RING_SIZE *
						      sizeof(stmmac_desc),
					      priv->rx_desc, priv->rx_desc_dma);
		if (r)
			return r;
		priv->rx_desc = NULL;
		priv->rx_desc_coherent = false;
		priv->rx_desc_dma = priv->rx_desc_hw = 0;
	}
	return dma_cleanup_failed_coherent(priv->dma_dev);
}
