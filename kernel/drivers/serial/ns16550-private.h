/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_SERIAL_NS16550_PRIVATE_H
#define KERNEL_SERIAL_NS16550_PRIVATE_H

#include<assert.h>
#include<kernel/tty/serial.h>
#include<kernel/core/irq.h>
#include<kernel/mm/mmio.h>
#include<kernel/task/sync.h>
#include"ring.h"
#if defined(__x86_64__)
#include<platform.h>
#endif

#define NS16550_RBR      0x00
#define NS16550_THR      0x00
#define NS16550_DLL      0x00
#define NS16550_IER      0x01
#define NS16550_DLM      0x01
#define NS16550_FCR      0x02
#define NS16550_IIR      0x02
#define NS16550_LCR      0x03
#define NS16550_MCR      0x04
#define NS16550_LSR      0x05
#define NS16550_MSR      0x06
#define NS16550_SPR      0x07
#define NS16550_MDR1     0x08
#define NS16550_UASR     0x0f
#define NS16550_SCR      0x10
#define NS16550_SSR      0x11
#define NS16550_USR      0x1f
#define NS16550_IER_RDI  BIT(0)
#define NS16550_IER_THRI BIT(1)
#define NS16550_IER_RLSI BIT(2)
#define NS16550_IIR_NONE BIT(0)
#define NS16550_IIR_ID   0x0e
#define NS16550_IIR_MSI  0x00
#define NS16550_IIR_THRI 0x02
#define NS16550_IIR_RDI  0x04
#define NS16550_IIR_RLSI 0x06
#define NS16550_IIR_BUSY 0x07
#define NS16550_IIR_RTO  0x0c
#define NS16550_IIR_FIFO (BIT(6)|BIT(7))
#define NS16550_FCR_ENABLE BIT(0)
#define NS16550_FCR_UME  BIT(4)
#define NS16550_LCR_WLEN (BIT(0)|BIT(1))
#define NS16550_LCR_STOP BIT(2)
#define NS16550_LCR_PEN  BIT(3)
#define NS16550_LCR_EPS  BIT(4)
#define NS16550_LCR_STICK BIT(5)
#define NS16550_LCR_BREAK BIT(6)
#define NS16550_LCR_DLAB BIT(7)
#define NS16550_MCR_DTR  BIT(0)
#define NS16550_MCR_RTS  BIT(1)
#define NS16550_MCR_LOOP BIT(4)
#define NS16550_MCR_AFE  BIT(5)
#define NS16550_LSR_DR   BIT(0)
#define NS16550_LSR_OE   BIT(1)
#define NS16550_LSR_PE   BIT(2)
#define NS16550_LSR_FE   BIT(3)
#define NS16550_LSR_BI   BIT(4)
#define NS16550_LSR_THRE BIT(5)
#define NS16550_LSR_TEMT BIT(6)
#define NS16550_LSR_ERR  BIT(7)
#define NS16550_LSR_RXERR (NS16550_LSR_OE|NS16550_LSR_PE|\
	NS16550_LSR_FE|NS16550_LSR_BI)
#define NS16550_MSR_CTS  BIT(4)
#define NS16550_MSR_DSR  BIT(5)
#define NS16550_MSR_RI   BIT(6)
#define NS16550_MSR_DCD  BIT(7)
#define NS16550_RX_ERROR BIT(8)
#define NS16550_DIVISOR_MASK 0xffffU
#define NS16550_DIVISOR_BYTE_MASK 0xffU

#define DW_UART_DLF      0xc0
#define DW_UART_CPR      0xf4
#define DW_UART_CPR_AFE  BIT(4)
#define DW_UART_CPR_FIFO_SHIFT 16U
#define DW_UART_CPR_FIFO_MASK 0xffU
#define DW_UART_USR_BUSY BIT(0)

typedef enum ns16550_kind{
	NS16550_KIND_LEGACY,
	NS16550_KIND_FIFO,
	NS16550_KIND_DW,
	NS16550_KIND_TEGRA,
	NS16550_KIND_INGENIC,
}ns16550_kind;

struct ns16550_port{
	uintn_t base;
	device*dev;
	size_t length;
	uint32_t offset;
	uint32_t shift;
	uint32_t width;
	uint32_t fifo_depth;
	ns16550_kind kind;
	bool dw_16550_compatible;
	bool port_io;
	bool irq_claimed;
	bool irq_armed;
	unsigned irq;
	irq_type irq_type;
	uint32_t ier;
	spinlock control_lock;
	spinlock rx_lock;
	spinlock tx_lock;
	mutex configuration_lock;
	wait_queue rx_event;
	serial_ring rx;
	serial_ring tx;
};

static inline void ns16550_write(struct ns16550_port*port,size_t offset,uint32_t value){
	if(unlikely(!port))return;
	offset*=((size_t)1)<<port->shift;
#if defined(__x86_64__)
	if(port->port_io){x86_out8(port->base+offset+port->offset,value);return;}
#endif
	void*addr=(uint8_t*)port->base+offset+port->offset;
	switch(port->width){
		case sizeof(uint8_t):mmio_write8(addr,value);break;
		case sizeof(uint32_t):mmio_write32(addr,value);break;
	}
}

static inline uint32_t ns16550_read(struct ns16550_port*port,size_t offset){
	if(unlikely(!port))return 0;
	offset*=((size_t)1)<<port->shift;
#if defined(__x86_64__)
	if(port->port_io)return x86_in8(port->base+offset+port->offset);
#endif
	void*addr=(uint8_t*)port->base+offset+port->offset;
	switch(port->width){
		case sizeof(uint8_t):return mmio_read8(addr);
		case sizeof(uint32_t):return mmio_read32(addr);
	}
	return 0;
}

static inline bool ns16550_has_reg(struct ns16550_port*port,size_t reg){
	size_t offset;
	if(unlikely(!port||port->offset>port->length))return false;
	offset=reg<<port->shift;
	return offset<=port->length-port->offset&&port->width<=port->length-port->offset-offset;
}

extern int ns16550_get_configuration(device*dev,serial_configuration*configuration);
extern int ns16550_set_configuration(device*dev,const serial_configuration*requested,serial_configuration*actual);
extern int ns16550_get_control(device*dev,uint32_t*control);
extern int ns16550_set_control(device*dev,uint32_t control);

#endif
