/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SERIAL_MSM_UARTDM_PRIVATE_H
#define KERNEL_DRIVERS_SERIAL_MSM_UARTDM_PRIVATE_H

#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/mm/mmio.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/dma.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/tty/serial.h>
#include"ring.h"

#define UARTDM_MR1             0x0000
#define UARTDM_MR2             0x0004
#define UARTDM_CSR             0x0008
#define UARTDM_SR              0x0008
#define UARTDM_MISR            0x0010
#define UARTDM_CR              0x0010
#define UARTDM_IMR             0x0014
#define UARTDM_ISR             0x0014
#define UARTDM_IPR             0x0018
#define UARTDM_TFWR            0x001c
#define UARTDM_RFWR            0x0020
#define UARTDM_DMRX            0x0034
#define UARTDM_RX_TOTAL_SNAP   0x0038
#define UARTDM_DMEN            0x003c
#define UARTDM_NCF_TX          0x0040
#define UARTDM_RXFS            0x0050
#define UARTDM_TF              0x0070
#define UARTDM_RF              0x0070

#define UARTDM_MR1_AUTO_RFR_LEVEL1 0xffffff00U
#define UARTDM_MR1_AUTO_RFR_LEVEL0 0x0000003fU
#define UARTDM_MR1_RX_RDY_CTL      BIT(7)
#define UARTDM_MR1_CTS_CTL         BIT(6)
#define UARTDM_MR2_ERROR_MODE      BIT(6)
#define UARTDM_MR2_BITS_PER_CHAR   0x30U
#define UARTDM_MR2_BITS_PER_CHAR_5 (0x0U<<4)
#define UARTDM_MR2_BITS_PER_CHAR_6 (0x1U<<4)
#define UARTDM_MR2_BITS_PER_CHAR_7 (0x2U<<4)
#define UARTDM_MR2_BITS_PER_CHAR_8 (0x3U<<4)
#define UARTDM_MR2_STOP_BIT_LEN_ONE (0x1U<<2)
#define UARTDM_MR2_STOP_BIT_LEN_TWO (0x3U<<2)
#define UARTDM_MR2_PARITY_MODE     0x3U
#define UARTDM_MR2_PARITY_NONE     0x0U
#define UARTDM_MR2_PARITY_ODD      0x1U
#define UARTDM_MR2_PARITY_EVEN     0x2U
#define UARTDM_MR2_PARITY_SPACE    0x3U

#define UARTDM_SR_HUNT_CHAR    BIT(7)
#define UARTDM_SR_RX_BREAK     BIT(6)
#define UARTDM_SR_PAR_FRAME    BIT(5)
#define UARTDM_SR_OVERRUN      BIT(4)
#define UARTDM_SR_TX_EMPTY     BIT(3)
#define UARTDM_SR_TX_READY     BIT(2)
#define UARTDM_SR_RX_FULL      BIT(1)
#define UARTDM_SR_RX_READY     BIT(0)

#define UARTDM_CR_CMD_RESET_RX         (0x1U<<4)
#define UARTDM_CR_CMD_RESET_TX         (0x2U<<4)
#define UARTDM_CR_CMD_RESET_ERR        (0x3U<<4)
#define UARTDM_CR_CMD_RESET_BREAK_INT  (0x4U<<4)
#define UARTDM_CR_CMD_RESET_CTS        (0x7U<<4)
#define UARTDM_CR_CMD_RESET_STALE_INT  (0x8U<<4)
#define UARTDM_CR_CMD_RESET_RFR        (0xeU<<4)
#define UARTDM_CR_CMD_STALE_EVENT_DISABLE (0x6U<<8)
#define UARTDM_CR_CMD_STALE_EVENT_ENABLE  (0x50U<<4)
#define UARTDM_CR_CMD_RESET_TX_READY      (0x3U<<8)
#define UARTDM_CR_CMD_PROTECTION_EN       (0x10U<<4)
#define UARTDM_CR_CMD_RESET_RXBREAK_START ((0x1U<<11)|(0x2U<<4))
#define UARTDM_CR_TX_ENABLE  BIT(2)
#define UARTDM_CR_RX_ENABLE  BIT(0)

#define UARTDM_IMR_TXLEV           BIT(0)
#define UARTDM_IMR_RXSTALE         BIT(3)
#define UARTDM_IMR_RXLEV           BIT(4)
#define UARTDM_IMR_DELTA_CTS       BIT(5)
#define UARTDM_IMR_CURRENT_CTS     BIT(6)
#define UARTDM_IMR_RXBREAK_START   BIT(10)
#define UARTDM_IMR_RX_ALL (UARTDM_IMR_RXSTALE|UARTDM_IMR_RXLEV|\
	UARTDM_IMR_CURRENT_CTS|UARTDM_IMR_RXBREAK_START)

