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
#include<kernel/task/sync.h>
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
	mutex configuration_lock;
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
}uartdm_port;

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
extern int uartdm_get_configuration(device*dev,serial_configuration*configuration);
extern int uartdm_set_configuration(
	device*dev,const serial_configuration*requested,serial_configuration*actual
);
extern int uartdm_get_control(device*dev,uint32_t*control);
extern int uartdm_set_control(device*dev,uint32_t control);

#endif
