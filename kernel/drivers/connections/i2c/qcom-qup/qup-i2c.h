/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_CONNECTIONS_I2C_QCOM_QUP_QUP_I2C_H
#define KERNEL_DRIVERS_CONNECTIONS_I2C_QCOM_QUP_QUP_I2C_H

#define TAG "qcom-qup-i2c"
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
#include<kernel/connections/i2c.h>
#include<kernel/connections/pinctrl.h>
#include<platform.h>

#define QUP_I2C_CONFIG                 0x000U
#define QUP_I2C_STATE                  0x004U
#define QUP_I2C_IO_MODE                0x008U
#define QUP_I2C_SW_RESET               0x00cU
#define QUP_I2C_OPERATIONAL            0x018U
#define QUP_I2C_ERROR_FLAGS            0x01cU
#define QUP_I2C_ERROR_FLAGS_EN         0x020U
#define QUP_I2C_OPERATIONAL_MASK       0x028U
#define QUP_I2C_HW_VERSION             0x030U
#define QUP_I2C_MX_OUTPUT_CNT          0x100U
#define QUP_I2C_OUT_FIFO               0x110U
#define QUP_I2C_MX_WRITE_CNT           0x150U
#define QUP_I2C_MX_INPUT_CNT           0x200U
#define QUP_I2C_MX_READ_CNT            0x208U
#define QUP_I2C_IN_FIFO                0x218U
#define QUP_I2C_CLK_CTL                0x400U
#define QUP_I2C_STATUS                 0x404U
#define QUP_I2C_MASTER_GEN             0x408U

#define QUP_I2C_NO_INPUT               BIT(7)
#define QUP_I2C_MINI_CORE              (2U<<8)
#define QUP_I2C_N_VAL_V2               7U
#define QUP_I2C_OUTPUT_BLK_MODE        BIT(10)
#define QUP_I2C_INPUT_BLK_MODE         BIT(12)
#define QUP_I2C_UNPACK_EN              BIT(14)
#define QUP_I2C_PACK_EN                BIT(15)
#define QUP_I2C_REPACK_EN              (QUP_I2C_UNPACK_EN|QUP_I2C_PACK_EN)
#define QUP_I2C_V2_TAGS_EN             1U
#define QUP_I2C_MX_CONFIG_DURING_RUN   BIT(31)

#define QUP_I2C_STATUS_WR_BUFFER_FULL  BIT(0)
#define QUP_I2C_STATUS_BUS_ACTIVE      BIT(8)
#define QUP_I2C_STATUS_ERROR_MASK      0x38000fcU
#define QUP_I2C_STATUS_NACK            BIT(3)
#define QUP_I2C_QUP_ERROR_MASK         0x7cU

#define QUP_I2C_OUT_NOT_EMPTY          BIT(4)
#define QUP_I2C_IN_NOT_EMPTY           BIT(5)
#define QUP_I2C_OUT_FULL               BIT(6)
#define QUP_I2C_OUT_SVC                BIT(8)
#define QUP_I2C_IN_SVC                 BIT(9)
#define QUP_I2C_MX_OUTPUT_DONE         BIT(10)
#define QUP_I2C_MX_INPUT_DONE          BIT(11)
#define QUP_I2C_OUT_BLOCK_WRITE_REQ    BIT(12)
#define QUP_I2C_IN_BLOCK_READ_REQ      BIT(13)

#define QUP_I2C_TAG_V2_START           0x81U
#define QUP_I2C_TAG_V2_DATAWR          0x82U
#define QUP_I2C_TAG_V2_DATAWR_STOP     0x83U
#define QUP_I2C_TAG_V2_DATARD          0x85U
#define QUP_I2C_TAG_V2_DATARD_NACK     0x86U
#define QUP_I2C_TAG_V2_DATARD_STOP     0x87U

#define QUP_I2C_READ_LIMIT             256U
#define QUP_I2C_RECV_MAX_DATA_LEN      254U
#define QUP_I2C_MAX_TAGS               6U
#define QUP_I2C_MAX_BLOCK              256U
#define QUP_I2C_MAX_STREAM             (QUP_I2C_MAX_BLOCK+QUP_I2C_MAX_TAGS)
#define QUP_I2C_TIMEOUT_MS             2000U
#define QUP_I2C_POLL_SPINS             4000000U
#define QUP_I2C_BAM_READ_LIMIT         256U
#define QUP_I2C_BAM_INPUT_EOT          0x93U
#define QUP_I2C_BAM_FLUSH_STOP         0x96U
#define QUP_I2C_BAM_MODE               0x3c00U
#define QUP_I2C_BAM_IRQ_MASK           0x300U

typedef struct qup_i2c qup_i2c;

typedef struct qup_i2c_block{
	unsigned count;
	unsigned pos;
	unsigned tx_tag_len;
	unsigned rx_tag_len;
	unsigned cur_blk_len;
	unsigned total_tx_len;
	unsigned total_rx_len;
	unsigned tx_fifo_free;
	unsigned rx_fifo_data_pos;
	unsigned fifo_available;
	uint32_t rx_fifo_data;
	uint8_t*cur_data;
	bool tx_tags_sent;
	bool rx_tags_fetched;
	bool rx_bytes_read;
	bool is_tx_blk_mode;
	bool is_rx_blk_mode;
}qup_i2c_block;

