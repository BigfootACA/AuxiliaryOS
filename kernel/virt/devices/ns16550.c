/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * NS16550A-compatible UART model.  The register file is sparse inside the
 * 4 KiB aperture, and only the classic 16550 subset is exposed: no port
 * I/O, enhanced mode, auto-flow or DMA engine.
 */

#define TAG "virt-ns16550"
#include"serial-private.h"
#include<kernel/time/timer.h>
#include<errno.h>
#include<stdlib.h>

#define NS_RBR_THR_DLL 0U
#define NS_IER_DLM     1U
#define NS_IIR_FCR     2U
#define NS_LCR         3U
#define NS_MCR         4U
#define NS_LSR         5U
#define NS_MSR         6U
#define NS_SCR         7U

#define NS_LSR_DR      (1U<<0)
#define NS_LSR_OE      (1U<<1)
#define NS_LSR_PE      (1U<<2)
#define NS_LSR_FE      (1U<<3)
#define NS_LSR_BI      (1U<<4)
#define NS_LSR_THRE    (1U<<5)
#define NS_LSR_TEMT    (1U<<6)
#define NS_LSR_FIFOERR (1U<<7)

#define NS_MCR_DTR     (1U<<0)
#define NS_MCR_RTS     (1U<<1)
#define NS_MCR_OUT1    (1U<<2)
#define NS_MCR_OUT2    (1U<<3)
#define NS_MCR_LOOP    (1U<<4)

#define NS_IER_RX      (1U<<0)
#define NS_IER_THRE    (1U<<1)
#define NS_IER_LINE    (1U<<2)
#define NS_IER_MODEM   (1U<<3)

typedef struct ns16550{
	virt_uart uart;
	uint8_t ier,lcr,mcr,scr,fcr;
	uint16_t dll,dlm;
	uint8_t lsr_errors;
	uint8_t msr_inputs,msr_delta;
	uint8_t rx_trigger;
	uint64_t seen_dropped;
	bool thre_pending;
	bool tx_was_empty;
}ns16550;

static unsigned ns_depth(ns16550*p){
	return (p->fcr&1)?VIRT_UART_FIFO:1;
}

static unsigned ns_trigger(unsigned encoding){
	static const unsigned levels[]={1,4,8,14};
	return levels[encoding&3];
}

static uint8_t ns_modem_inputs_locked(ns16550*p){
	uint8_t value;
	if(!(p->mcr&NS_MCR_LOOP))return 0xb0;
	value=0;
	if(p->mcr&NS_MCR_RTS)value|=1U<<4;
	if(p->mcr&NS_MCR_DTR)value|=1U<<5;
	if(p->mcr&NS_MCR_OUT1)value|=1U<<6;
	if(p->mcr&NS_MCR_OUT2)value|=1U<<7;
	return value;
}

static void ns_update_modem_locked(ns16550*p){
	uint8_t next=ns_modem_inputs_locked(p);
	p->msr_delta|=((next^p->msr_inputs)>>4)&0x0f;
	p->msr_inputs=next;
}

static void ns_latch_errors_locked(ns16550*p){
	if(p->uart.rx_dropped!=p->seen_dropped){
		p->seen_dropped=p->uart.rx_dropped;
		p->lsr_errors|=NS_LSR_OE;
	}
}

static void ns_check_tx_empty_locked(ns16550*p){
	bool empty=!p->uart.tx_count;
	if(empty&&!p->tx_was_empty)p->thre_pending=true;
	p->tx_was_empty=empty;
}

static uint8_t ns_iir_status_locked(ns16550*p){
	unsigned trigger=p->fcr&1?p->rx_trigger:1;
	ns_latch_errors_locked(p);
	if((p->ier&NS_IER_LINE)&&(p->lsr_errors&(NS_LSR_OE|NS_LSR_PE|
		NS_LSR_FE|NS_LSR_BI)))return 0x06;
	if((p->ier&NS_IER_RX)&&p->uart.rx_count>=trigger)return 0x04;
	if((p->ier&NS_IER_RX)&&p->uart.rx_count&&
		virt_uart_rx_timeout_locked(&p->uart))return 0x0c;
	if((p->ier&NS_IER_THRE)&&p->thre_pending)return 0x02;
	if((p->ier&NS_IER_MODEM)&&(p->msr_delta&0x0f))return 0x00;
	return 0x01;
}

