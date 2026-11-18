/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_CONNECTIONS_SPI_QCOM_GENI_SPI_H
#define KERNEL_DRIVERS_CONNECTIONS_SPI_QCOM_GENI_SPI_H

#define TAG "qcom-geni-spi"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<list.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/connections/spi.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/qcom/geni-se.h>
#include<kernel/soc/qcom/gpi_dma.h>
#include<kernel/core/device-handoff.h>
#include<platform.h>

#define SE_SPI_CPHA             0x224U
#define SE_SPI_LOOPBACK         0x22cU
#define SE_SPI_CPOL             0x230U
#define SE_SPI_DEMUX_OUTPUT_INV 0x24cU
#define SE_SPI_DEMUX_SEL        0x250U
#define SE_SPI_TRANS_CFG        0x25cU
#define SE_SPI_WORD_LEN         0x268U
#define SE_SPI_TX_TRANS_LEN     0x26cU
#define SE_SPI_RX_TRANS_LEN     0x270U
#define SE_SPI_SLAVE_EN         0x2bcU

#define GENI_SPI_CPHA           BIT(0)
#define GENI_SPI_LOOPBACK       BIT(0)
#define GENI_SPI_CPOL           BIT(2)
#define GENI_SPI_CS_TOGGLE      BIT(1)
#define GENI_SPI_WORD_LEN_MASK  GENI_GENMASK(9,0)
#define GENI_SPI_MIN_WORD_LEN   4U
#define GENI_SPI_LENGTH_MASK    GENI_GENMASK(23,0)

#define GENI_SPI_TX_ONLY        1U
#define GENI_SPI_RX_ONLY        2U
#define GENI_SPI_CS_ASSERT      8U
#define GENI_SPI_CS_DEASSERT    9U
#define GENI_SPI_FRAGMENTATION  BIT(2)

#define GENI_SPI_MAX_SPEED      50000000U
#define GENI_SPI_MAX_CS         4U
#define GENI_SPI_TX_WATERMARK   1U
#define GENI_SPI_DMA_MIN        32U
#define GENI_SPI_GPI_MIN_BUFFER 4096U
#define GENI_SPI_POLL_SPINS     4000000U

typedef struct geni_spi{
	device*dev;
	geni_se se;
	spi_controller controller;
	spinlock state_lock;
	completion complete;
	spi_transfer*current;
	dma_chan*tx_channel;
	dma_chan*rx_channel;
	dma_addr_t tx_dma;
	dma_addr_t rx_dma;
	dma_cookie_t tx_cookie;
	dma_cookie_t rx_cookie;
	void*gpi_tx;
	void*gpi_rx;
	size_t gpi_length;
	bool gpi_active;
	device_handoff_participant handoff;
	bool handoff_registered;
	bool handoff_draining;
	unsigned irq;
	irq_type irq_type;
	unsigned tx_fifo_depth;
	unsigned fifo_width_bits;
	unsigned bytes_per_fifo_word;
	unsigned dma_traces;
	unsigned bits_per_word;
	unsigned oversampling;
	unsigned clock_index;
	unsigned clock_divider;
	uint32_t speed_hz;
	uint32_t last_mode;
	uint8_t last_cs;
	size_t tx_remaining;
	size_t rx_remaining;
	geni_se_xfer_mode active_mode;
	int error;
	bool busy;
	bool tx_mapped;
	bool rx_mapped;
	bool tx_dma_done;
	bool rx_dma_done;
	bool resources_on;
	bool irq_claimed;
	bool irq_armed;
	bool gpi_mode;
	bool gpi_se_data;
}geni_spi;

extern uint32_t geni_spi_read(geni_spi*d,unsigned reg);
extern void geni_spi_write(geni_spi*d,unsigned reg,uint32_t value);
extern bool geni_spi_has_property(geni_spi*d,const char*name);
extern int geni_spi_alias_id(of_node*node);
extern size_t geni_spi_word_count(spi_transfer*transfer,unsigned bits);
extern unsigned geni_spi_pack_words(unsigned fifo_width_bits,unsigned bits);
extern bool geni_spi_fragmentation(const spi_transfer*transfer);
extern int geni_spi_clock_config(geni_spi*d,uint32_t speed,unsigned*clock_index,unsigned*clock_divider);
extern int geni_spi_gpi_config(
	geni_spi*d,spi_device*spi,spi_transfer*transfer,unsigned bits,
	unsigned clock_index,unsigned clock_divider,gpi_spi_config*peripheral
);
extern int geni_spi_config_word(geni_spi*d,unsigned bits,uint32_t mode);
extern int geni_spi_prepare_message(spi_controller*controller,spi_message*message);
extern int geni_spi_setup(spi_device*spi);
extern int geni_spi_setup_gpi(geni_spi *d);
extern void geni_spi_fill_tx_locked(geni_spi*d);
extern bool geni_spi_irq_handler(unsigned irq,void*arg);
extern bool geni_spi_can_irq(geni_spi*d);
extern uint64_t geni_spi_timeout_ms(spi_transfer*transfer,uint32_t speed);
extern int geni_spi_wait_poll(geni_spi*d,uint64_t timeout);
extern void geni_spi_abort(geni_spi*d);
extern device*geni_spi_dma_device(geni_spi*d);
extern int geni_spi_gpi_alloc_buffers(geni_spi*d,spi_transfer*transfer);
extern int geni_spi_gpi_free_buffers(geni_spi*d);
extern int geni_spi_gpi_recover(geni_spi*d);
extern void geni_spi_unmap_internal(geni_spi*d,int result);
extern const spi_controller_ops geni_spi_ops;
extern int geni_spi_register_handoff(geni_spi*d);

#endif
