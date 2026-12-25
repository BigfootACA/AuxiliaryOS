/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * ARM PL011 UART, restricted to the register subset a guest console needs.
 * There is no IrDA, DMA or vendor extension, and every data path is bounded.
 */

#define TAG "virt-pl011"
#include"serial-private.h"
#include<kernel/time/timer.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define PL011_DR       0x000U
#define PL011_RSR      0x004U
#define PL011_FR       0x018U
#define PL011_ILPR     0x020U
#define PL011_IBRD     0x024U
#define PL011_FBRD     0x028U
#define PL011_LCR_H    0x02cU
#define PL011_CR       0x030U
#define PL011_IFLS     0x034U
#define PL011_IMSC     0x038U
#define PL011_RIS      0x03cU
#define PL011_MIS      0x040U
#define PL011_ICR      0x044U
#define PL011_DMACR    0x048U

#define PL011_CR_UARTEN (1U<<0)
#define PL011_CR_LBE    (1U<<7)
#define PL011_CR_TXE    (1U<<8)
#define PL011_CR_RXE    (1U<<9)
#define PL011_CR_DTR    (1U<<10)
#define PL011_CR_RTS    (1U<<11)

#define PL011_LCRH_FEN  (1U<<4)
#define PL011_IMSC_MASK 0x7ffU
#define PL011_INT_OE    (1U<<10)
#define PL011_INT_BE    (1U<<9)
#define PL011_INT_PE    (1U<<8)
#define PL011_INT_FE    (1U<<7)
#define PL011_INT_RT    (1U<<6)
#define PL011_INT_TX    (1U<<5)
#define PL011_INT_RX    (1U<<4)

typedef struct pl011{
	virt_uart uart;
	uint32_t ilpr,imsc,latched;
	uint16_t ibrd;
	uint16_t cr;
	uint8_t fbrd,lcr_h,ifls;
	unsigned rx_depth,tx_depth;
	uint64_t seen_dropped;
}pl011;

static unsigned pl011_depth(pl011*p){
	return (p->lcr_h&PL011_LCRH_FEN)?VIRT_UART_FIFO:1;
}

static unsigned pl011_threshold(unsigned encoding,unsigned depth,bool rise){
	static const unsigned numerators[]={1,1,1,3,7};
	static const unsigned denominators[]={8,4,2,4,8};
	unsigned numerator,denominator,value;
	if(encoding>4)encoding=4;
	numerator=numerators[encoding];
	denominator=denominators[encoding];
	value=depth*numerator;
	if(rise)value=(value+denominator-1)/denominator;
	else value/=denominator;
	if(value<1)value=1;
	if(value>depth)value=depth;
	return value;
}

static void pl011_latch_overflow_locked(pl011*p){
	if(p->uart.rx_dropped!=p->seen_dropped){
		p->seen_dropped=p->uart.rx_dropped;
		p->latched|=PL011_INT_OE;
	}
}

static bool pl011_irq_level_locked(virt_uart*base){
	pl011*p=container_of(base,pl011,uart);
	unsigned raw=0;
	unsigned rx_threshold,tx_threshold;
	bool enabled;
	pl011_latch_overflow_locked(p);
	raw|=p->latched&(PL011_INT_OE|PL011_INT_BE|PL011_INT_PE|PL011_INT_FE);
	enabled=(p->cr&PL011_CR_UARTEN)!=0;
	if(enabled&&(p->cr&PL011_CR_RXE)){
		rx_threshold=pl011_threshold((p->ifls>>3)&7,p->rx_depth,true);
		if(base->rx_count>=rx_threshold)raw|=PL011_INT_RX;
		if(virt_uart_rx_timeout_locked(base))raw|=PL011_INT_RT;
	}
	if(enabled&&(p->cr&PL011_CR_TXE)){
		tx_threshold=pl011_threshold(p->ifls&7,p->tx_depth,false);
		if(base->tx_count<=tx_threshold)raw|=PL011_INT_TX;
	}
	return (raw&p->imsc)!=0;
}

static uint64_t pl011_timeout_ns(virt_uart*base){
	pl011*p=container_of(base,pl011,uart);
	uint64_t baud=base->options.baud;
	if(p->ibrd){
		uint64_t divisor=(uint64_t)p->ibrd*64U+p->fbrd;
		if(divisor)baud=base->options.clock_hz*64U/divisor;
	}
	if(!baud)baud=base->options.baud;
	return UINT64_C(32000000000)/baud;
}

