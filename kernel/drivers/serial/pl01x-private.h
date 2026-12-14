/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_SERIAL_PL01X_PRIVATE_H
#define KERNEL_SERIAL_PL01X_PRIVATE_H

#include<assert.h>
#include<kernel/tty/serial.h>
#include<kernel/core/fdt.h>
#include<kernel/core/irq.h>
#include<kernel/mm/mmio.h>
#include<kernel/task/sync.h>
#include"ring.h"

#define UART01X_DR          0x00
#define UART01X_RSR         0x04
#define UART01X_ECR         0x04
#define UART010_LCRH        0x08
#define UART010_LCRM        0x0c
#define UART010_LCRL        0x10
#define UART010_CR          0x14
#define UART01X_FR          0x18
#define UART010_IIR         0x1c
#define UART010_ICR         0x1c
#define UART011_IBRD        0x24
#define UART011_FBRD        0x28
#define UART011_LCRH        0x2c
#define UART011_CR          0x30
#define UART011_IMSC        0x38
#define UART011_RIS         0x3c
#define UART011_ICR         0x44
#define UART01X_PID2        0xfe8

#define UART01X_FR_CTS      BIT(0)
#define UART01X_FR_DSR      BIT(1)
#define UART01X_FR_DCD      BIT(2)
#define UART01X_FR_BUSY     BIT(3)
#define UART01X_FR_RXFE     BIT(4)
#define UART01X_FR_TXFF     BIT(5)
#define UART01X_FR_TXFE     BIT(7)
#define UART011_FR_RI       BIT(8)
#define UART01X_RSR_ERROR   0x0f
#define UART011_DR_ERROR    0x0f00

#define UART01X_LCRH_BRK    BIT(0)
#define UART01X_LCRH_PEN    BIT(1)
#define UART01X_LCRH_EPS    BIT(2)
#define UART01X_LCRH_STP2   BIT(3)
#define UART01X_LCRH_FEN    BIT(4)
#define UART01X_LCRH_WLEN   (BIT(5)|BIT(6))
#define UART01X_LCRH_WLEN_SHIFT 5U
#define UART011_LCRH_SPS    BIT(7)
#define UART01X_CR_UARTEN   BIT(0)
#define UART011_CR_LBE     BIT(7)
#define UART011_CR_TXE     BIT(8)
#define UART011_CR_RXE     BIT(9)
#define UART011_CR_DTR     BIT(10)
#define UART011_CR_RTS     BIT(11)
#define UART011_CR_RTSEN   BIT(14)
#define UART011_CR_CTSEN   BIT(15)

#define UART010_CR_RTIE     BIT(6)
#define UART010_CR_TIE      BIT(5)
#define UART010_CR_RIE      BIT(4)
#define UART010_CR_MSIE     BIT(3)
#define UART010_IIR_RTIS    BIT(3)
#define UART010_IIR_TIS     BIT(2)
#define UART010_IIR_RIS     BIT(1)
#define UART010_IIR_MIS     BIT(0)

#define UART011_OEIM        BIT(10)
#define UART011_BEIM        BIT(9)
#define UART011_PEIM        BIT(8)
#define UART011_FEIM        BIT(7)
#define UART011_RTIM        BIT(6)
#define UART011_TXIM        BIT(5)
#define UART011_RXIM        BIT(4)
#define UART011_IRQ_ALL     0x7ffU
#define UART011_LEVEL_IRQS  (UART011_RTIM|UART011_TXIM|UART011_RXIM)
#define UART011_RX_IRQS     (UART011_OEIM|UART011_BEIM|UART011_PEIM|\
	UART011_FEIM|UART011_RTIM|UART011_RXIM)

#define PL01X_RX_ERROR      BIT(8)
#define PL010_REG_END       (UART010_IIR+sizeof(uint32_t))
#define PL011_REG_END       (UART011_ICR+sizeof(uint32_t))
#define PL011_IBRD_MASK     0xffffU
#define PL011_FBRD_MASK     0x3fU
#define PL010_DIVISOR_MASK  0xfffU
#define PL010_LCRM_MASK     0xfU
#define PL010_LCRL_MASK     0xffU
#define PL01X_FIFO_OLD      16U
#define PL01X_FIFO_NEW      32U
#define PL01X_MIN_BAUD      300U
#define PL01X_TX_LOCK_WAIT_MS 200U
#define PL01X_PID_REV_SHIFT 4U
#define PL01X_FIFO_NEW_REV  3U

struct pl01x_port{
	uintn_t base;
	device*dev;
	size_t length;
	uint32_t baud_rate;
	uint64_t counter_frequency;
	uint64_t tx_probe_after;
	uint64_t log_dropped;
	uint64_t log_drop_pending;
	char drop_notice[64];
	size_t drop_notice_length;
	size_t drop_notice_sent;
	uint64_t drop_notice_count;
	uint32_t fifo_depth;
	bool mem32;
	bool pl011;
	bool cr_valid;
#ifdef CONFIG_FULL_SELFTEST
	bool test_fake_tx;
	bool test_counter_unavailable;
	bool test_tx_capture;
	unsigned test_tx_stall_after;
	uint64_t test_tx_lock_spin_ticks;
	volatile bool test_tx_lock_waiting;
	volatile bool test_tx_abort_seen;
	volatile bool test_panic_stop;
	uint32_t test_tx_unstall_count;
	uint8_t test_tx_bytes[32];
	size_t test_tx_length;
#endif
	bool irq_claimed;
	bool irq_armed;
	bool tx_stalled;
	unsigned irq;
	irq_type irq_type;
	uint32_t irq_mask;
	spinlock control_lock;
	spinlock rx_lock;
	spinlock tx_lock;
	mutex configuration_lock;
	wait_queue rx_event;
	serial_ring rx;
	serial_ring tx;
};

#ifdef CONFIG_FULL_SELFTEST
extern void pl01x_test_tx_unlock_irqrestore(struct pl01x_port*port,uintn_t flags);
extern bool pl01x_tx_expired(uint64_t deadline,uint64_t*spins);
extern bool pl01x_test_fault_tx;
#endif

static inline uint32_t pl01x_read(struct pl01x_port*port,size_t offset){
	void*addr=(uint8_t*)port->base+offset;
	if(port->mem32)
		return mmio_read32(addr);
	return mmio_read8(addr);
}

static inline void pl01x_write(struct pl01x_port*port,size_t offset,uint32_t value){
	void*addr=(uint8_t*)port->base+offset;
	if(port->mem32)mmio_write32(addr,value);
	else mmio_write8(addr,value);
}

extern int pl01x_get_configuration(device*dev,serial_configuration*configuration);
extern unsigned pl01x_frame_bits_from_lcrh(uint32_t lcrh);
extern uint64_t pl01x_counter_frequency_from(uint64_t arch_frequency,fdt tree);
extern uint64_t pl01x_counter_frequency(void);
extern int pl01x_initialize_baud(device*dev);
extern ssize_t pl01x_log_write(device*dev,const char*str,size_t len);
extern int pl01x_set_configuration(device*dev,const serial_configuration*requested,serial_configuration*actual);
extern int pl01x_get_control(device*dev,uint32_t*control);
extern int pl01x_set_control(device*dev,uint32_t control);

#endif
