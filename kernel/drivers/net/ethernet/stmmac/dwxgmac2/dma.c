// SPDX-License-Identifier: (GPL-2.0 OR MIT)
/* Copyright (c) 2018 Synopsys, Inc. and/or its affiliates. */
/* Adapted from Linux dwxgmac2_dma.c for one native descriptor queue. */
#include "dwxgmac2.h"

int dwxgmac_wait_clear(stmmac_priv *priv, unsigned int reg, uint32_t mask)
{
	uint64_t start = timer_read_milliseconds();

	do {
		uint32_t value = stmmac_read(priv, reg);
		int r = dwxgmac_io_error(priv);

		if (r)
			return r;
		if (!(value & mask))
			return 0;
		cpu_relax();
	} while (timer_read_milliseconds() - start < XGMAC_TIMEOUT_MS);
	return ETIMEDOUT;
}

int dwxgmac_dma_reset(stmmac_priv *priv)
{
	uint32_t value = stmmac_read(priv, XGMAC_DMA_MODE);

	stmmac_write(priv, XGMAC_DMA_MODE, value | XGMAC_DMA_SWR);
	return dwxgmac_wait_clear(priv, XGMAC_DMA_MODE, XGMAC_DMA_SWR);
}

static bool dwxgmac_dma_span(dma_addr_t address, size_t length, uint64_t mask)
{
	return address <= mask && length - 1 <= mask - address;
}

static bool dwxgmac_dma_ring(dma_addr_t address, size_t length, uint64_t mask)
{
	return dwxgmac_dma_span(address, length, mask) &&
	       !(address & (sizeof(stmmac_desc) - 1)) &&
	       address <= UINT64_MAX - length &&
	       (address >> 32) == ((address + length) >> 32);
}

static int dwxgmac_fifo(uint32_t requested, unsigned int exponent,
			uint32_t *size)
{
	uint64_t available = UINT64_C(128) << exponent;

	*size = requested ? requested : MIN(available, UINT64_C(262144));
	if (*size < ETH_FRAME_LEN + ETH_FCS_LEN || *size > 262144 ||
	    *size > available || (*size & 255))
		return EINVAL;
	return 0;
}