static uint32_t pl011_fr_locked(pl011*p){
	uint32_t value=0;
	if(!p->uart.rx_count)value|=1U<<4;
	if(p->uart.rx_count>=p->rx_depth)value|=1U<<6;
	if(!p->uart.tx_count&&!p->uart.tx_busy)value|=1U<<7;
	if(p->uart.tx_count>=p->tx_depth)value|=1U<<5;
	if(p->uart.tx_count||p->uart.tx_busy)value|=1U<<3;
	if(p->cr&PL011_CR_LBE){
		if(p->cr&PL011_CR_RTS)value|=1U<<0;
		if(p->cr&PL011_CR_DTR)value|=1U<<1;
		if(p->cr&PL011_CR_DTR)value|=1U<<2;
	}else value|=1U<<0|1U<<1|1U<<2;
	return value;
}

static uint32_t pl011_ris_locked(pl011*p){
	uint32_t value;
	pl011_latch_overflow_locked(p);
	value=p->latched&(PL011_INT_OE|PL011_INT_BE|PL011_INT_PE|PL011_INT_FE);
	if((p->cr&(PL011_CR_UARTEN|PL011_CR_RXE))==
		(PL011_CR_UARTEN|PL011_CR_RXE)){
		if(p->uart.rx_count>=pl011_threshold((p->ifls>>3)&7,p->rx_depth,true))
			value|=PL011_INT_RX;
		if(virt_uart_rx_timeout_locked(&p->uart))value|=PL011_INT_RT;
	}
	if((p->cr&(PL011_CR_UARTEN|PL011_CR_TXE))==
		(PL011_CR_UARTEN|PL011_CR_TXE)){
		if(p->uart.tx_count<=pl011_threshold(p->ifls&7,p->tx_depth,false))
			value|=PL011_INT_TX;
	}
	return value;
}

static uint32_t pl011_id(uint32_t offset){
	static const uint8_t pid[]={0x11,0x10,0x14,0x00};
	static const uint8_t cid[]={0x0d,0xf0,0x05,0xb1};
	if(offset>=0xfe0&&offset<=0xfec&&!(offset&3))
		return pid[(offset-0xfe0)>>2];
	if(offset>=0xff0&&offset<=0xffc&&!(offset&3))
		return cid[(offset-0xff0)>>2];
	return 0;
}

static void pl011_reset_locked(virt_uart*base){
	pl011*p=container_of(base,pl011,uart);
	p->ilpr=0;
	p->imsc=0;
	p->latched=0;
	p->ibrd=0;
	p->fbrd=0;
	p->lcr_h=0;
	p->cr=0x300;
	p->ifls=0x12;
	p->rx_depth=p->tx_depth=1;
	base->rx_limit=base->tx_limit=1;
	p->seen_dropped=base->rx_dropped;
}

