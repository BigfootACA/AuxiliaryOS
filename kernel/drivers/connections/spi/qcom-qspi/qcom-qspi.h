/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_CONNECTIONS_SPI_QCOM_QSPI_H
#define KERNEL_DRIVERS_CONNECTIONS_SPI_QCOM_QSPI_H

#define TAG "qcom-qspi"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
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
#include<kernel/soc/interconnect.h>
#include<kernel/soc/dma.h>
#include<kernel/connections/spi.h>
#include<platform.h>

#define QSPI_NUM_CS                  2U
#define QSPI_BYTES_PER_WORD          4U
#define QSPI_MAX_SPEED_HZ            300000000U
#define QSPI_MAX_REQUEST             0xffffU
#define QSPI_DMA_THRESHOLD           64U
#define QSPI_DMA_ALIGNMENT           32U
#define QSPI_POLL_SPINS              4000000U

#define QSPI_MSTR_CONFIG             0x0000U
#define QSPI_FULL_CYCLE_MODE         BIT(3)
#define QSPI_FB_CLK_EN               BIT(4)
#define QSPI_PIN_HOLDN               BIT(6)
#define QSPI_PIN_WPN                 BIT(7)
#define QSPI_DMA_ENABLE              BIT(8)
#define QSPI_MODE_MASK               0x00000c00U
#define QSPI_MODE_SHIFT              10U
#define QSPI_CHIP_SELECT_NUM         BIT(12)
#define QSPI_SBL_EN                  BIT(13)
#define QSPI_TX_DATA_DELAY_MASK      0x000c0000U
#define QSPI_TX_DATA_DELAY_SHIFT     18U
#define QSPI_TX_DATA_OE_DELAY_MASK   0x03000000U
#define QSPI_TX_DATA_OE_DELAY_SHIFT  24U

#define QSPI_MSTR_INT_EN             0x000cU
#define QSPI_MSTR_INT_STATUS         0x0010U
#define QSPI_RESP_FIFO_UNDERRUN      BIT(0)
#define QSPI_RESP_FIFO_RDY           BIT(2)
#define QSPI_HRESP_FROM_NOC_ERR      BIT(3)
#define QSPI_WR_FIFO_EMPTY           BIT(9)
#define QSPI_WR_FIFO_FULL            BIT(10)
#define QSPI_WR_FIFO_OVERRUN         BIT(11)
#define QSPI_TRANSACTION_DONE        BIT(16)
#define QSPI_DMA_CHAIN_DONE          BIT(31)
#define QSPI_ERROR_IRQS (QSPI_RESP_FIFO_UNDERRUN|QSPI_HRESP_FROM_NOC_ERR|QSPI_WR_FIFO_OVERRUN)
#define QSPI_ALL_IRQS (QSPI_ERROR_IRQS|QSPI_RESP_FIFO_RDY|QSPI_WR_FIFO_EMPTY|QSPI_WR_FIFO_FULL|QSPI_TRANSACTION_DONE|QSPI_DMA_CHAIN_DONE)

#define QSPI_PIO_XFER_CTRL           0x0014U
#define QSPI_REQUEST_COUNT_MASK      0x0000ffffU
#define QSPI_PIO_XFER_CFG            0x0018U
#define QSPI_TRANSFER_DIRECTION      BIT(0)
#define QSPI_MULTI_IO_MODE_MASK      0x0000000eU
#define QSPI_MULTI_IO_MODE_SHIFT     1U
#define QSPI_TRANSFER_FRAGMENT       BIT(8)
#define QSPI_SDR_1BIT                1U
#define QSPI_SDR_2BIT                2U
#define QSPI_SDR_4BIT                3U

#define QSPI_PIO_XFER_STATUS         0x001cU
#define QSPI_WR_FIFO_BYTES_SHIFT     16U
#define QSPI_PIO_DATAOUT_1B          0x0020U
#define QSPI_PIO_DATAOUT_4B          0x0024U
#define QSPI_RD_FIFO_STATUS          0x002cU
#define QSPI_FIFO_READY              BIT(0)
#define QSPI_WR_COUNTS_MASK          0x000007f0U
#define QSPI_WR_COUNTS_SHIFT         4U
#define QSPI_NEXT_DMA_DESC_ADDR      0x0040U
#define QSPI_RD_FIFO                 0x0050U
#define QSPI_REQUIRED_SIZE           0x0098U

typedef struct qspi_dma_desc{
	uint32_t data_address;
	uint32_t next_descriptor;
	uint32_t control;
}qspi_dma_desc;

typedef struct qcom_qspi{
	device*dev;
	uint8_t*base;
	clk*iface_clock;
	clk*core_clock;
	icc_path*config_path;
	icc_path*memory_path;
	spi_controller controller;
	spinlock state_lock;
	completion complete;
	qspi_dma_desc*dma_desc;
	dma_addr_t dma_desc_address;
	const uint8_t*tx;
	uint8_t*rx;
	size_t remaining;
	uint32_t speed_hz;
	unsigned irq;
	irq_type irq_type;
	int transfer_status;
	bool write;
	bool active;
	bool dma_active;
	bool iface_enabled;
	bool core_enabled;
	bool irq_claimed;
	bool irq_armed;
	bool dma_available;
}qcom_qspi;

extern void qspi_write(qcom_qspi*qspi,unsigned offset,uint32_t value);
extern unsigned qspi_buswidth_mode(unsigned width);
extern int qspi_alias_id(of_node*node);
extern int qspi_vote_path(icc_path*path,uint32_t bandwidth);
extern int qspi_config_message(qcom_qspi*qspi,spi_device*spi);
extern bool qspi_irq_handler(unsigned irq,void*arg);
extern int qspi_transfer_chunk(qcom_qspi*qspi,const void*tx,void*rx,size_t length,unsigned width,uint32_t speed,bool last);
extern const spi_controller_ops qspi_ops;

#endif
