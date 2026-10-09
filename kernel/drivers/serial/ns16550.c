/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * National Semiconductor NS16550 UART serial driver
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<errno.h>
#include<limits.h>
#include<stdbool.h>
#include<stddef.h>
#include<libfdt.h>
#include<list.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/irq.h>
#include<kernel/task.h>
#include<kernel/spinlock.h>
#include<kernel/kernel.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/driver/serial.h>
#include<platform.h>
#include"ring.h"

static const char*uart_ns16550="National Semiconductor NS16550 UART";
static const char*uart_jz4780="Ingenic Semiconductor JZ4780 UART";

#define NS16550_RBR      0x00
#define NS16550_THR      0x00
#define NS16550_IER      0x01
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
#define NS16550_IER_RDI  0x01
#define NS16550_IER_THRI 0x02
#define NS16550_IER_RLSI 0x04
#define NS16550_IIR_NONE 0x01
#define NS16550_IIR_ID   0x0e
#define NS16550_IIR_MSI  0x00
#define NS16550_IIR_THRI 0x02
#define NS16550_IIR_RDI  0x04
#define NS16550_IIR_RLSI 0x06
#define NS16550_IIR_BUSY 0x07
#define NS16550_IIR_RTO  0x0c
#define NS16550_LCR_DLAB 0x80
#define NS16550_LSR_DR   0x01
#define NS16550_LSR_OE   0x02
#define NS16550_LSR_PE   0x04
#define NS16550_LSR_FE   0x08
#define NS16550_LSR_BI   0x10
#define NS16550_LSR_THRE 0x20
#define NS16550_LSR_TEMT 0x40
#define NS16550_LSR_ERR  0x80
#define NS16550_LSR_RXERR (NS16550_LSR_OE|NS16550_LSR_PE|\
	NS16550_LSR_FE|NS16550_LSR_BI)
#define NS16550_RX_ERROR BIT(8)

struct ns16550_port{
	uintn_t base;
	device*dev;
	size_t length;
	uint32_t offset;
	uint32_t shift;
	uint32_t width;
	bool irq_claimed;
	bool irq_armed;
	unsigned irq;
	irq_type irq_type;
	uint32_t ier;
	spinlock control_lock;
	spinlock rx_lock;
	spinlock tx_lock;
	wait_queue rx_event;
	serial_ring rx;
	serial_ring tx;
};

static bool ns16550_irq_handler(unsigned irq,void*arg);

static void ns16550_write(struct ns16550_port*port,size_t offset,uint32_t value){
	if(unlikely(!port))return;
	offset*=((size_t)1)<<port->shift;
	void*addr=(uint8_t*)port->base+offset+port->offset;
	switch(port->width){
		case sizeof(uint8_t):mmio_write8(addr,value);break;
		case sizeof(uint32_t):mmio_write32(addr,value);break;
	}
}

static uint32_t ns16550_read(struct ns16550_port*port,size_t offset){
	if(unlikely(!port))return 0;
	offset*=((size_t)1)<<port->shift;
	void*addr=(uint8_t*)port->base+offset+port->offset;
	switch(port->width){
		case sizeof(uint8_t):return mmio_read8(addr);
		case sizeof(uint32_t):return mmio_read32(addr);
	}
	return 0;
}

static bool ns16550_has_reg(struct ns16550_port*port,size_t reg){
	size_t offset;
	if(unlikely(!port||port->offset>port->length))return false;
	offset=reg<<port->shift;
	return offset<=port->length-port->offset&&
		port->width<=port->length-port->offset-offset;
}

static uint32_t ns16550_ier_update(
	struct ns16550_port*port,uint32_t set,uint32_t clear
){
	uint32_t new;
	uintn_t flags=spinlock_lock_irqsave(&port->control_lock);
	new=(port->ier|set)&~clear;
	port->ier=new;
	ns16550_write(port,NS16550_IER,new);
	spinlock_unlock_irqrestore(&port->control_lock,flags);
	return new;
}