static int pl011_mmio(virt_device*dev,virt_mmio_access*access){
	pl011*p=dev->private;
	virt_uart*base=&p->uart;
	uint32_t offset=(uint32_t)(access->address-dev->mmio_base);
	uint32_t value=(uint32_t)access->data;
	unsigned old_fifo;
	spinlock_lock(&base->lock);
	if(offset==PL011_DR&&(access->width==1||access->width==4)){
		if(access->write){
			uint8_t byte=(uint8_t)(access->data&0xff);
			if((p->cr&(PL011_CR_UARTEN|PL011_CR_TXE))==
				(PL011_CR_UARTEN|PL011_CR_TXE)){
				if(!virt_uart_tx_push_locked(base,&byte,1))base->error=ENOSPC;
				if(p->cr&PL011_CR_LBE)virt_uart_rx_push_locked(base,&byte,1);
			}
		}else{
			uint8_t byte=0;
			virt_uart_rx_pop_locked(base,&byte,1);
			access->data=byte;
		}
	}else if(access->width!=4||(offset&3)){
		spinlock_unlock(&base->lock);
		return EINVAL;
	}else if(access->write){
		switch(offset){
			case PL011_RSR:p->latched&=~(PL011_INT_OE|PL011_INT_BE|
				PL011_INT_PE|PL011_INT_FE);break;
			case PL011_FR:break;
			case PL011_ILPR:p->ilpr=value&0xff;break;
			case PL011_IBRD:p->ibrd=value&0xffff;break;
			case PL011_FBRD:p->fbrd=value&0x3f;break;
			case PL011_LCR_H:
				old_fifo=p->lcr_h&PL011_LCRH_FEN;
				p->lcr_h=value&0xff;
				if(old_fifo!=(p->lcr_h&PL011_LCRH_FEN)){
					p->rx_depth=p->tx_depth=pl011_depth(p);
					base->rx_limit=base->tx_limit=pl011_depth(p);
					base->rx_head=base->rx_count=0;
					virt_uart_tx_clear_locked(base);
					base->rx_timeout_latched=false;
				}
				break;
			case PL011_CR:p->cr=value&0xf81;break;
			case PL011_IFLS:p->ifls=value&0x3f;break;
			case PL011_IMSC:p->imsc=value&PL011_IMSC_MASK;break;
			case PL011_ICR:p->latched&=~(value&(PL011_INT_OE|PL011_INT_BE|
				PL011_INT_PE|PL011_INT_FE|PL011_INT_RT));break;
			default:break;
		}
	}else switch(offset){
		case PL011_DR:access->data=0;break;
		case PL011_RSR:
			pl011_latch_overflow_locked(p);
			access->data=((p->latched&PL011_INT_OE)?1U<<3:0U)|
				((p->latched&PL011_INT_BE)?1U<<2:0U)|
				((p->latched&PL011_INT_PE)?1U<<1:0U)|
				((p->latched&PL011_INT_FE)?1U:0U);break;
		case PL011_FR:access->data=pl011_fr_locked(p);break;
		case PL011_ILPR:access->data=p->ilpr;break;
		case PL011_IBRD:access->data=p->ibrd;break;
		case PL011_FBRD:access->data=p->fbrd;break;
		case PL011_LCR_H:access->data=p->lcr_h;break;
		case PL011_CR:access->data=p->cr;break;
		case PL011_IFLS:access->data=p->ifls;break;
		case PL011_IMSC:access->data=p->imsc;break;
		case PL011_RIS:access->data=pl011_ris_locked(p);break;
		case PL011_MIS:access->data=pl011_ris_locked(p)&p->imsc;break;
		case PL011_DMACR:access->data=0;break;
		default:access->data=pl011_id(offset);break;
	}
	base->rx_enabled=(p->cr&(PL011_CR_UARTEN|PL011_CR_RXE))==
		(PL011_CR_UARTEN|PL011_CR_RXE);
	base->tx_enabled=(p->cr&(PL011_CR_UARTEN|PL011_CR_TXE))==
		(PL011_CR_UARTEN|PL011_CR_TXE);
	spinlock_unlock(&base->lock);
	virt_uart_kick(base);
	virt_uart_update_irq(base);
	return 0;
}

static int pl011_status(virt_device*dev,virt_device_info*info){
	pl011*p=dev->private;
	virt_uart*base=&p->uart;
	spinlock_lock(&base->lock);
	info->rx_bytes=base->rx_bytes;
	info->tx_bytes=base->tx_bytes;
	info->errors=base->rx_dropped+base->tx_dropped;
	info->irq_level=pl011_irq_level_locked(base);
	spinlock_unlock(&base->lock);
	return 0;
}

static int pl011_reset_op(virt_device*dev){
	pl011*p=dev->private;
	p->lcr_h=0;
	p->ifls=0x12;
	p->cr=0x300;
	p->ibrd=p->fbrd=0;
	virt_uart_reset(&p->uart);
	return 0;
}

static const virt_uart_ops pl011_uart_ops={
	.reset=pl011_reset_locked,
	.irq_level=pl011_irq_level_locked,
	.timeout_ns=pl011_timeout_ns,
};

static int pl011_create(const virt_device_open*open,virt_device**out){
	pl011*p;
	virt_device*dev;
	virt_uart_backend backend;
	virt_uart_options options;
	int r;
	if((r=virt_uart_parse_backend(open,&backend)))return r;
	if((r=virt_uart_parse_options(open,false,&options))){
		virt_uart_put_backend(&backend);
		return r;
	}
	if(!(p=zalloc(sizeof(*p)))||!(dev=zalloc(sizeof(*dev)))){
		free(p);
		virt_uart_put_backend(&backend);
		return ENOMEM;
	}
	dev->private=p;
	p->uart.dev=dev;
	virt_uart_init(&p->uart,&pl011_uart_ops,&options,&backend);
	pl011_reset_locked(&p->uart);
	*out=dev;
	return 0;
}

static void pl011_destroy(virt_device*dev){
	pl011*p=dev->private;
	if(!p)return;
	virt_uart_destroy(&p->uart);
}

static int pl011_quiesce(virt_device*dev){
	pl011*p=dev->private;
	if(p)virt_uart_quiesce(&p->uart);
	return 0;
}

static const virt_device_type pl011_type={
	.name="pl011",
	.create=pl011_create,
	.destroy=pl011_destroy,
	.mmio=pl011_mmio,
	.status=pl011_status,
	.quiesce=pl011_quiesce,
	.reset=pl011_reset_op,
	.irq=true,
};
REGISTER_VIRT_DEVICE(pl011_type);
