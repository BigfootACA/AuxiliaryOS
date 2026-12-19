/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_CONNECTIONS_I2C_QCOM_GENI_PRIVATE_H
#define KERNEL_DRIVERS_CONNECTIONS_I2C_QCOM_GENI_PRIVATE_H

#define TAG "qcom-geni-i2c"
#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <libfdt.h>
#include <list.h>
#include <kernel/core/fdt.h>
#include <kernel/core/of.h>
#include <kernel/core/log.h>
#include <kernel/core/irq.h>
#include <kernel/mm/mmio.h>
#include <kernel/mm/memory.h>
#include <kernel/core/spinlock.h>
#include <kernel/task/task.h>
#include <kernel/task/sync.h>
#include <kernel/time/timer.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/core/driver.h>
#include <kernel/soc/clock.h>
#include <kernel/connections/i2c.h>
#include <kernel/soc/dma.h>
#include <kernel/soc/qcom/geni-se.h>
#include <kernel/soc/qcom/gpi_dma.h>
#include <kernel/tty/serial.h>
#include <platform.h>

#define SE_I2C_TX_TRANS_LEN 0x26cU
#define SE_I2C_RX_TRANS_LEN 0x270U
#define SE_I2C_SCL_COUNTERS 0x278U

#define GENI_I2C_WRITE 0x1U
#define GENI_I2C_READ 0x2U
#define GENI_I2C_ADDR_ONLY 0x4U
#define GENI_I2C_STOP_STRETCH BIT(2)
#define GENI_I2C_IGNORE_ADDR_NACK BIT(6)
#define GENI_I2C_SLV_ADDR_MASK GENI_GENMASK(15,9)
#define GENI_I2C_SLV_ADDR_SHIFT 9U
#define GENI_I2C_HIGH_SHIFT 20U
#define GENI_I2C_LOW_SHIFT 10U

#define GENI_I2C_TIMEOUT_MS 1000U
#define GENI_I2C_POLL_SPINS 4000000U
#define GENI_I2C_DMA_MIN 32U
#define GENI_I2C_FIFO_WORD_BYTES 4U
#define GENI_I2C_GP_ERROR_IRQS (M_GP_IRQ_0_EN|M_GP_IRQ_1_EN|M_GP_IRQ_2_EN|M_GP_IRQ_3_EN|M_GP_IRQ_4_EN|M_GP_IRQ_5_EN)

typedef struct geni_i2c_clock{
	uint32_t bus_hz;
	uint16_t divider;
	uint8_t high;
	uint8_t low;
	uint8_t cycle;
}geni_i2c_clock;

typedef struct geni_i2c_desc{
	uint32_t default_bus_hz;
	bool master_hub;
	bool no_internal_dma;
	unsigned fallback_tx_depth;
}geni_i2c_desc;

typedef struct geni_i2c{
	device*dev;
	geni_se se;
	clk*core_clock;
	i2c_adapter adapter;
	spinlock state_lock;
	completion complete;
	const geni_i2c_desc*desc;
	const geni_i2c_clock*timing;
	i2c_msg*current;
	dma_chan*tx_channel;
	dma_chan*rx_channel;
	dma_addr_t dma_address;
	dma_cookie_t tx_cookie;
	dma_cookie_t rx_cookie;
	void*gpi_buffer;
	dma_addr_t gpi_address;
	size_t gpi_length;
	bool gpi_read;
	bool gpi_trace;
	bool gpi_wait_trace;
	bool gpi_diag;
	bool gpi_recovering;
	size_t tx_position;
	size_t rx_position;
	unsigned tx_watermark;
	unsigned irq;
	irq_type irq_type;
	geni_se_xfer_mode active_mode;
	int error;
	bool busy;
	bool dma_mapped;
	bool dma_read;
	bool resources_on;
	bool core_clock_on;
	bool irq_claimed;
	bool irq_armed;
	bool poll_warned;
	bool gpi_mode;
	bool shared;
}geni_i2c;

extern const geni_i2c_desc geni_i2c_standard;
extern const geni_i2c_desc geni_i2c_downstream;
extern const geni_i2c_desc geni_i2c_master_hub;
extern const geni_i2c_desc geni_i2c_downstream_hub;
extern uint32_t geni_i2c_read(geni_i2c*d,unsigned reg);
extern bool geni_i2c_has_property(geni_i2c*d,const char*name);
extern int geni_i2c_alias_id(of_node*node);
extern int geni_i2c_select_timing(geni_i2c*d);
extern int geni_i2c_timing_lookup(uint64_t source,uint32_t bus_hz,const geni_i2c_clock**timing);
extern uint32_t geni_i2c_msg_params(const i2c_msg*msg,bool last);
extern uint32_t geni_i2c_msg_opcode(const i2c_msg*msg);
extern int geni_i2c_status_error(uint32_t status,uint32_t gp_length,bool read);
extern void geni_i2c_program_timing(geni_i2c*d);
extern bool geni_i2c_irq_handler(unsigned irq,void*arg);
extern void geni_i2c_disarm_irq(geni_i2c*d);
extern device*geni_i2c_dma_device(geni_i2c*d);
extern int geni_i2c_probe_check(device*dev);
extern int geni_i2c_gpi_recover(geni_i2c*d);
extern int geni_i2c_gpi_xfer(geni_i2c*d,i2c_msg*msgs,int count,int*done);
extern int geni_i2c_wait_gpi(geni_i2c*d,dma_cookie_t cookie);
extern int geni_i2c_gpi_alloc_buffer(geni_i2c*d,size_t length,bool read);
extern int geni_i2c_fifo_xfer(geni_i2c*d,i2c_msg*msgs,int count,int*done);
extern bool geni_i2c_probe_fifo_requested(device*dev);
extern void geni_i2c_probe_trace(const char*line);

#endif