static bool ns16550_irq_start(struct ns16550_port*port){
	uintn_t flags;
	irq_type type;
	unsigned irq;
	int r;
	if(unlikely(!port->dev||!irq_is_ready()||!sched_is_enabled()))return false;
	flags=spinlock_lock_irqsave(&port->control_lock);
	if(!port->irq_claimed){
		if(of_irq_get(&port->dev->of,0,&irq,&type)!=0||
		   irq_register(irq,ns16550_irq_handler,port,"ns16550")!=0){
			spinlock_unlock_irqrestore(&port->control_lock,flags);
			return false;
		}
		port->irq=irq,port->irq_type=type,port->irq_claimed=true;
		r=irq_set_type(port->irq,port->irq_type);
		if(unlikely(r!=0)){
			irq_unregister_handler(port->irq,ns16550_irq_handler,port);
			port->irq=IRQ_SPURIOUS,port->irq_claimed=false;
			spinlock_unlock_irqrestore(&port->control_lock,flags);
			return false;
		}
		port->ier=(ns16550_read(port,NS16550_IER)&~NS16550_IER_THRI)|
			NS16550_IER_RDI|NS16550_IER_RLSI;
		ns16550_write(port,NS16550_IER,port->ier);
	}
	if(!port->irq_armed){
		irq_enable(port->irq);
		port->irq_armed=true;
	}
	spinlock_unlock_irqrestore(&port->control_lock,flags);
	return true;
}

static bool ns16550_irq_can_run(struct ns16550_port*port){
	return ns16550_irq_start(port)&&irq_enabled();
}

static uint16_t ns16550_read_char(struct ns16550_port*port,uint32_t lsr){
	uint16_t value=ns16550_read(port,NS16550_RBR);
	if(lsr&NS16550_LSR_RXERR)value|=NS16550_RX_ERROR;
	return value;
}

static void ns16550_rx_service(struct ns16550_port*port){
	bool received=false;
	uint32_t lsr;
	uintn_t flags=spinlock_lock_irqsave(&port->rx_lock);
	unsigned count=SERIAL_RING_SIZE*2;
	while(count--){
		lsr=ns16550_read(port,NS16550_LSR);
		if(!(lsr&NS16550_LSR_DR))break;
		if(serial_ring_put(
			&port->rx,ns16550_read_char(port,lsr)
		))received=true;
	}
	if(received)wait_queue_wake_all(&port->rx_event);
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
}

static void ns16550_tx_irq(struct ns16550_port*port,bool enable){
	ns16550_ier_update(
		port,enable?NS16550_IER_THRI:0,enable?0:NS16550_IER_THRI
	);
}

static bool ns16550_tx_drain_locked(struct ns16550_port*port){
	uint16_t value;
	while((ns16550_read(port,NS16550_LSR)&NS16550_LSR_THRE)&&
	      serial_ring_get(&port->tx,&value))
		ns16550_write(port,NS16550_THR,value);
	return !serial_ring_empty(&port->tx);
}

static void ns16550_tx_service(struct ns16550_port*port){
	uintn_t flags=spinlock_lock_irqsave(&port->tx_lock);
	ns16550_tx_irq(port,ns16550_tx_drain_locked(port));
	spinlock_unlock_irqrestore(&port->tx_lock,flags);
}

static bool ns16550_tx_start(struct ns16550_port*port,uint8_t c){
	bool queued;
	uintn_t flags=spinlock_lock_irqsave(&port->tx_lock);
	queued=serial_ring_put(&port->tx,c);
	if(queued)ns16550_tx_irq(port,ns16550_tx_drain_locked(port));
	spinlock_unlock_irqrestore(&port->tx_lock,flags);
	return queued;
}

static void ns16550_tx_poll(struct ns16550_port*port,uint8_t c){
	uint16_t value;
	uintn_t flags=spinlock_lock_irqsave(&port->tx_lock);
	while(serial_ring_get(&port->tx,&value)){
		while(!(ns16550_read(port,NS16550_LSR)&NS16550_LSR_THRE))cpu_relax();
		ns16550_write(port,NS16550_THR,value);
	}
	while(!(ns16550_read(port,NS16550_LSR)&NS16550_LSR_THRE))cpu_relax();
	ns16550_write(port,NS16550_THR,c);
	spinlock_unlock_irqrestore(&port->tx_lock,flags);
}

