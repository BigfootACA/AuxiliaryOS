/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_CONNECTIONS_SPI_QCOM_QUP_QUP_SPI_H
#define KERNEL_DRIVERS_CONNECTIONS_SPI_QCOM_QUP_QUP_SPI_H

#define TAG "qcom-qup-spi"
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
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task-api.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/interconnect.h>
#include<kernel/soc/qcom/qup.h>
#include<kernel/connections/spi.h>
#include<kernel/connections/pinctrl.h>
#include<platform.h>

#define QUP_SPI_CONFIG                 0x300U
#define QUP_SPI_IO_CONTROL             0x304U
#define QUP_SPI_ERROR_FLAGS            0x308U
#define QUP_SPI_ERROR_FLAGS_EN         0x30cU
#define QUP_SPI_OUTPUT_FIFO            0x110U
#define QUP_SPI_INPUT_FIFO             0x218U

#define QUP_SPI_CONFIG_SPI_MODE        (1U<<8)
#define QUP_SPI_CONFIG_INPUT_FIRST     BIT(9)
#define QUP_SPI_CONFIG_HS_MODE         BIT(10)
#define QUP_SPI_CONFIG_LOOPBACK        BIT(8)
#define QUP_SPI_CONFIG_NO_INPUT        BIT(7)
#define QUP_SPI_CONFIG_NO_OUTPUT       BIT(6)
#define QUP_SPI_CONFIG_N_MASK          0x1fU

#define QUP_SPI_IO_FORCE_CS            BIT(11)
#define QUP_SPI_IO_CLK_IDLE_HIGH       BIT(10)
#define QUP_SPI_IO_MX_CS_MODE          BIT(8)
#define QUP_SPI_IO_CS_N_POLARITY_0     BIT(4)
#define QUP_SPI_IO_CS_SELECT(x)        (((x)&3U)<<2)
#define QUP_SPI_IO_CS_SELECT_MASK      0x0cU
#define QUP_SPI_IO_TRISTATE_CS         BIT(1)
#define QUP_SPI_IO_NO_TRI_STATE        BIT(0)

#define QUP_SPI_ERROR_CLK_UNDER_RUN    BIT(0)
#define QUP_SPI_ERROR_CLK_OVER_RUN     BIT(1)
#define QUP_SPI_ERROR_MASK             0x3U

#define QUP_SPI_ERROR_OUTPUT_OVER_RUN  BIT(5)
#define QUP_SPI_ERROR_INPUT_UNDER_RUN  BIT(4)
#define QUP_SPI_ERROR_OUTPUT_UNDER_RUN BIT(3)
#define QUP_SPI_ERROR_INPUT_OVER_RUN   BIT(2)
#define QUP_SPI_QUP_ERROR_MASK         0x3cU

#define QUP_SPI_OP_IN_SERVICE          BIT(9)
#define QUP_SPI_OP_OUT_SERVICE         BIT(8)
#define QUP_SPI_OP_IN_FIFO_FULL        BIT(7)
#define QUP_SPI_OP_OUT_FIFO_FULL       BIT(6)
#define QUP_SPI_OP_IN_FIFO_NOT_EMPTY   BIT(5)
#define QUP_SPI_OP_OUT_FIFO_NOT_EMPTY  BIT(4)
#define QUP_SPI_OP_MAX_INPUT_DONE      BIT(11)
#define QUP_SPI_OP_MAX_OUTPUT_DONE     BIT(10)
#define QUP_SPI_OP_IN_BLOCK_READ_REQ   BIT(13)
#define QUP_SPI_OP_OUT_BLOCK_WRITE_REQ BIT(12)

#define QUP_SPI_MODE_FIFO              0U
#define QUP_SPI_MODE_BLOCK             1U
#define QUP_SPI_MODE_BAM               3U
#define QUP_SPI_MODE_MASK              (3U<<10)
#define QUP_SPI_INPUT_MODE_MASK        (3U<<12)
#define QUP_SPI_MODE_SHIFT_OUTPUT      10U
#define QUP_SPI_MODE_SHIFT_INPUT       12U
#define QUP_SPI_UNPACK_EN              BIT(14)
#define QUP_SPI_PACK_EN                BIT(15)

#define QUP_SPI_MAX_RATE               50000000U
#define QUP_SPI_HS_MIN_RATE            26000000U
#define QUP_SPI_MAX_CS                 4U
#define QUP_SPI_MAX_XFER               (65536U-64U)
#define QUP_SPI_MIN_BPW                4U
#define QUP_SPI_MAX_BPW                32U
#define QUP_SPI_DEFAULT_TIMEOUT_MS     2000U
#define QUP_SPI_POLL_SPINS             4000000U
#define QUP_SPI_DMA_ALIGNMENT          4U
#define QUP_SPI_BAM_IRQ_MASK           (QUP_SPI_OP_IN_SERVICE|\
	QUP_SPI_OP_OUT_SERVICE)

