/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Qualcomm GPI DMA peripheral configuration shared with QUP clients.
 */

#ifndef _KERNEL_QCOM_GPI_DMA_H
#define _KERNEL_QCOM_GPI_DMA_H
#include<stdint.h>
#include<stdbool.h>
#ifdef __cplusplus
extern "C"{
#endif

#define QCOM_GPI_SPI  1U
#define QCOM_GPI_UART 2U
#define QCOM_GPI_I2C  3U

typedef enum spi_transfer_cmd{
	SPI_TX=1,
	SPI_RX,
	SPI_DUPLEX,
}spi_transfer_cmd;

typedef struct gpi_spi_config{
	uint8_t set_config;
	uint8_t loopback_en;
	uint8_t clock_pol_high;
	uint8_t data_pol_high;
	uint8_t pack_en;
	uint8_t word_len;
	uint8_t fragmentation;
	uint8_t cs;
	uint32_t clk_div;
	uint32_t clk_src;
	spi_transfer_cmd cmd;
	uint32_t rx_len;
}gpi_spi_config;

typedef enum i2c_op{
	I2C_WRITE=1,
	I2C_READ,
}i2c_op;

typedef struct gpi_i2c_config{
	uint8_t set_config;
	uint8_t pack_enable;
	uint8_t cycle_count;
	uint8_t high_count;
	uint8_t low_count;
	uint8_t addr;
	uint8_t stretch;
	uint16_t clk_div;
	uint32_t rx_len;
	i2c_op op;
	bool multi_msg;
	/* Bracket a transfer on an engine another execution environment drives too. */
	bool lock_bus;
	bool unlock_bus;
}gpi_i2c_config;

struct dma_chan;
struct dma_async_tx_descriptor;
extern bool qcom_gpi_channels_paired(struct dma_chan*tx,struct dma_chan*rx);
extern int qcom_gpi_probe_arm(struct dma_chan*chan);
extern struct dma_async_tx_descriptor*qcom_gpi_probe_prep_nop(struct dma_chan*chan);
/* Caller holds the adapter bus lock and owns an unshared SE. */
extern struct dma_async_tx_descriptor*qcom_gpi_probe_prep_i2c(struct dma_chan*chan,const gpi_i2c_config*config,bool go);
extern unsigned qcom_gpi_probe_doorbell(struct dma_chan*chan);
extern int qcom_gpi_probe_snapshot(struct dma_chan*chan,const char*phase);

#ifdef __cplusplus
}
#endif
#endif
