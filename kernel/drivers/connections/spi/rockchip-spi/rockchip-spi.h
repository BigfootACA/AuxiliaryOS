/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_CONNECTIONS_SPI_ROCKCHIP_SPI_H
#define KERNEL_DRIVERS_CONNECTIONS_SPI_ROCKCHIP_SPI_H

#define TAG "rockchip-spi"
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
#include<kernel/connections/pinctrl.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/connections/spi.h>
#include<platform.h>

#define RK_SPI_CTRLR0       0x000U
#define RK_SPI_CTRLR1       0x004U
#define RK_SPI_SSIENR       0x008U
#define RK_SPI_SER          0x00cU
#define RK_SPI_BAUDR        0x010U
#define RK_SPI_TXFTLR       0x014U
#define RK_SPI_RXFTLR       0x018U
#define RK_SPI_TXFLR        0x01cU
#define RK_SPI_RXFLR        0x020U
#define RK_SPI_SR           0x024U
#define RK_SPI_IMR          0x02cU
#define RK_SPI_ISR          0x030U
#define RK_SPI_RISR         0x034U
#define RK_SPI_ICR          0x038U
#define RK_SPI_DMACR        0x03cU
#define RK_SPI_DMATDLR      0x040U
#define RK_SPI_DMARDLR      0x044U
#define RK_SPI_VERSION      0x048U
#define RK_SPI_TXDR         0x400U
#define RK_SPI_RXDR         0x800U

#define RK_SPI_CR0_DFS_4    0U
#define RK_SPI_CR0_DFS_8    1U
#define RK_SPI_CR0_DFS_16   2U
#define RK_SPI_CR0_CPHA     BIT(6)
#define RK_SPI_CR0_CPOL     BIT(7)
#define RK_SPI_CR0_SSD_ONE  BIT(10)
#define RK_SPI_CR0_EM_BIG   BIT(11)
#define RK_SPI_CR0_LSB      BIT(12)
#define RK_SPI_CR0_BHT_8    BIT(13)
#define RK_SPI_CR0_RSD(v)   ((uint32_t)(v)<<14)
#define RK_SPI_CR0_XFM_TR   (0U<<18)
#define RK_SPI_CR0_XFM_TO   (1U<<18)
#define RK_SPI_CR0_XFM_RO   (2U<<18)
#define RK_SPI_CR0_SOI(cs)  BIT(23U+(cs))

#define RK_SPI_SR_BUSY      BIT(0)
#define RK_SPI_SR_TF_FULL   BIT(1)
#define RK_SPI_SR_RF_EMPTY  BIT(3)

#define RK_SPI_INT_TF_EMPTY    BIT(0)
#define RK_SPI_INT_TF_OVERFLOW BIT(1)
#define RK_SPI_INT_RF_UNDERFLOW BIT(2)
#define RK_SPI_INT_RF_OVERFLOW BIT(3)
#define RK_SPI_INT_RF_FULL     BIT(4)
#define RK_SPI_INT_ERRORS (RK_SPI_INT_TF_OVERFLOW|RK_SPI_INT_RF_UNDERFLOW|RK_SPI_INT_RF_OVERFLOW)

#define RK_SPI_ICR_ALL      BIT(0)
#define RK_SPI_BAUD_MIN     2U
#define RK_SPI_BAUD_MAX     65534U
#define RK_SPI_MAX_SPEED    50000000U
#define RK_SPI_MAX_LENGTH   0xffffU
#define RK_SPI_NATIVE_CS    2U
#define RK_SPI_VER2_TYPE1   0x05ec0002U
#define RK_SPI_VER2_TYPE2   0x00110002U
#define RK_SPI_POLL_SPINS   4000000U

typedef struct rk_spi{
	device*dev;
	uint8_t*base;
	clk*spi_clock;
	clk*apb_clock;
	uint32_t input_hz;
	uint32_t fifo_length;
	uint32_t version;
	unsigned sample_delay;
	unsigned irq;
	irq_type irq_type;
	spinlock state_lock;
	completion complete;
	spi_controller controller;
	const uint8_t*tx;
	uint8_t*rx;
	size_t tx_left;
	size_t rx_left;
	uint8_t bytes_per_word;
	int transfer_status;
	bool cs_high_supported;
	bool irq_claimed;
	bool irq_armed;
	bool active;
	bool spi_clock_enabled;
	bool apb_clock_enabled;
}rk_spi;

extern uint32_t rk_spi_read(rk_spi*d,unsigned reg);
extern void rk_spi_write(rk_spi*d,unsigned reg,uint32_t value);
extern void rk_spi_enable(rk_spi*d,bool enable);
extern uint32_t rk_spi_fifo_length(rk_spi*d);
extern bool rk_spi_irq_handler(unsigned irq,void*arg);
extern const spi_controller_ops rk_spi_ops;
extern int rk_spi_alias_id(of_node*node);

#endif
