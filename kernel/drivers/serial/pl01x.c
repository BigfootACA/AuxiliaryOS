/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM PrimeCell PL011 UART serial driver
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

#define UART01X_DR          0x00
#define UART01X_RSR         0x04
#define UART01X_ECR         0x04
#define UART010_CR          0x14
#define UART01X_FR          0x18
#define UART010_IIR         0x1c
#define UART010_ICR         0x1c
#define UART011_IMSC        0x38
#define UART011_RIS         0x3c
#define UART011_ICR         0x44

#define UART01X_FR_TXFF     BIT(5)
#define UART01X_FR_RXFE     BIT(4)
#define UART01X_FR_BUSY     BIT(3)
#define UART01X_RSR_ERROR   0x0f
#define UART011_DR_ERROR    0x0f00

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

static const char*uart_pl010="ARM PrimeCell PL010 UART";
static const char*uart_pl011="ARM PrimeCell PL011 UART";

struct pl01x_port{
	uintn_t base;
	device*dev;
	bool mem32;
	bool pl011;
	bool irq_claimed;
	bool irq_armed;
	unsigned irq;
	irq_type irq_type;
	uint32_t irq_mask;
	spinlock control_lock;
	spinlock rx_lock;
	spinlock tx_lock;
	wait_queue rx_event;
	serial_ring rx;
	serial_ring tx;
};

static bool pl01x_irq_handler(unsigned irq,void*arg);

static uint32_t pl01x_read(struct pl01x_port*port,size_t offset){
	void*addr=(uint8_t*)port->base+offset;
	return port->mem32?mmio_read32(addr):mmio_read8(addr);
}

static void pl01x_write(struct pl01x_port*port,size_t offset,uint32_t value){
	void*addr=(uint8_t*)port->base+offset;
	if(port->mem32)mmio_write32(addr,value);
	else mmio_write8(addr,value);
}

static uint32_t pl01x_irq_mask_update(
	struct pl01x_port*port,uint32_t set,uint32_t clear
){
	uint32_t new;
	uintn_t flags=spinlock_lock_irqsave(&port->control_lock);
	new=(port->irq_mask|set)&~clear;
	port->irq_mask=new;
	pl01x_write(port,port->pl011?UART011_IMSC:UART010_CR,new);
	spinlock_unlock_irqrestore(&port->control_lock,flags);
	return new;
}

static bool pl01x_irq_start(struct pl01x_port*port){
	uintn_t flags;
	irq_type type;
	unsigned irq;
	int r;
	if(unlikely(!port->dev||!irq_is_ready()||!sched_is_enabled()))return false;
	flags=spinlock_lock_irqsave(&port->control_lock);
	if(!port->irq_claimed){
		if(of_irq_get(&port->dev->of,0,&irq,&type)!=0||
		   irq_register(irq,pl01x_irq_handler,port,"arm-pl01x")!=0){
			spinlock_unlock_irqrestore(&port->control_lock,flags);
			return false;
		}
		port->irq=irq,port->irq_type=type,port->irq_claimed=true;
		r=irq_set_type(port->irq,port->irq_type);
		if(unlikely(r!=0)){
			irq_unregister_handler(port->irq,pl01x_irq_handler,port);
			port->irq=IRQ_SPURIOUS,port->irq_claimed=false;
			spinlock_unlock_irqrestore(&port->control_lock,flags);
			return false;
		}
		if(port->pl011){
			port->irq_mask=(pl01x_read(port,UART011_IMSC)&~UART011_IRQ_ALL)|
				UART011_RX_IRQS;
			pl01x_write(port,UART011_IMSC,port->irq_mask);
		}else{
			port->irq_mask=(pl01x_read(port,UART010_CR)&
				~(UART010_CR_TIE|UART010_CR_MSIE))|
				UART010_CR_RIE|UART010_CR_RTIE;
			pl01x_write(port,UART010_CR,port->irq_mask);
		}
	}
	if(!port->irq_armed){
		irq_enable(port->irq);
		port->irq_armed=true;
	}
	spinlock_unlock_irqrestore(&port->control_lock,flags);
	return true;
}