int dwxgmac_dma_init(stmmac_priv *priv)
{
	const struct stmmac_dma_config *config = priv->plat->dma_config;
	uint32_t feature = stmmac_read(priv, XGMAC_HW_FEATURE1);
	uint32_t tx_fifo, rx_fifo, pbl = config ? config->pbl : 32;
	uint32_t requests = config ? config->rx_write_requests : 0;
	uint32_t covered = 0;
	uint32_t sysbus = XGMAC_DMA_AAL | XGMAC_DMA_EAME;
	unsigned int width = (feature >> 14) & 3U;
	bool shared_errors = false;
	uint64_t mask;
	int r = dwxgmac_io_error(priv);

	if (r)
		return r;
	if (width == 3)
		return ENODEV;
	mask = (UINT64_C(1) << (width == 0 ? 32 : width == 1 ? 40 : 48)) - 1;
	if (!pbl || pbl > 32 || (pbl & (pbl - 1)) || requests > 3 ||
	    (config && (config->rx_watchdog > XGMAC_DMA_RX_WATCHDOG_MASK ||
			config->rx_coal_frames > STMMAC_RX_RING_SIZE ||
			config->tx_coal_frames > STMMAC_TX_RING_SIZE ||
			(config->rx_coal_frames && !config->rx_watchdog) ||
			config->axi_read_requests > 64 || config->axi_write_requests > 64 ||
			(config->axi_burst_mask & ~XGMAC_DMA_BLEN_MASK))))
		return EINVAL;
	if (config) {
		if (config->axi_read_requests)
			sysbus |= (config->axi_read_requests - 1U) << 16;
		if (config->axi_write_requests)
			sysbus |= (config->axi_write_requests - 1U) << 24;
		sysbus |= config->axi_burst_mask;
	}
	if (!priv->irq_count || priv->irq_count > STMMAC_MAX_IRQS)
		return EINVAL;
	for (unsigned int i = 0; i < priv->irq_count; i++) {
		uint32_t causes = priv->irqs[i].resource.causes;

		covered |= causes;
		if ((causes & (STMMAC_IRQ_EVENT | STMMAC_IRQ_FATAL)) ==
		    (STMMAC_IRQ_EVENT | STMMAC_IRQ_FATAL))
			shared_errors = true;
	}
	if (!(covered & STMMAC_IRQ_FATAL) ||
	    (priv->irq_count > 1 && !shared_errors))
		return EINVAL;
	r = dwxgmac_fifo(config ? config->tx_fifo_size : 0,
			 (feature >> 6) & 31U, &tx_fifo);
	if (r)
		return r;
	r = dwxgmac_fifo(config ? config->rx_fifo_size : 0, feature & 31U,
			 &rx_fifo);
	if (r)
		return r;
	if (!dwxgmac_dma_ring(priv->tx_desc_hw,
			      STMMAC_TX_RING_SIZE * sizeof(stmmac_desc), mask) ||
	    !dwxgmac_dma_ring(priv->rx_desc_hw,
			      STMMAC_RX_RING_SIZE * sizeof(stmmac_desc), mask))
		return ERANGE;
	for (unsigned int i = 0; i < STMMAC_TX_RING_SIZE; i++)
		if (!dwxgmac_dma_span(priv->tx_buf[i].hw, STMMAC_BUFFER_SIZE, mask))
			return ERANGE;
	for (unsigned int i = 0; i < STMMAC_RX_RING_SIZE; i++)
		if (!dwxgmac_dma_span(priv->rx_buf[i].hw, STMMAC_BUFFER_SIZE, mask))
			return ERANGE;

	stmmac_write(priv, XGMAC_DMA_INT_ENABLE, 0);
	stmmac_write(priv, XGMAC_DMA_SYSBUS, sysbus);
	/* Separate completion sources stay asserted until their status is cleared. */
	stmmac_write(priv, XGMAC_DMA_MODE, priv->irq_count > 1 ? BIT(12) : 0);
	stmmac_write(priv, XGMAC_DMA_CHANNEL,
		     config && config->pblx8 ? XGMAC_DMA_PBLX8 : 0);
	stmmac_write(priv, XGMAC_DMA_TX_BASE_HIGH, priv->tx_desc_hw >> 32);
	stmmac_write(priv, XGMAC_DMA_TX_BASE_LOW, (uint32_t)priv->tx_desc_hw);
	stmmac_write(priv, XGMAC_DMA_RX_BASE_HIGH, priv->rx_desc_hw >> 32);
	stmmac_write(priv, XGMAC_DMA_RX_BASE_LOW, (uint32_t)priv->rx_desc_hw);
	stmmac_write(priv, XGMAC_DMA_TX_RING_LEN, STMMAC_TX_RING_SIZE - 1);
	stmmac_write(priv, XGMAC_DMA_RX_RING_LEN,
		     (STMMAC_RX_RING_SIZE - 1) | (requests << 24));
	stmmac_write(priv, XGMAC_DMA_RX_WATCHDOG,
		     config ? config->rx_watchdog : 0);
	stmmac_write(priv, XGMAC_DMA_TX_CONTROL, (pbl << 16) | BIT(4));
	stmmac_write(priv, XGMAC_DMA_RX_CONTROL,
		     (pbl << 16) | (STMMAC_BUFFER_SIZE << 1));
	stmmac_write(priv, XGMAC_MTL_OPMODE, 0);
	stmmac_write(priv, XGMAC_MTL_TXQ_OPMODE,
		     ((tx_fifo / 256 - 1) << 16) | (2U << 2) | BIT(1));
	stmmac_write(priv, XGMAC_MTL_TXQ_WEIGHT, 12);
	stmmac_write(priv, XGMAC_MTL_RXQ_OPMODE,
		     ((rx_fifo / 256 - 1) << 16) | XGMAC_MTL_RXQ_RSF);
	stmmac_write(priv, XGMAC_MTL_RXQ_DMA_MAP0, 0);
	stmmac_write(priv, XGMAC_MTL_INT_ENABLE, 0);
	stmmac_write(priv, XGMAC_DMA_STATUS, XGMAC_DMA_STATUS_MASK);
	dwxgmac_kick_tx(priv, priv->tx_desc_hw);
	dwxgmac_kick_rx(priv, priv->rx_desc_hw +
				      STMMAC_RX_RING_SIZE * sizeof(stmmac_desc));
	return dwxgmac_io_error(priv);
}