static uint8_t ns_iir_read_locked(ns16550*p){
	uint8_t status=ns_iir_status_locked(p);
	uint8_t value=status;
	if(p->fcr&1)value|=0xc0;
	/* Reading the THRE indication acknowledges it until the next
	 * empty transition or an explicit THRI enable. */
	if(status==0x02)p->thre_pending=false;
	return value;
}

static uint8_t ns_lsr_locked(ns16550*p){
	uint8_t value=p->lsr_errors&(NS_LSR_OE|NS_LSR_PE|NS_LSR_FE|NS_LSR_BI);
	ns_check_tx_empty_locked(p);
	if(p->uart.rx_count)value|=NS_LSR_DR;
	if(p->thre_pending)value|=NS_LSR_THRE;
	if(!p->uart.tx_count)value|=NS_LSR_TEMT;
	if((p->fcr&1)&&(value&(NS_LSR_OE|NS_LSR_PE|NS_LSR_FE|NS_LSR_BI)))
		value|=NS_LSR_FIFOERR;
	return value;
}

static bool ns_irq_level_locked(virt_uart*base){
	ns16550*p=container_of(base,ns16550,uart);
	ns_check_tx_empty_locked(p);
	return (p->mcr&NS_MCR_OUT2)&&ns_iir_status_locked(p)!=0x01;
}

static uint64_t ns_timeout_ns(virt_uart*base){
	ns16550*p=container_of(base,ns16550,uart);
	uint64_t data_bits=5+((p->lcr>>0)&3);
	uint64_t parity=(p->lcr>>3)&1;
	uint64_t baud=base->options.baud;
	uint64_t divisor;
	uint64_t bits=data_bits+1+parity+1;
	divisor=(uint64_t)p->dll|((uint64_t)p->dlm<<8);
	if(divisor)baud=base->options.clock_hz/(16U*divisor);
	if(!baud)baud=base->options.baud;
	return UINT64_C(4000000000)*bits/baud;
}

static void ns_fifo_changed_locked(ns16550*p){
	unsigned depth=ns_depth(p);
	p->uart.rx_limit=p->uart.tx_limit=depth;
	p->uart.rx_head=p->uart.rx_count=0;
	virt_uart_tx_clear_locked(&p->uart);
	p->uart.rx_timeout_latched=false;
	p->thre_pending=true;
	p->tx_was_empty=true;
}

static void ns_write_data_locked(ns16550*p,uint8_t byte){
	if(!virt_uart_tx_push_locked(&p->uart,&byte,1))
		p->uart.error=ENOSPC;
	p->thre_pending=false;
	p->tx_was_empty=false;
	if(p->mcr&NS_MCR_LOOP)virt_uart_rx_push_locked(&p->uart,&byte,1);
}

