/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_CONNECTIONS_SPI_SUN6I_SPI_H
#define KERNEL_DRIVERS_CONNECTIONS_SPI_SUN6I_SPI_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<list.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include<kernel/connections/spi.h>
#include<platform.h>

#define SUN6I_GBL_CTL  0x04
#define SUN6I_TFR_CTL  0x08
#define SUN6I_INT_CTL  0x10
#define SUN6I_INT_STA  0x14
#define SUN6I_FIFO_CTL 0x18
#define SUN6I_FIFO_STA 0x1c
#define SUN6I_CLK_CTL  0x24
#define SUN6I_BURST_CNT 0x30
#define SUN6I_XMIT_CNT  0x34
#define SUN6I_TXDATA    0x200
#define SUN6I_RXDATA    0x300

#define SUN6I_GBL_BUS_ENABLE BIT(0)
#define SUN6I_GBL_MASTER BIT(1)
#define SUN6I_GBL_TP BIT(7)
#define SUN6I_TFR_CPHA BIT(0)
#define SUN6I_TFR_CPOL BIT(1)
#define SUN6I_TFR_CS_SHIFT 4
#define SUN6I_TFR_CS_MASK (3U<<SUN6I_TFR_CS_SHIFT)
#define SUN6I_TFR_CS_MANUAL BIT(6)
#define SUN6I_TFR_CS_LEVEL BIT(7)
#define SUN6I_TFR_DHB BIT(8)
#define SUN6I_TFR_FBS BIT(12)
#define SUN6I_TFR_XCH BIT(31)
#define SUN6I_INT_RF_RDY BIT(0)
#define SUN6I_INT_TF_ERQ BIT(4)
#define SUN6I_INT_RF_OVF BIT(8)
#define SUN6I_INT_TC BIT(12)
#define SUN6I_INT_MASK (SUN6I_INT_RF_RDY|SUN6I_INT_TF_ERQ|SUN6I_INT_RF_OVF|SUN6I_INT_TC)
#define SUN6I_FIFO_RX_TRIG_MASK 0xffU
#define SUN6I_FIFO_TX_TRIG_MASK (0xffU<<16)
#define SUN6I_FIFO_TX_TRIG_SHIFT 16
#define SUN6I_FIFO_RX_RST BIT(15)
#define SUN6I_FIFO_TX_RST BIT(31)
#define SUN6I_CLK_CDR2_MASK 0xffU
#define SUN6I_CLK_CDR1_MASK 0x0fU
#define SUN6I_CLK_CDR1_SHIFT 8U
#define SUN6I_CLK_DRS BIT(12)
#define SUN6I_TFR_SDC BIT(11)
#define SUN6I_TFR_SDM BIT(13)
#define SUN6I_BURST_CTL_CNT 0x38
#define SUN6I_BURST_CTL_STC_MASK 0xffffffU
#define SUN6I_BURST_CTL_DRM BIT(28)
#define SUN6I_BURST_CTL_QUAD BIT(29)
#define SUN6I_FIFO_RX_COUNT(v) ((v)&0xffU)
#define SUN6I_FIFO_TX_COUNT(v) (((v)>>16)&0xffU)
#define SUN6I_SPI_TIMEOUT 1000000U
#define SUN6I_IRQ_TIMEOUT_MS 1000U
#define SUN6I_SPI_MAX_SPEED 100000000U

typedef struct sun6i_spi_cfg{
	unsigned fifo_depth;
	bool has_clk_ctl;
	uint32_t mode_bits;
}sun6i_spi_cfg;

struct sun6i_spi_data{
	device*dev;
	uint8_t*base;
	uint32_t mod_hz;
	const sun6i_spi_cfg*cfg;
	clk*bus_clock;
	clk*mod_clock;
	reset_control*reset;
	spi_controller controller;
	spinlock state_lock;
	uint32_t tfr_ctl;
	completion done;
	const uint8_t*tx;
	uint8_t*rx;
	size_t tx_remaining;
	size_t rx_remaining;
	int transfer_status;
	unsigned irq;
	irq_type irq_type;
	bool irq_claimed;
	bool irq_armed;
	bool active;
	bool bus_clock_enabled;
	bool mod_clock_enabled;
	bool reset_deasserted;
};

extern uint32_t sun6i_read(struct sun6i_spi_data*d,unsigned reg);
extern void sun6i_write(struct sun6i_spi_data*d,unsigned reg,uint32_t value);
extern bool sun6i_spi_irq_handler(unsigned irq,void*arg);
extern const spi_controller_ops sun6i_ops;

#endif