/* Tested virtual bus; the production implementation uses qup_read/write. */
typedef struct qup_i2c_io{
	uint32_t(*read)(qup_i2c*d,unsigned reg);
	void(*write)(qup_i2c*d,unsigned reg,uint32_t value);
	int(*set_state)(qup_i2c*d,uint32_t state,uint64_t deadline_ms);
	int(*reset)(qup_i2c*d,uint64_t deadline_ms);
}qup_i2c_io;

typedef struct qup_i2c_dma_buf{
	void*cpu;
	size_t len;
	dma_direction dir;
	dma_addr_t addr;
	bool mapped;
}qup_i2c_dma_buf;

typedef struct qup_i2c_bam_plan{
	qup_i2c_dma_buf*tx;
	unsigned tx_count;
	qup_i2c_dma_buf*rx;
	unsigned rx_count;
	dma_sg*tx_sg;
	dma_sg*rx_sg;
	uint8_t*tags;
	uint8_t*rx_scratch;
	/* Allocations of their own: a plan is on the stack, which DMA must not map. */
	uint8_t*tail;
	uint8_t*rx_tail;
}qup_i2c_bam_plan;

typedef struct qup_i2c_dma_ops{
	dma_addr_t(*map)(qup_i2c*d,void*cpu,size_t len,dma_direction dir);
	void(*unmap)(qup_i2c*d,dma_addr_t addr,size_t len,dma_direction dir);
	dma_async_tx_descriptor*(*prep)(
		qup_i2c*d,dma_chan*chan,const dma_sg*sg,unsigned count,
		dma_transfer_direction direction,unsigned flags
	);
	dma_cookie_t(*submit)(qup_i2c*d,dma_async_tx_descriptor*desc);
	void(*issue)(qup_i2c*d,dma_chan*chan);
	int(*terminate)(qup_i2c*d,dma_chan*chan);
	int(*free_desc)(qup_i2c*d,dma_async_tx_descriptor*desc);
}qup_i2c_dma_ops;

struct qup_i2c{
	device*dev;
	qup_device qup;
	const qup_i2c_io*io;
	void*io_data;
	const qup_i2c_dma_ops*dma_ops;
	void*dma_data;
	dma_chan*tx_channel;
	dma_chan*rx_channel;
	i2c_adapter adapter;
	spinlock state_lock;
	completion complete;
	unsigned irq;
	irq_type irq_type;
	uint32_t bus_hz;
	uint32_t src_hz;
	uint32_t clk_ctl;
	uint32_t config_run;
	unsigned out_block;
	unsigned in_block;
	unsigned out_fifo;
	unsigned in_fifo;
	i2c_msg*msg;
	unsigned msg_count;
	unsigned msg_id;
	bool is_last;
	bool is_smbus_read;
	bool busy;
	bool done;
	bool irq_claimed;
	bool irq_armed;
	bool dma_enabled;
	bool use_dma;
	int bus_err;
	int qup_err;
	int last_error;
	qup_i2c_block blk;
	uint8_t tx_stream[QUP_I2C_MAX_STREAM];
	unsigned tx_pos;
	unsigned tx_len;
};

extern const qup_i2c_io qup_i2c_mmio_io;
extern uint32_t qup_i2c_read(qup_i2c*d,unsigned reg);
extern void qup_i2c_write(qup_i2c*d,unsigned reg,uint32_t value);
extern int qup_i2c_build_tags(
	i2c_msg*msg,unsigned block_pos,unsigned block_count,bool last,
	bool smbus_second,uint8_t*tags,unsigned capacity,unsigned*data_len
);
extern int qup_i2c_build_smbus_tags(i2c_msg*msg,uint8_t*tags,unsigned capacity);
extern int qup_i2c_build_tags_bam(
	i2c_msg*msg,unsigned block_pos,unsigned block_count,bool last,
	uint8_t*tags,unsigned capacity,unsigned*data_len
);
extern unsigned qup_i2c_block_limit(i2c_msg*msg);
extern int qup_i2c_select_mode(qup_i2c*d,i2c_msg*msgs,int count);
extern int qup_i2c_validate(i2c_msg*msgs,int count);
extern uint32_t qup_i2c_functionality(i2c_adapter*adapter);
extern int qup_i2c_clock_control(uint64_t source,uint32_t bus,uint32_t*value);
extern int qup_i2c_xfer(i2c_adapter*adapter,i2c_msg*msgs,int count,int*done);
extern bool qup_i2c_irq_handler(unsigned irq,void*arg);
extern int qup_i2c_probe(device*dev);
extern int qup_i2c_remove(device*dev);
extern int qup_i2c_bam_init(qup_i2c*d);
extern void qup_i2c_bam_release(qup_i2c*d);
extern bool qup_i2c_bam_should_use(qup_i2c*d,i2c_msg*msgs,int count);
extern int qup_i2c_bam_plan_build(
	qup_i2c*d,i2c_msg*msgs,int count,qup_i2c_bam_plan*plan
);
extern void qup_i2c_bam_plan_free(
	qup_i2c*d,qup_i2c_bam_plan*plan,bool unmap
);
extern int qup_i2c_bam_xfer(qup_i2c*d,i2c_msg*msgs,int count);

#endif