static bool pl01x_irq_can_run(struct pl01x_port*port){
	return pl01x_irq_start(port)&&irq_enabled();
}

static uint16_t pl01x_read_char(struct pl01x_port*port){
	uint32_t data=pl01x_read(port,UART01X_DR);
	uint32_t error=port->pl011?
		(port->mem32?data&UART011_DR_ERROR:0):
		pl01x_read(port,UART01X_RSR)&UART01X_RSR_ERROR;
	if(unlikely(error))pl01x_write(port,UART01X_ECR,0xffffffffU);
	return (uint8_t)data|(error?PL01X_RX_ERROR:0);
}

static void pl01x_write_char(struct pl01x_port*port,uint8_t c){
	pl01x_write(port,UART01X_DR,c);
}

static void pl01x_rx_service(struct pl01x_port*port){
	bool received=false;
	uintn_t flags=spinlock_lock_irqsave(&port->rx_lock);
	unsigned count=SERIAL_RING_SIZE*2;
	while(count--&&!(pl01x_read(port,UART01X_FR)&UART01X_FR_RXFE)){
		if(serial_ring_put(&port->rx,pl01x_read_char(port)))received=true;
	}
	if(received)wait_queue_wake_all(&port->rx_event);
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
}

static void pl01x_tx_irq(struct pl01x_port*port,bool enable){
	uint32_t bit=port->pl011?UART011_TXIM:UART010_CR_TIE;
	pl01x_irq_mask_update(port,enable?bit:0,enable?0:bit);
}

static bool pl01x_tx_drain_locked(struct pl01x_port*port){
	uint16_t value;
	while(!(pl01x_read(port,UART01X_FR)&UART01X_FR_TXFF)&&
	      serial_ring_get(&port->tx,&value)){
		pl01x_write_char(port,value);
	}
	return !serial_ring_empty(&port->tx);
}

static void pl01x_tx_service(struct pl01x_port*port){
	uintn_t flags=spinlock_lock_irqsave(&port->tx_lock);
	/* Empty level interrupts do not necessarily assert when first enabled. */
	pl01x_tx_irq(port,pl01x_tx_drain_locked(port));
	spinlock_unlock_irqrestore(&port->tx_lock,flags);
}

static bool pl01x_tx_start(struct pl01x_port*port,uint8_t c){
	bool queued;
	uintn_t flags=spinlock_lock_irqsave(&port->tx_lock);
	queued=serial_ring_put(&port->tx,c);
	if(queued)pl01x_tx_irq(port,pl01x_tx_drain_locked(port));
	spinlock_unlock_irqrestore(&port->tx_lock,flags);
	return queued;
}

static void pl01x_tx_poll(struct pl01x_port*port,uint8_t c){
	uint16_t value;
	uintn_t flags=spinlock_lock_irqsave(&port->tx_lock);
	while(serial_ring_get(&port->tx,&value)){
		while(pl01x_read(port,UART01X_FR)&UART01X_FR_TXFF)cpu_relax();
		pl01x_write_char(port,value);
	}
	while(pl01x_read(port,UART01X_FR)&UART01X_FR_TXFF)cpu_relax();
	pl01x_write_char(port,c);
	spinlock_unlock_irqrestore(&port->tx_lock,flags);
}