static bool ns16550_irq_handler(unsigned irq,void*arg){
	struct ns16550_port*port=arg;
	uint32_t id,iir;
	bool handled=false;
	(void)irq;
	if(unlikely(!port||!port->base))return false;
	for(unsigned pass=0;pass<SERIAL_RING_SIZE;pass++){
		iir=ns16550_read(port,NS16550_IIR);
		if((iir&0x0f)==NS16550_IIR_BUSY){
			handled=true;
			if(ns16550_has_reg(port,NS16550_USR))
				(void)ns16550_read(port,NS16550_USR);
			continue;
		}
		if(iir&NS16550_IIR_NONE)break;
		handled=true;
		id=iir&NS16550_IIR_ID;
		switch(id){
			case NS16550_IIR_RDI:
			case NS16550_IIR_RLSI:
			case NS16550_IIR_RTO:
				ns16550_rx_service(port);
				break;
			case NS16550_IIR_THRI:
				ns16550_tx_service(port);
				break;
			case NS16550_IIR_MSI:
				(void)ns16550_read(port,NS16550_MSR);
				break;
			default:
				(void)ns16550_read(port,NS16550_LSR);
				break;
		}
	}
	return handled;
}

static int ns16550_tx_wait(device*dev,bool nonblock){
	struct ns16550_port*port;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)||port->base==0))RET(EINVAL);
	if(ns16550_irq_can_run(port))while(!serial_ring_has_space(&port->tx)){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}else while(!(ns16550_read(port,NS16550_LSR)&NS16550_LSR_THRE)){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	RET(0);
}

static int ns16550_tx_drain(device*dev){
	struct ns16550_port*port;
	uint16_t value;
	uintn_t flags;
	if(unlikely(!dev||!(port=dev->data)||!port->base))RET(EINVAL);
	flags=spinlock_lock_irqsave(&port->tx_lock);
	while(serial_ring_get(&port->tx,&value)){
		while(!(ns16550_read(port,NS16550_LSR)&NS16550_LSR_THRE))cpu_relax();
		ns16550_write(port,NS16550_THR,value);
	}
	ns16550_tx_irq(port,false);
	while(!(ns16550_read(port,NS16550_LSR)&NS16550_LSR_TEMT))cpu_relax();
	spinlock_unlock_irqrestore(&port->tx_lock,flags);
	return 0;
}

static int ns16550_rx_wait(device*dev,bool nonblock){
	struct ns16550_port*port;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)||port->base==0))RET(EINVAL);
	if(!serial_ring_empty(&port->rx))RET(0);
	if(ns16550_irq_can_run(port))while(serial_ring_empty(&port->rx)){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}else while(!(ns16550_read(port,NS16550_LSR)&NS16550_LSR_DR)){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	RET(0);
}

static int ns16550_rx_event_wait(device*dev,bool nonblock){
	struct ns16550_port*port;
	uintn_t flags;
	int r=0;
	if(unlikely(!dev))RET(EINVAL);
	if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED)RET(ENODEV);
	if(unlikely(!(port=dev->data)||!port->base))RET(EINVAL);
	if(unlikely(!ns16550_irq_can_run(port)))RET(ENOTSUP);
	flags=spinlock_lock_irqsave(&port->rx_lock);
	for(;;){
		if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED){
			r=ENODEV;
			break;
		}
		if(!serial_ring_empty(&port->rx))break;
		if(nonblock){r=EAGAIN;break;}
		if((r=wait_queue_wait_guarded_irqsave(
			&port->rx_event,&port->rx_lock,&flags
		))!=0)break;
	}
	if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED)r=ENODEV;
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	return r;
}

static void ns16550_rx_event_cancel(device*dev){
	struct ns16550_port*port=dev?dev->data:NULL;
	if(!port)return;
	uintn_t flags=spinlock_lock_irqsave(&port->rx_lock);
	wait_queue_wake_all(&port->rx_event);
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
}

static int ns16550_putc(device*dev,bool nonblock,uint8_t c){
	int r;
	struct ns16550_port*port;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)||port->base==0))ERET(EINVAL);
	if(ns16550_irq_can_run(port)){
		if(unlikely((r=ns16550_tx_wait(dev,nonblock))!=0))return -r;
		if(unlikely(!ns16550_tx_start(port,c)))ERET(EAGAIN);
	}else{
		if(unlikely(nonblock&&
		   !(ns16550_read(port,NS16550_LSR)&NS16550_LSR_THRE)))ERET(EAGAIN);
		ns16550_tx_poll(port,c);
	}
	errno=0;
	return 1;
}