static int ns_mmio(virt_device*dev,virt_mmio_access*access){
	ns16550*p=dev->private;
	virt_uart*base=&p->uart;
	uint64_t offset=access->address-dev->mmio_base;
	unsigned index;
	uint8_t value=(uint8_t)access->data;
	uint8_t dlab;
	spinlock_lock(&base->lock);
	if(access->width!=base->options.io_width||
		(offset&(base->options.io_width-1))){
		spinlock_unlock(&base->lock);
		return EINVAL;
	}
	index=(unsigned)(offset>>base->options.reg_shift);
	if(index>7){
		if(!access->write)access->data=0;
		spinlock_unlock(&base->lock);
		return 0;
	}
	dlab=(p->lcr>>7)&1;
	if(access->write){
		switch(index){
			case NS_RBR_THR_DLL:
				if(dlab)p->dll=value;
				else ns_write_data_locked(p,value);
				break;
			case NS_IER_DLM:
				if(dlab)p->dlm=value;
				else{
					p->ier=value&0x0f;
					if((p->ier&NS_IER_THRE)&&!p->uart.tx_count)
						p->thre_pending=true;
				}
				break;
			case NS_IIR_FCR:{
				unsigned old=p->fcr&1;
				uint8_t next=value&0xc9;
				p->fcr=next;
				if(value&2){
					p->uart.rx_head=p->uart.rx_count=0;
					p->uart.rx_timeout_latched=false;
				}
				if(value&4){
					virt_uart_tx_clear_locked(&p->uart);
					p->thre_pending=true;
					p->tx_was_empty=true;
				}
				p->rx_trigger=ns_trigger(value>>6);
				if(old!=(p->fcr&1))ns_fifo_changed_locked(p);
				break;}
			case NS_LCR:p->lcr=value;break;
			case NS_MCR:
				p->mcr=value&0x1f;
				ns_update_modem_locked(p);
				break;
			case NS_SCR:p->scr=value;break;
			default:break; /* LSR and MSR are read-only */
		}
	}else switch(index){
		case NS_RBR_THR_DLL:
			if(dlab)access->data=p->dll;
			else{
				uint8_t byte=0;
				virt_uart_rx_pop_locked(base,&byte,1);
				access->data=byte;
			}
			break;
		case NS_IER_DLM:access->data=dlab?p->dlm:p->ier;break;
		case NS_IIR_FCR:access->data=ns_iir_read_locked(p);break;
		case NS_LCR:access->data=p->lcr;break;
		case NS_MCR:access->data=p->mcr;break;
		case NS_LSR:access->data=ns_lsr_locked(p);
			p->lsr_errors&=~(NS_LSR_OE|NS_LSR_PE|NS_LSR_FE|NS_LSR_BI);break;
		case NS_MSR:access->data=(p->msr_inputs&0xf0)|
			(p->msr_delta&0x0f);p->msr_delta=0;break;
		case NS_SCR:access->data=p->scr;break;
		default:access->data=0;break;
	}
	base->rx_enabled=true;
	base->tx_enabled=true;
	spinlock_unlock(&base->lock);
	virt_uart_kick(base);
	virt_uart_update_irq(base);
	return 0;
}

static int ns_status(virt_device*dev,virt_device_info*info){
	ns16550*p=dev->private;
	virt_uart*base=&p->uart;
	spinlock_lock(&base->lock);
	info->rx_bytes=base->rx_bytes;
	info->tx_bytes=base->tx_bytes;
	info->errors=base->rx_dropped+base->tx_dropped;
	info->irq_level=ns_irq_level_locked(base);
	spinlock_unlock(&base->lock);
	return 0;
}

static void ns_reset_locked(virt_uart*base){
	ns16550*p=container_of(base,ns16550,uart);
	p->ier=p->lcr=p->mcr=p->scr=p->fcr=0;
	p->dll=p->dlm=0;
	p->lsr_errors=0;
	p->msr_inputs=0xb0;
	p->msr_delta=0;
	p->rx_trigger=1;
	p->seen_dropped=base->rx_dropped;
	p->thre_pending=true;
	p->tx_was_empty=true;
	base->rx_limit=base->tx_limit=1;
}

static int ns_reset_op(virt_device*dev){
	ns16550*p=dev->private;
	virt_uart_reset(&p->uart);
	return 0;
}

static const virt_uart_ops ns_uart_ops={
	.reset=ns_reset_locked,
	.irq_level=ns_irq_level_locked,
	.timeout_ns=ns_timeout_ns,
};

static int ns_create(const virt_device_open*open,virt_device**out){
	ns16550*p;
	virt_device*dev;
	virt_uart_backend backend;
	virt_uart_options options;
	int r;
	if((r=virt_uart_parse_backend(open,&backend)))return r;
	if((r=virt_uart_parse_options(open,true,&options))){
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
	virt_uart_init(&p->uart,&ns_uart_ops,&options,&backend);
	ns_reset_locked(&p->uart);
	*out=dev;
	return 0;
}

static void ns_destroy(virt_device*dev){
	ns16550*p=dev->private;
	if(p)virt_uart_destroy(&p->uart);
}

static int ns_quiesce(virt_device*dev){
	ns16550*p=dev->private;
	if(p)virt_uart_quiesce(&p->uart);
	return 0;
}

static const virt_device_type ns16550_type={
	.name="ns16550",
	.create=ns_create,
	.destroy=ns_destroy,
	.mmio=ns_mmio,
	.status=ns_status,
	.quiesce=ns_quiesce,
	.reset=ns_reset_op,
	.irq=true,
};
REGISTER_VIRT_DEVICE(ns16550_type);