static bool pl01x_irq_handler(unsigned irq,void*arg){
	struct pl01x_port*port=arg;
	uint32_t mask,status;
	bool handled=false;
	(void)irq;
	if(unlikely(!port||!port->base))return false;
	if(port->pl011){
		for(unsigned pass=0;pass<SERIAL_RING_SIZE;pass++){
			mask=__atomic_load_n(&port->irq_mask,__ATOMIC_RELAXED);
			status=pl01x_read(port,UART011_RIS)&mask&UART011_IRQ_ALL;
			if(!status)break;
			handled=true;
			/* RX, timeout and TX are level conditions cleared by service. */
			pl01x_write(port,UART011_ICR,status&~UART011_LEVEL_IRQS);
			if(status&UART011_RX_IRQS)pl01x_rx_service(port);
			if(status&UART011_TXIM)pl01x_tx_service(port);
		}
		return handled;
	}
	status=pl01x_read(port,UART010_IIR);
	if(!status)return false;
	if(status&(UART010_IIR_RTIS|UART010_IIR_RIS)){
		pl01x_rx_service(port);
		handled=true;
	}
	if(status&UART010_IIR_TIS){
		pl01x_tx_service(port);
		handled=true;
	}
	if(status&UART010_IIR_MIS){
		pl01x_write(port,UART010_ICR,0);
		handled=true;
	}
	return handled;
}