static int ns16550_getc(device*dev,bool nonblock,uint8_t*c){
	int r;
	uint16_t value;
	uint32_t lsr;
	uintn_t flags;
	struct ns16550_port*port;
	if(unlikely(!c))ERET(EINVAL);
	*c=0;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)||port->base==0))ERET(EINVAL);
	retry:
	if(unlikely((r=ns16550_rx_wait(dev,nonblock))!=0))return -r;
	flags=spinlock_lock_irqsave(&port->rx_lock);
	if(!serial_ring_get(&port->rx,&value)){
		lsr=ns16550_read(port,NS16550_LSR);
		if(unlikely(!(lsr&NS16550_LSR_DR))){
			spinlock_unlock_irqrestore(&port->rx_lock,flags);
			if(nonblock)ERET(EAGAIN);
			goto retry;
		}
		value=ns16550_read_char(port,lsr);
	}
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	if(unlikely(value&NS16550_RX_ERROR))ERET(EIO);
	*c=value;
	errno=0;
	return 1;
}

static int ns16550_probe(device*dev){
	size_t last;
	uint32_t lcr;
	struct ns16550_port*port;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)))RET(EINVAL);
	if(unlikely(!dev->res||dev->res->length<=0))RET(ENODEV);
	if(unlikely(dev->res->next||dev->res->length<1))RET(ERANGE);
	port->base=dev->res->base,port->length=dev->res->length;
	port->dev=dev;
	if(unlikely(
		dev->of.match->data!=&uart_jz4780&&
		dev->of.match->data!=&uart_ns16550
	))RET(EINVAL);
	of_read_u32(&dev->of,"reg-offset",&port->offset);
	of_read_u32(&dev->of,"reg-shift",&port->shift);
	if(of_read_u32(&dev->of,"reg-io-width",&port->width)<0)port->width=4;
	switch(port->width){
		case sizeof(uint8_t):case sizeof(uint32_t):break;
		default:e_dev_warn(EINVAL,dev,"unsupported reg-io-width %d",port->width);
	}
	if(unlikely(port->shift>=sizeof(size_t)*CHAR_BIT-5))RET(ERANGE);
	last=(size_t)NS16550_MSR<<port->shift;
	if(unlikely(port->offset>port->length||last>port->length-port->offset||
	   port->width>port->length-port->offset-last))RET(ERANGE);
	spinlock_init(&port->control_lock);
	spinlock_init(&port->rx_lock);
	spinlock_init(&port->tx_lock);
	port->rx_event=(wait_queue)wait_queue_initiator("ns16550-rx");
	lcr=ns16550_read(port,NS16550_LCR);
	if(unlikely(lcr&NS16550_LCR_DLAB))
		 ns16550_write(port,NS16550_LCR,lcr&~NS16550_LCR_DLAB);
	port->irq=IRQ_SPURIOUS;
	dev_info(
		dev,
		"%s at 0x%"FMT_HN" with %d-bit mode%s",
		*(const char**)dev->of.match->data,
		port->base,port->width*8,
		port->irq_claimed?" and interrupt support":""
	);
	RET(0);
}

static of_match ns16550_of_match[]={
	{"ns16550",&uart_ns16550},
	{"ns16550a",&uart_ns16550},
	{"snps,dw-apb-uart",&uart_ns16550},
	{"nvidia,tegra20-uart",&uart_ns16550},
	{"ingenic,jz4780-uart",&uart_jz4780},
	{NULL,NULL},
};

static serial_driver ns16550={
	.driver = {
		.id        = "ns16550",
		.name      = "National Semiconductor NS16550 UART",
		.type      = DRIVER_SERIAL,
		.probe     = ns16550_probe,
		.data_size = sizeof(struct ns16550_port),
		.of        = ns16550_of_match,
		.features  = {
			.mmio = true,
			.early = true,
			.console = true,
			.logger = true,
			.translatable = true,
		},
	},
	.tty = {
		.name_prefix = "ttyS",
		.index = 0,
		.major = 4,
		.minor = 64,
		.count = 1,
	},
	.putc = ns16550_putc,
	.getc = ns16550_getc,
	.tx_wait = ns16550_tx_wait,
	.tx_drain = ns16550_tx_drain,
	.rx_wait = ns16550_rx_wait,
	.rx_event_wait = ns16550_rx_event_wait,
	.rx_event_cancel = ns16550_rx_event_cancel,
};

REGISTER_DRIVER(ns16550);