int dwxgmac_start(stmmac_priv *priv)
{
	uint32_t tx = stmmac_read(priv, XGMAC_DMA_TX_CONTROL) | XGMAC_DMA_START;
	uint32_t rx = stmmac_read(priv, XGMAC_DMA_RX_CONTROL) | XGMAC_DMA_START;
	uint32_t mac_tx = stmmac_read(priv, XGMAC_TX_CONFIG) | XGMAC_TX_ENABLE;
	uint32_t mac_rx = stmmac_read(priv, XGMAC_RX_CONFIG) | XGMAC_RX_ENABLE;

	stmmac_write(priv, XGMAC_TX_CONFIG, mac_tx);
	stmmac_write(priv, XGMAC_RX_CONFIG, mac_rx);
	stmmac_write(priv, XGMAC_DMA_TX_CONTROL, tx);
	stmmac_write(priv, XGMAC_DMA_RX_CONTROL, rx);
	stmmac_write(priv, XGMAC_DMA_INT_ENABLE, XGMAC_DMA_IRQ_MASK);
	if (stmmac_read(priv, XGMAC_DMA_INT_ENABLE) != XGMAC_DMA_IRQ_MASK ||
	    stmmac_read(priv, XGMAC_DMA_TX_CONTROL) != tx ||
	    stmmac_read(priv, XGMAC_DMA_RX_CONTROL) != rx ||
	    stmmac_read(priv, XGMAC_TX_CONFIG) != mac_tx ||
	    stmmac_read(priv, XGMAC_RX_CONFIG) != mac_rx)
		return dwxgmac_io_error(priv) ? dwxgmac_io_error(priv) : EIO;
	return dwxgmac_io_error(priv);
}

int dwxgmac_quiesce(stmmac_priv *priv)
{
	uint64_t start;
	uint32_t value;
	int r;

	r = dwxgmac_wait_clear(priv, XGMAC_DMA_MODE, XGMAC_DMA_SWR);
	if (r)
		return r;
	stmmac_write(priv, XGMAC_DMA_INT_ENABLE, 0);
	stmmac_write(priv, XGMAC_INT_ENABLE, 0);
	stmmac_write(priv, XGMAC_MTL_INT_ENABLE, 0);
	value = stmmac_read(priv, XGMAC_DMA_TX_CONTROL);
	stmmac_write(priv, XGMAC_DMA_TX_CONTROL, value & ~XGMAC_DMA_START);
	value = stmmac_read(priv, XGMAC_DMA_RX_CONTROL);
	stmmac_write(priv, XGMAC_DMA_RX_CONTROL, value & ~XGMAC_DMA_START);
	value = stmmac_read(priv, XGMAC_TX_CONFIG);
	stmmac_write(priv, XGMAC_TX_CONFIG, value & ~XGMAC_TX_ENABLE);
	value = stmmac_read(priv, XGMAC_RX_CONFIG);
	stmmac_write(priv, XGMAC_RX_CONFIG, value & ~XGMAC_RX_ENABLE);
	r = dwxgmac_io_error(priv);
	if (r)
		return r;
	if (stmmac_read(priv, XGMAC_DMA_INT_ENABLE) ||
	    (stmmac_read(priv, XGMAC_DMA_TX_CONTROL) & XGMAC_DMA_START) ||
	    (stmmac_read(priv, XGMAC_DMA_RX_CONTROL) & XGMAC_DMA_START) ||
	    (stmmac_read(priv, XGMAC_TX_CONFIG) & XGMAC_TX_ENABLE) ||
	    (stmmac_read(priv, XGMAC_RX_CONFIG) & XGMAC_RX_ENABLE))
		return dwxgmac_io_error(priv) ? dwxgmac_io_error(priv) : EIO;
	start = timer_read_milliseconds();
	do {
		uint32_t state = stmmac_read(priv, XGMAC_DMA_DEBUG0);
		uint32_t tx = stmmac_read(priv, XGMAC_DMA_DEBUG_TX);
		uint32_t rx = stmmac_read(priv, XGMAC_DMA_DEBUG_RX);

		r = dwxgmac_io_error(priv);
		if (r)
			return r;
		/* STOP, inactive descriptor FSMs and an idle AXI master are required. */
		if (!(state & XGMAC_DMA_IDLE_MASK) && !((tx | rx) & BIT(0))) {
			stmmac_write(priv, XGMAC_DMA_STATUS, XGMAC_DMA_STATUS_MASK);
			return dwxgmac_io_error(priv);
		}
		cpu_relax();
	} while (timer_read_milliseconds() - start < XGMAC_TIMEOUT_MS);
	return ETIMEDOUT;
}