typedef struct qup_spi qup_spi;
typedef struct qup_spi_dma_wait qup_spi_dma_wait;

typedef struct qup_spi_io{
	uint32_t(*read)(qup_spi*d,unsigned reg);
	void(*write)(qup_spi*d,unsigned reg,uint32_t value);
	int(*set_state)(qup_spi*d,uint32_t state,uint64_t deadline_ms);
	int(*reset)(qup_spi*d,uint64_t deadline_ms);
}qup_spi_io;

typedef struct qup_spi_dma_buf{
	void*cpu;
	size_t len;
	dma_direction dir;
	dma_addr_t addr;
	bool mapped;
}qup_spi_dma_buf;

typedef struct qup_spi_dma_plan{
	qup_spi_dma_buf tx;
	qup_spi_dma_buf rx;
	dma_sg tx_sg;
	dma_sg rx_sg;
}qup_spi_dma_plan;

typedef struct qup_spi_dma_ops{
	dma_addr_t(*map)(qup_spi*d,void*cpu,size_t len,dma_direction dir);
	void(*unmap)(qup_spi*d,dma_addr_t addr,size_t len,dma_direction dir);
	dma_async_tx_descriptor*(*prep)(
		qup_spi*d,dma_chan*chan,const dma_sg*sg,unsigned count,
		dma_transfer_direction direction,unsigned flags
	);
	dma_cookie_t(*submit)(qup_spi*d,dma_async_tx_descriptor*desc);
	void(*issue)(qup_spi*d,dma_chan*chan);
	int(*terminate)(qup_spi*d,dma_chan*chan);
	int(*config)(qup_spi*d,dma_chan*chan,const dma_slave_config*config);
	int(*free_desc)(qup_spi*d,dma_async_tx_descriptor*desc);
}qup_spi_dma_ops;

struct qup_spi_dma_wait{
	qup_spi*d;
	qup_spi_dma_wait*next;
	completion complete;
	unsigned expected;
	unsigned done;
	bool active;
};

struct qup_spi{
	device*dev;
	qup_device qup;
	const qup_spi_io*io;
	void*io_data;
	const qup_spi_dma_ops*dma_ops;
	void*dma_data;
	dma_chan*tx_channel;
	dma_chan*rx_channel;
	qup_spi_dma_wait*dma_wait;
	qup_spi_dma_wait*dma_stale;
	spi_controller controller;
	spi_device*spi;
	spinlock state_lock;
	unsigned irq;
	irq_type irq_type;
	unsigned out_block;
	unsigned in_block;
	unsigned out_fifo;
	unsigned in_fifo;
	unsigned w_size;
	unsigned bits_per_word;
	unsigned n_words;
	unsigned tx_bytes;
	unsigned rx_bytes;
	unsigned tx_expected;
	unsigned rx_expected;
	uint32_t speed_hz;
	uint32_t timeout_ms;
	uint32_t mode;
	uint32_t io_control;
	const uint8_t*tx_buf;
	uint8_t*rx_buf;
	int error;
	bool fifo_mode;
	bool dma_enabled;
	bool use_dma;
	bool busy;
	bool done;
	bool irq_claimed;
	bool irq_armed;
};

extern const qup_spi_io qup_spi_mmio_io;
extern uint32_t qup_spi_read(qup_spi*d,unsigned reg);
extern void qup_spi_write(qup_spi*d,unsigned reg,uint32_t value);
extern unsigned qup_spi_word_size(unsigned bits);
extern unsigned qup_spi_word_count(size_t length,unsigned bits);
extern int qup_spi_select_mode(qup_spi*d,size_t length,unsigned bits);
extern int qup_spi_select_transfer_mode(
	qup_spi*d,size_t length,unsigned bits);
extern int qup_spi_apply_speed(qup_spi*d,uint32_t speed);
extern int qup_spi_configure(qup_spi*d,spi_device*spi);
extern int qup_spi_transfer_one(
	spi_controller*controller,spi_device*spi,spi_transfer*transfer);
extern int qup_spi_setup(spi_device*spi);
extern int qup_spi_prepare_message(spi_controller*ctlr,spi_message*message);
extern void qup_spi_set_cs(spi_device*spi,bool active);
extern bool qup_spi_irq_handler(unsigned irq,void*arg);
extern int qup_spi_probe(device*dev);
extern int qup_spi_remove(device*dev);
extern int qup_spi_bam_init(qup_spi*d);
extern void qup_spi_bam_release(qup_spi*d);
extern int qup_spi_bam_configure(qup_spi*d);
extern bool qup_spi_bam_should_use(qup_spi*d,size_t length,unsigned bits);
extern int qup_spi_dma_map(
	qup_spi*d,void*tx,void*rx,size_t length,qup_spi_dma_plan*plan);
extern void qup_spi_dma_plan_free(qup_spi*d,qup_spi_dma_plan*plan);
extern int qup_spi_dma_xfer(
	qup_spi*d,qup_spi_dma_plan*plan,uint64_t deadline);

#endif
