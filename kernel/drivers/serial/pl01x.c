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
#include<kernel/task/handoff.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/panic.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/irq.h>
#include<kernel/task/task.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/time/timer.h>
#include<kernel/tty/serial.h>
#include<platform.h>
#include<kernel/firmware/acpi-input.h>
#include"pl01x-private.h"
#include"uart-control.h"

static const char*uart_pl010="ARM PrimeCell PL010 UART";
static const char*uart_pl011="ARM PrimeCell PL011 UART";

static bool pl01x_irq_handler(unsigned irq,void*arg);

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
		if(port->dev->acpi){
			const struct acpi_serial_info*info=NULL;
			if(acpi_serial_console(&info)!=0||!info||!info->gsi){
				spinlock_unlock_irqrestore(&port->control_lock,flags);
				return false;
			}
			irq=info->gsi;
			type=info->interrupt_type&1?IRQ_TYPE_EDGE_RISING:IRQ_TYPE_LEVEL_HIGH;
			if(info->interrupt_type&2)
				type=info->interrupt_type&1?IRQ_TYPE_EDGE_FALLING:IRQ_TYPE_LEVEL_LOW;
		}else if(of_irq_get(&port->dev->of,0,&irq,&type)!=0){
			spinlock_unlock_irqrestore(&port->control_lock,flags);
			return false;
		}
		if(irq_register(irq,pl01x_irq_handler,port,"arm-pl01x")!=0){
			spinlock_unlock_irqrestore(&port->control_lock,flags);
			return false;
		}
		port->irq=irq,port->irq_type=type,port->irq_claimed=true;
		if(port->irq_type!=IRQ_TYPE_NONE){
			r=irq_set_type(port->irq,port->irq_type);
			if(unlikely(r!=0)){
				irq_unregister_handler(port->irq,pl01x_irq_handler,port);
				port->irq=IRQ_SPURIOUS,port->irq_claimed=false;
				spinlock_unlock_irqrestore(&port->control_lock,flags);
				return false;
			}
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
	return pl01x_irq_start(port)&&sched_can_block();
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

#define PL01X_FRAME_BITS 10U
#define PL01X_TX_TIMEOUT_MS 20U
#define PL01X_TX_LOCK_TIMEOUT_MS 250U

static uint64_t pl01x_timer_dt_frequency(fdt tree){
	int node;
	uint32_t frequency=0;
	if(unlikely(!tree))return 0;
	node=fdt_node_offset_by_compatible(tree,-1,"arm,armv8-timer");
	if(node<0)node=fdt_node_offset_by_compatible(
		tree,-1,"arm,armv7-timer"
	);
	if(node<0||!fdt_is_enabled(tree,node))return 0;
	if(fdt_getprop_u32(tree,node,"clock-frequency",0,&frequency)!=0)
		return 0;
	return frequency;
}

uint64_t pl01x_counter_frequency_from(uint64_t arch_frequency,fdt tree){
	if(arch_frequency)return arch_frequency;
	uint64_t frequency=pl01x_timer_dt_frequency(tree);
	if(frequency)return frequency;
	if(kern_panic_in_progress())return 0;
	return timer_read_freq();
}

uint64_t pl01x_counter_frequency(void){
#if defined(__aarch64__)
	return pl01x_counter_frequency_from(arm_read_cntfrq(),fdt_address);
#else
	return pl01x_counter_frequency_from(0,fdt_address);
#endif
}

static uint64_t pl01x_counter_read(void){
#if defined(__aarch64__)
	return arm_read_cntpct();
#else
	return timer_read_tick();
#endif
}

static uint64_t pl01x_tx_timeout_ticks(struct pl01x_port*port,size_t length){
	uint64_t baud=port->baud_rate?:PL01X_MIN_BAUD;
	uint64_t frequency=pl01x_counter_frequency();
	uint64_t wire_ms=((uint64_t)length*PL01X_FRAME_BITS*1000U+baud-1U)/baud;
	uint64_t timeout_ms=PL01X_TX_TIMEOUT_MS+wire_ms;
	if(!frequency||timeout_ms>(UINT64_MAX-999U)/frequency)return 0;
	return (frequency*timeout_ms+999U)/1000U;
}

static bool pl01x_tx_control_enabled(struct pl01x_port*port,uint32_t cr){
	if(!(cr&UART01X_CR_UARTEN))return false;
	return !port->pl011||(cr&UART011_CR_TXE)!=0;
}

static bool pl01x_tx_enabled(struct pl01x_port*port){
	if(port->pl011&&!port->mem32)return true;
	uint32_t cr=pl01x_read(port,port->pl011?UART011_CR:UART010_CR);
	return pl01x_tx_control_enabled(port,cr);
}

static uint64_t pl01x_tx_lock_timeout_ticks(void){
	uint64_t frequency=pl01x_counter_frequency();
	if(!frequency)return 0;
	return (frequency*PL01X_TX_LOCK_TIMEOUT_MS+999U)/1000U;
}

static bool pl01x_tx_timed_out(uint64_t start,uint64_t timeout,unsigned*spins){
	if(kern_panic_in_progress())return true;
	if(timeout)return pl01x_counter_read()-start>=timeout;
	return !(*spins)--;
}

static bool pl01x_tx_wait_ready(struct pl01x_port*port,uint32_t mask,
	uint64_t start,uint64_t timeout,unsigned*spins){
	while(pl01x_read(port,UART01X_FR)&mask){
		if(pl01x_tx_timed_out(start,timeout,spins))return false;
		cpu_relax();
	}
	return true;
}

static uint64_t pl01x_log_dropped(device*dev){
	struct pl01x_port*port=dev?dev->data:NULL;
	return port?__atomic_load_n(&port->log_dropped,__ATOMIC_RELAXED):0;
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
	while(!(pl01x_read(port,UART01X_FR)&UART01X_FR_TXFF)&&serial_ring_get(&port->tx,&value)){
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

static bool pl01x_tx_poll(struct pl01x_port*port,uint8_t c){
	uint16_t value;
	uintn_t flags=spinlock_lock_irqsave(&port->tx_lock);
	uint64_t start=pl01x_counter_read(),timeout=pl01x_tx_timeout_ticks(port,SERIAL_RING_SIZE+1U);
	unsigned spins=PL01X_TX_TIMEOUT_MS*100000U;
	while(serial_ring_get(&port->tx,&value)){
		if(!pl01x_tx_wait_ready(port,UART01X_FR_TXFF,start,timeout,&spins)){
			spinlock_unlock_irqrestore(&port->tx_lock,flags);
			return false;
		}
		pl01x_write_char(port,value);
	}
	if(!pl01x_tx_wait_ready(port,UART01X_FR_TXFF,start,timeout,&spins)){
		spinlock_unlock_irqrestore(&port->tx_lock,flags);
		return false;
	}
	pl01x_write_char(port,c);
	spinlock_unlock_irqrestore(&port->tx_lock,flags);
	return true;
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
	uint64_t start,timeout;
	unsigned spins=PL01X_TX_TIMEOUT_MS*100000U;
	if(unlikely(!dev||!(port=dev->data)||!port->base))RET(EINVAL);
	start=pl01x_counter_read(),timeout=pl01x_tx_timeout_ticks(port,SERIAL_RING_SIZE);
	if(pl01x_irq_can_run(port))while(!serial_ring_has_space(&port->tx)){
		if(nonblock)RET(EAGAIN);
		if(pl01x_tx_timed_out(start,timeout,&spins))RET(ETIMEDOUT);
		cpu_relax();
	}else while(pl01x_read(port,UART01X_FR)&UART01X_FR_TXFF){
		if(nonblock)RET(EAGAIN);
		if(pl01x_tx_timed_out(start,timeout,&spins))RET(ETIMEDOUT);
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
	uint64_t start=pl01x_counter_read(),timeout=pl01x_tx_timeout_ticks(port,SERIAL_RING_SIZE);
	unsigned spins=PL01X_TX_TIMEOUT_MS*100000U;
	while(serial_ring_get(&port->tx,&value)){
		if(!pl01x_tx_wait_ready(port,UART01X_FR_TXFF,start,timeout,&spins)){
			spinlock_unlock_irqrestore(&port->tx_lock,flags);
			RET(ETIMEDOUT);
		}
		pl01x_write_char(port,value);
	}
	pl01x_tx_irq(port,false);
	if(!pl01x_tx_wait_ready(port,UART01X_FR_BUSY,start,timeout,&spins)){
		spinlock_unlock_irqrestore(&port->tx_lock,flags);
		RET(ETIMEDOUT);
	}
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
		if(nonblock){
			r=EAGAIN;
			break;
		}
		if((r=sched_handoff_wait(
			&port->rx_event,&port->rx_lock,&flags,0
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
		if(unlikely(nonblock&&(pl01x_read(port,UART01X_FR)&UART01X_FR_TXFF)))ERET(EAGAIN);
		if(unlikely(!pl01x_tx_poll(port,c)))ERET(ETIMEDOUT);
	}
	errno=0;
	return 1;
}

static ssize_t pl01x_log_write(device*dev,const char*str,size_t len){
	struct pl01x_port*port=dev?dev->data:NULL;
	size_t done=0;
	uintn_t flags;
	bool panic=kern_panic_in_progress();
	if(unlikely(!port||!port->base||!str))return -EINVAL;
	if(!panic){
		uint64_t lock_start=pl01x_counter_read();
		uint64_t lock_timeout=pl01x_tx_lock_timeout_ticks();
		unsigned lock_spins=PL01X_TX_TIMEOUT_MS*100000U;
		flags=irq_save();
		while(spinlock_trylock(&port->tx_lock)!=0){
			if(pl01x_tx_timed_out(lock_start,lock_timeout,&lock_spins)){
				irq_restore(flags);
				__atomic_add_fetch(&port->log_dropped,len,__ATOMIC_RELAXED);
				return 0;
			}
			cpu_relax();
		}
		uint64_t start=pl01x_counter_read();
		uint64_t timeout=pl01x_tx_timeout_ticks(port,len);
		unsigned spins=PL01X_TX_TIMEOUT_MS*100000U;
		if(!pl01x_tx_enabled(port))goto not_sent;
		while(done<len){
			if(!pl01x_tx_wait_ready(port,UART01X_FR_TXFF,start,timeout,&spins))goto lost;
			pl01x_write_char(port,(uint8_t)str[done++]);
		}
		if(!pl01x_tx_wait_ready(port,UART01X_FR_BUSY,start,timeout,&spins)||
			!pl01x_tx_enabled(port))goto not_sent;
		spinlock_unlock_irqrestore(&port->tx_lock,flags);
		return (ssize_t)done;
	not_sent:
		__atomic_add_fetch(&port->log_dropped,len,__ATOMIC_RELAXED);
		spinlock_unlock_irqrestore(&port->tx_lock,flags);
		return 0;
	lost:
		if(done<len)__atomic_add_fetch(&port->log_dropped,len-done,__ATOMIC_RELAXED);
		spinlock_unlock_irqrestore(&port->tx_lock,flags);
		return (ssize_t)done;
	}
	if(spinlock_trylock(&port->tx_lock)!=0)return -EAGAIN;
	while(done<len){
		if(pl01x_read(port,UART01X_FR)&UART01X_FR_TXFF)break;
		pl01x_write_char(port,(uint8_t)str[done++]);
	}
	spinlock_unlock(&port->tx_lock);
	return done?((ssize_t)done):-EAGAIN;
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
	const char*name;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)))RET(EINVAL);
	if(unlikely(!dev->res||dev->res->length<=0))RET(ENODEV);
	if(unlikely(dev->res->next))RET(ERANGE);
	port->base=dev->res->base;
	port->dev=dev;
	port->length=dev->res->length;
	port->baud_rate=PL01X_MIN_BAUD;
	if(dev->acpi){
		const struct acpi_serial_info*info=dev->acpi->data;
		if(unlikely(!info||!info->valid))RET(EINVAL);
		if(info->baud)port->baud_rate=info->baud;
		port->pl011=true;
		val=info->size;
		name=uart_pl011;
	}else{
		uint32_t baud=0;
		of_read_u32(&dev->of,"fifo-size",&port->fifo_depth);
		if(!of_read_u32(&dev->of,"current-speed",&baud)&&baud)port->baud_rate=baud;
		if(unlikely(
			dev->of.match->data!=&uart_pl010&&
			dev->of.match->data!=&uart_pl011
		))RET(EINVAL);
		port->pl011=dev->of.match->data==&uart_pl011;
		name=*(const char**)dev->of.match->data;
		if(of_read_u32(&dev->of,"reg-io-width",&val)<0)val=4;
	}
	if(unlikely(dev->res->length<(port->pl011?PL011_REG_END:PL010_REG_END)))RET(ERANGE);
	switch(val){
		case sizeof(uint8_t):port->mem32=false;break;
		case sizeof(uint32_t):port->mem32=true;break;
		default:e_dev_warn(EINVAL,dev,"unsupported reg-io-width %d",val);
	}
	spinlock_init(&port->control_lock);
	spinlock_init(&port->rx_lock);
	spinlock_init(&port->tx_lock);
	mutex_init(&port->configuration_lock,"pl01x-configuration");
	(void)pl01x_initialize_baud(dev);
	device_defer_supplier(dev,NULL,NULL);
	port->rx_event=(wait_queue)wait_queue_initiator("pl01x-rx");
	port->irq=IRQ_SPURIOUS;
	dev_info(
		dev,
		"%s at 0x%"FMT_H64" (0x%"FMT_HN") with %d-bit mode%s",
		name,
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
	.log_write = pl01x_log_write,
	.log_write_panic_safe = true,
	.log_dropped = pl01x_log_dropped,
	.getc = pl01x_getc,
	.tx_wait = pl01x_tx_wait,
	.tx_drain = pl01x_tx_drain,
	.rx_wait = pl01x_rx_wait,
	.rx_event_wait = pl01x_rx_event_wait,
	.rx_event_cancel = pl01x_rx_event_cancel,
	.get_configuration = pl01x_get_configuration,
	.set_configuration = pl01x_set_configuration,
	.get_control = pl01x_get_control,
	.set_control = pl01x_set_control,
};

REGISTER_DRIVER(pl01x);