void dwxgmac_kick_tx(stmmac_priv *priv, dma_addr_t tail)
{
	stmmac_write(priv, XGMAC_DMA_TX_TAIL, (uint32_t)tail);
}

void dwxgmac_kick_rx(stmmac_priv *priv, dma_addr_t tail)
{
	stmmac_write(priv, XGMAC_DMA_RX_TAIL, (uint32_t)tail);
}

void dwxgmac_rx_irq_enable(stmmac_priv *priv, bool enable)
{
	uint32_t value = stmmac_read(priv, XGMAC_DMA_INT_ENABLE);
	uint32_t mask = XGMAC_DMA_RI | XGMAC_DMA_RBU;

	stmmac_write(priv, XGMAC_DMA_INT_ENABLE,
		     enable ? value | mask : value & ~mask);
}

uint32_t dwxgmac_irq(stmmac_priv *priv, uint32_t causes)
{
	uint32_t mask = 0, allowed = 0, raw, status, enabled, result = 0;
	uint32_t ack, foreign;

	if (causes & STMMAC_IRQ_RX)
		mask |= XGMAC_DMA_RX_STATUS;
	if (causes & STMMAC_IRQ_TX)
		mask |= XGMAC_DMA_TX_STATUS;
	if (causes & STMMAC_IRQ_FATAL)
		mask |= XGMAC_DMA_FATAL_STATUS;
	/* Buffer-unavailable events remain on the shared IRQ in split mode. */
	if (causes & STMMAC_IRQ_EVENT)
		mask |= XGMAC_DMA_RBU | XGMAC_DMA_TBU;
	if (!mask)
		return 0;
	/* MAC status also contains read-to-clear events outside the DMA channel. */
	if (causes & STMMAC_IRQ_EVENT)
		(void)stmmac_read(priv, XGMAC_INT_STATUS);
	enabled = stmmac_read(priv, XGMAC_DMA_INT_ENABLE);
	if (enabled & XGMAC_DMA_NIS)
		allowed |= enabled & XGMAC_DMA_NORMAL_STATUS;
	if (enabled & XGMAC_DMA_AIS)
		allowed |= XGMAC_DMA_FATAL_STATUS | (enabled & XGMAC_DMA_RBU);
	mask &= allowed;
	raw = stmmac_read(priv, XGMAC_DMA_STATUS);
	status = raw & mask;
	if (dwxgmac_io_error(priv))
		return 0;
	if (status & XGMAC_DMA_RX_STATUS)
		result |= STMMAC_IRQ_RX;
	if (status & XGMAC_DMA_TX_STATUS)
		result |= STMMAC_IRQ_TX;
	if (status & XGMAC_DMA_FATAL_STATUS)
		result |= STMMAC_IRQ_FATAL;
	ack = status;
	foreign = raw & allowed & ~mask;

	if (((status & XGMAC_DMA_NORMAL_STATUS) || (causes & STMMAC_IRQ_EVENT)) &&
	    !(foreign & XGMAC_DMA_NORMAL_STATUS))
		ack |= raw & enabled & XGMAC_DMA_NIS;
	if (((status & XGMAC_DMA_ABNORMAL_STATUS) || (causes & STMMAC_IRQ_EVENT)) &&
	    !(foreign & XGMAC_DMA_ABNORMAL_STATUS))
		ack |= raw & enabled & XGMAC_DMA_AIS;
	if (ack)
		stmmac_write(priv, XGMAC_DMA_STATUS, ack);
	return result;
}