#define UARTDM_IPR_RXSTALE_LAST      0x20U
#define UARTDM_IPR_STALE_LSB         0x1fU
#define UARTDM_IPR_STALE_TIMEOUT_MSB 0x3ff80U
#define UARTDM_DM_IPR_STALE_TIMEOUT_MSB 0xffffff80U
#define UARTDM_DMEN_TX_BAM_ENABLE    BIT(2)
#define UARTDM_DMEN_RX_BAM_ENABLE    BIT(3)
#define UARTDM_DMEN_TX_DM_ENABLE     BIT(0)
#define UARTDM_DMEN_RX_DM_ENABLE     BIT(1)
#define UARTDM_SNAP_MASK             0x00ffffffU
#define UARTDM_DMRX_FULL             0x00ffffffU
#define UARTDM_ISR_TX_READY          BIT(7)
#define UARTDM_RXFS_BUF_SHIFT        7U
#define UARTDM_RXFS_BUF_MASK         0x7U

#define UARTDM_RX_ERROR  BIT(8)
#define UARTDM_RX_BREAK  BIT(9)
#define UARTDM_RX_PARITY BIT(10)

#define UARTDM_FIFO_BYTES        64U
#define UARTDM_WAIT_LOOPS        1000000U
#define UARTDM_DMA_BURST         16U
#define UARTDM_RX_DMA_SIZE       128U
#define UARTDM_TX_DMA_MIN        64U
#define UARTDM_TX_DMA_MAX        4096U
#define UARTDM_DMA_TIMEOUT_MS    1000U

typedef enum uartdm_version{
	UARTDM_LEGACY,
	UARTDM_1P1,
	UARTDM_1P2,
	UARTDM_1P3,
	UARTDM_1P4,
}uartdm_version;

typedef struct uartdm_desc{
	const char*name;
	uartdm_version version;
}uartdm_desc;

typedef struct uartdm_dma_wait uartdm_dma_wait;

extern const uartdm_desc uartdm_v1_1;
extern const uartdm_desc uartdm_v1_2;
extern const uartdm_desc uartdm_v1_3;
extern const uartdm_desc uartdm_v1_4;

typedef struct uartdm_port{
	union{
		uintn_t base;
		void*ptr;
	}io;
	device*dev;
	const uartdm_desc*desc;
	size_t length;
	spinlock control_lock;
	spinlock rx_lock;
	spinlock tx_lock;
	mutex tx_write_lock;
	mutex configuration_lock;
	mutex dma_tx_lock;
	wait_queue rx_event;
	serial_ring rx;
	serial_ring tx;
	clk*core_clock;
	clk*iface_clock;
	uint64_t core_rate;
	uint32_t baud_rate;
	uint32_t imr;
	uint32_t rx_fifo_depth;
	uint32_t old_snap_state;
	unsigned irq;
	irq_type irq_type;
	unsigned rx_overruns;
	unsigned rx_parity_errors;
	unsigned rx_breaks;
	unsigned rx_dropped;
	unsigned cts_changes;
	bool core_clock_on;
	bool iface_clock_on;
	bool pinctrl_ready;
	bool resources_on;
	bool broken;
	bool early_configured;
	bool console_owned;
	bool irq_claimed;
	bool irq_armed;
	bool irq_running;
	bool break_detected;
	bool started;
	bool rx_cancelled;
	dma_chan*tx_channel;
	dma_chan*rx_channel;
	const struct uartdm_dma_ops*dma_ops;
	void*dma_data;
	uint8_t*rx_dma_cpu;
	dma_addr_t rx_dma_addr;
	bool rx_dma_owned;
	uint32_t rx_dma_generation;
	uint32_t rx_dma_count;
	uint32_t tx_dma_generation;
	uint32_t dma_timeout_ms;
	uint64_t rx_dma_bytes;
	uint64_t tx_dma_bytes;
	uint64_t tx_pio_bytes;
	uint64_t rx_dma_dropped;
	bool tx_dma_submitted;
	bool dma_enabled;
	bool rx_dma_active;
	bool rx_dma_stale;
	work_struct rx_dma_work;
	uartdm_dma_wait*rx_waits;
	uartdm_dma_wait*tx_waits;
}uartdm_port;