static int pl01x_tx_wait(device*dev,bool nonblock){
	struct pl01x_port*port;
	if(unlikely(!dev||!(port=dev->data)||!port->base))RET(EINVAL);
	if(pl01x_irq_can_run(port))while(!serial_ring_has_space(&port->tx)){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}else while(pl01x_read(port,UART01X_FR)&UART01X_FR_TXFF){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	RET(0);
}

static int pl01x_tx_drain(device*dev){
	struct pl01x_port*port;
	uint16_t value;
	uintn_t flags;
	if(unlikely(!dev||!(port=dev->data)||!port->base))RET(EINVAL);
	flags=spinlock_lock_irqsave(&port->tx_lock);
	while(serial_ring_get(&port->tx,&value)){
		while(pl01x_read(port,UART01X_FR)&UART01X_FR_TXFF)cpu_relax();
		pl01x_write_char(port,value);
	}
	pl01x_tx_irq(port,false);
	while(pl01x_read(port,UART01X_FR)&UART01X_FR_BUSY)cpu_relax();
	spinlock_unlock_irqrestore(&port->tx_lock,flags);
	return 0;
}

static int pl01x_rx_wait(device*dev,bool nonblock){
	struct pl01x_port*port;
	if(unlikely(!dev||!(port=dev->data)||!port->base))RET(EINVAL);
	if(!serial_ring_empty(&port->rx))RET(0);
	if(pl01x_irq_can_run(port))while(serial_ring_empty(&port->rx)){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}else while(pl01x_read(port,UART01X_FR)&UART01X_FR_RXFE){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	RET(0);
}

static int pl01x_rx_event_wait(device*dev,bool nonblock){
	struct pl01x_port*port;
	uintn_t flags;
	int r=0;
	if(unlikely(!dev))RET(EINVAL);
	if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED)RET(ENODEV);
	if(unlikely(!(port=dev->data)||!port->base))RET(EINVAL);
	if(unlikely(!pl01x_irq_can_run(port)))RET(ENOTSUP);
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

static void pl01x_rx_event_cancel(device*dev){
	struct pl01x_port*port=dev?dev->data:NULL;
	if(!port)return;
	uintn_t flags=spinlock_lock_irqsave(&port->rx_lock);
	wait_queue_wake_all(&port->rx_event);
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
}

static int pl01x_putc(device*dev,bool nonblock,uint8_t c){
	int r;
	struct pl01x_port*port;
	if(unlikely(!dev||!(port=dev->data)||!port->base))ERET(EINVAL);
	if(pl01x_irq_can_run(port)){
		if(unlikely((r=pl01x_tx_wait(dev,nonblock))!=0))return -r;
		if(unlikely(!pl01x_tx_start(port,c)))ERET(EAGAIN);
	}else{
		if(unlikely(nonblock&&
		   (pl01x_read(port,UART01X_FR)&UART01X_FR_TXFF)))ERET(EAGAIN);
		pl01x_tx_poll(port,c);
	}
	errno=0;
	return 1;
}

static int pl01x_getc(device*dev,bool nonblock,uint8_t*c){
	int r;
	uint16_t ret;
	uintn_t flags;
	struct pl01x_port*port;
	if(unlikely(!c))ERET(EINVAL);
	*c=0;
	if(unlikely(!dev||!(port=dev->data)||!port->base))ERET(EINVAL);
	retry:
	if(unlikely((r=pl01x_rx_wait(dev,nonblock))!=0))return -r;
	flags=spinlock_lock_irqsave(&port->rx_lock);
	if(!serial_ring_get(&port->rx,&ret)){
		if(unlikely(pl01x_read(port,UART01X_FR)&UART01X_FR_RXFE)){
			spinlock_unlock_irqrestore(&port->rx_lock,flags);
			if(nonblock)ERET(EAGAIN);
			goto retry;
		}
		ret=pl01x_read_char(port);
	}
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	if(unlikely(ret&PL01X_RX_ERROR))ERET(EIO);
	*c=ret;
	errno=0;
	return 1;
}

static int pl01x_probe(device*dev){
	uint32_t val=0;
	struct pl01x_port*port;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)))RET(EINVAL);
	if(unlikely(!dev->res||dev->res->length<=0))RET(ENODEV);
	if(unlikely(dev->res->next))RET(ERANGE);
	port->base=dev->res->base;
	port->dev=dev;
	if(unlikely(
		dev->of.match->data!=&uart_pl010&&
		dev->of.match->data!=&uart_pl011
	))RET(EINVAL);
	port->pl011=dev->of.match->data==&uart_pl011;
	if(unlikely(dev->res->length<(port->pl011?PL011_REG_END:PL010_REG_END)))RET(ERANGE);
	if(of_read_u32(&dev->of,"reg-io-width",&val)<0)val=4;
	switch(val){
		case sizeof(uint8_t):port->mem32=false;break;
		case sizeof(uint32_t):port->mem32=true;break;
		default:e_dev_warn(EINVAL,dev,"unsupported reg-io-width %d",val);
	}
	spinlock_init(&port->control_lock);
	spinlock_init(&port->rx_lock);
	spinlock_init(&port->tx_lock);
	port->rx_event=(wait_queue)wait_queue_initiator("pl01x-rx");
	port->irq=IRQ_SPURIOUS;
	dev_info(
		dev,
		"%s at 0x%"FMT_H64" (0x%"FMT_HN") with %d-bit mode%s",
		*(const char**)dev->of.match->data,
		dev->res->real,port->base,port->mem32?32:8,
		port->irq_claimed?" and interrupt support":""
	);
	RET(0);
}

static of_match pl01x_of_match[]={
	{"arm,pl010",&uart_pl010},
	{"arm,pl011",&uart_pl011},
	{NULL,NULL},
};

static serial_driver pl01x={
	.driver = {
		.id        = "arm-pl01x",
		.name      = "ARM PrimeCell PL010/PL011 UART",
		.type      = DRIVER_SERIAL,
		.probe     = pl01x_probe,
		.data_size = sizeof(struct pl01x_port),
		.of        = pl01x_of_match,
		.features  = {
			.mmio = true,
			.early = true,
			.console = true,
			.logger = true,
			.translatable = true,
		},
	},
	.tty = {
		.name_prefix = "ttyAMA",
		.index = 0,
		.major = 204,
		.minor = 64,
		.count = 1,
	},
	.putc = pl01x_putc,
	.getc = pl01x_getc,
	.tx_wait = pl01x_tx_wait,
	.tx_drain = pl01x_tx_drain,
	.rx_wait = pl01x_rx_wait,
	.rx_event_wait = pl01x_rx_event_wait,
	.rx_event_cancel = pl01x_rx_event_cancel,
};

REGISTER_DRIVER(pl01x);