struct uartdm_dma_wait{
	uartdm_dma_wait*next;
	uartdm_port*port;
	uint32_t generation;
	bool active;
	bool done;
};

typedef struct uartdm_dma_buf{
	void*cpu;
	size_t len;
	dma_direction dir;
	dma_addr_t addr;
	bool mapped;
}uartdm_dma_buf;

/* Seam used by the self test to run the transfer logic without hardware. */
typedef struct uartdm_dma_ops{
	void*(*alloc)(uartdm_port*port,size_t size,dma_addr_t*addr);
	void(*free)(uartdm_port*port,size_t size,void*cpu,dma_addr_t addr);
	dma_addr_t(*map)(uartdm_port*port,void*cpu,size_t len,dma_direction dir);
	void(*unmap)(uartdm_port*port,dma_addr_t addr,size_t len,dma_direction dir);
	dma_async_tx_descriptor*(*prep)(
		uartdm_port*port,dma_chan*chan,const dma_sg*sg,unsigned count,
		dma_transfer_direction direction,unsigned flags
	);
	dma_cookie_t(*submit)(uartdm_port*port,dma_async_tx_descriptor*desc);
	void(*issue)(uartdm_port*port,dma_chan*chan);
	int(*terminate)(uartdm_port*port,dma_chan*chan);
	int(*config)(
		uartdm_port*port,dma_chan*chan,const dma_slave_config*configuration
	);
	int(*free_desc)(uartdm_port*port,dma_async_tx_descriptor*desc);
	int(*status)(
		uartdm_port*port,dma_chan*chan,dma_cookie_t cookie,dma_tx_state*state
	);
}uartdm_dma_ops;

static inline uint32_t uartdm_read(const uartdm_port*port,uint32_t offset){
	return mmio_read32((uint8_t*)port->io.ptr+offset);
}

static inline void uartdm_write(uartdm_port*port,uint32_t offset,uint32_t value){
	mmio_write32((uint8_t*)port->io.ptr+offset,value);
}

extern void uartdm_port_init(uartdm_port*port);
extern int uartdm_prepare_resources(uartdm_port*port);
extern int uartdm_release_resources(uartdm_port*port);
extern int uartdm_startup(uartdm_port*port);
extern int uartdm_console_start(uartdm_port*port);
extern void uartdm_shutdown(uartdm_port*port);
extern int uartdm_putc(device*dev,bool nonblock,uint8_t value);
extern ssize_t uartdm_write_data(
	device*dev,bool nonblock,uint8_t*str,size_t len,uint32_t flags
);
extern int uartdm_getc(device*dev,bool nonblock,uint8_t*value);
extern int uartdm_tx_wait(device*dev,bool nonblock);
extern int uartdm_tx_drain(device*dev);
extern int uartdm_rx_event_wait(device*dev,bool nonblock);
extern void uartdm_rx_event_cancel(device*dev);
extern bool uartdm_irq(unsigned irq,void*arg);
extern bool uartdm_irq_start(uartdm_port*port);
extern void uartdm_irq_stop(uartdm_port*port);
extern void uartdm_rx_service(uartdm_port*port,uint32_t misr);
extern bool uartdm_rx_poll(uartdm_port*port);
extern bool uartdm_tx_service(uartdm_port*port);
extern void uartdm_tx_kick(uartdm_port*port);
extern bool uartdm_tx_drain_locked(uartdm_port*port);
extern int uartdm_set_baud(uartdm_port*port,unsigned baud);
extern bool uartdm_dma_allowed(const uartdm_port*port);
extern const uartdm_dma_ops*uartdm_dma_ops_get(uartdm_port*port);
extern void uartdm_dma_port_init(uartdm_port*port);
extern int uartdm_dma_init(uartdm_port*port);
extern int uartdm_dma_setup(uartdm_port*port);
extern void uartdm_dma_release(uartdm_port*port);
extern bool uartdm_dma_rx_start(uartdm_port*port);
extern void uartdm_dma_rx_stop(uartdm_port*port,bool restart);
extern void uartdm_dma_rx_stale(uartdm_port*port);
extern int uartdm_dma_tx(
	uartdm_port*port,const uint8_t*str,size_t len,size_t*completed
);
extern void uartdm_dma_transfer_reset(uartdm_port*port);
extern int uartdm_get_configuration(device*dev,serial_configuration*configuration);
extern int uartdm_set_configuration(
	device*dev,const serial_configuration*requested,serial_configuration*actual
);
extern int uartdm_get_control(device*dev,uint32_t*control);
extern int uartdm_set_control(device*dev,uint32_t control);

#endif
