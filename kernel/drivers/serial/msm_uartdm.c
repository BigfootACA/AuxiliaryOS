/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm MSM UART DM serial driver
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<errno.h>
#include<limits.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/irq.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/task/handoff.h>
#include<kernel/task/task.h>
#include<kernel/tty/serial.h>
#include<platform.h>
#include"uart-control.h"
#include"msm-uartdm-private.h"

const uartdm_desc uartdm_v1_1={.name="Qualcomm MSM UART DM v1.1",.version=UARTDM_1P1};
const uartdm_desc uartdm_v1_2={.name="Qualcomm MSM UART DM v1.2",.version=UARTDM_1P2};
const uartdm_desc uartdm_v1_3={.name="Qualcomm MSM UART DM v1.3",.version=UARTDM_1P3};
const uartdm_desc uartdm_v1_4={.name="Qualcomm MSM UART DM v1.4",.version=UARTDM_1P4};
static const uartdm_desc uartdm_legacy={.name="Qualcomm MSM UART",.version=UARTDM_LEGACY};

static void uartdm_try_irq(uartdm_port*port);
static int uartdm_rx_wait(device*dev,bool nonblock);
static int uartdm_putc_poll(uartdm_port*port,bool nonblock,uint8_t value);

static int uartdm_pio_char(uartdm_port*port,bool nonblock,uint8_t value){
	if(port->console_owned||port->early_configured||!port->irq_running)
		return uartdm_putc_poll(port,nonblock,value);
	for(unsigned i=0;i<UARTDM_WAIT_LOOPS&&!serial_ring_has_space(&port->tx);i++){
		if(nonblock)return EAGAIN;
		cpu_relax();
	}
	if(!serial_ring_put(&port->tx,value))return EAGAIN;
	uartdm_tx_kick(port);
	return 0;
}

static bool uartdm_chosen_console(device*dev){
	const char*value;
	char path[256];
	int chosen,length,node;
	unsigned at=0;
	fdt tree;
	if(!dev||(tree=device_get_fdt(dev))==NULL)return false;
	if((chosen=fdt_path_offset(tree,"/chosen"))<0)return false;
	value=fdt_getprop(tree,chosen,"stdout-path",&length);
	if(!value)value=fdt_getprop(tree,chosen,"linux,stdout-path",&length);
	if(!value||length<=0)return false;
	while(at+1<sizeof(path)&&at<(unsigned)length-1U&&value[at]&&value[at]!=':'){
		path[at]=value[at];
		at++;
	}
	path[at]=0;
	if(!at)return false;
	node=fdt_path_offset(tree,path);
	if(node<0&&path[0]=='&')node=fdt_path_offset(tree,path+1);
	return node>=0&&node==dev->of.node;
}

static bool uartdm_is_console(device*dev){
	if(!dev)return false;
	return dev->features.early||uartdm_chosen_console(dev);
}

static int uartdm_wait_ready(uartdm_port*port,uint32_t mask,bool nonblock){
	for(unsigned i=0;i<UARTDM_WAIT_LOOPS;i++){
		if(uartdm_read(port,UARTDM_SR)&mask)return 0;
		if(nonblock)return EAGAIN;
		cpu_relax();
	}
	return ETIMEDOUT;
}

static int uartdm_putc_poll(uartdm_port*port,bool nonblock,uint8_t value){
	if(!__atomic_load_n(&port->resources_on,__ATOMIC_ACQUIRE))return ENODEV;
	if(__atomic_load_n(&port->broken,__ATOMIC_ACQUIRE))return EIO;
	uint32_t sr=uartdm_read(port,UARTDM_SR);
	if(!(sr&UARTDM_SR_TX_EMPTY)&&
		!(uartdm_read(port,UARTDM_ISR)&UARTDM_ISR_TX_READY)){
		if(nonblock)return EAGAIN;
		int r=uartdm_wait_ready(port,UARTDM_SR_TX_EMPTY,false);
		if(r){
			if(r==ETIMEDOUT)
				__atomic_store_n(&port->broken,true,__ATOMIC_RELEASE);
			return r;
		}
	}
	uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_RESET_TX_READY);
	uartdm_write(port,UARTDM_NCF_TX,1);
	uartdm_write(port,UARTDM_TF,value);
	return 0;
}

static int uartdm_putc_inner(device*dev,bool nonblock,uint8_t value){
	uartdm_port*port;
	int r;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)||!port->io.ptr))ERET(EINVAL);
	if(!__atomic_load_n(&port->resources_on,__ATOMIC_ACQUIRE))ERET(ENODEV);
	if(__atomic_load_n(&port->broken,__ATOMIC_ACQUIRE))ERET(EIO);
	uartdm_try_irq(port);
	/* The console and earlycon paths never enqueue or arm TX interrupts. */
	if(port->console_owned||port->early_configured||!port->irq_running){
		if((r=uartdm_putc_poll(port,nonblock,value))!=0)return -r;
		errno=0;
		return 1;
	}
	if(!serial_ring_has_space(&port->tx)){
		if(nonblock)ERET(EAGAIN);
		for(unsigned i=0;i<UARTDM_WAIT_LOOPS&&!serial_ring_has_space(&port->tx);i++)
			cpu_relax();
		if(!serial_ring_has_space(&port->tx)){
			__atomic_store_n(&port->broken,true,__ATOMIC_RELEASE);
			ERET(ETIMEDOUT);
		}
	}
	if(!serial_ring_put(&port->tx,value))ERET(EAGAIN);
	uartdm_tx_kick(port);
	errno=0;
	return 1;
}

int uartdm_putc(device*dev,bool nonblock,uint8_t value){
	uartdm_port*port;
	bool task_writer;
	int result;
	if(unlikely(!dev||!dev->driver||dev->driver->type!=DRIVER_SERIAL||
		!(port=dev->data)||!port->io.ptr))ERET(EINVAL);
	task_writer=((serial_driver*)dev->driver)->task_write!=NULL;
	if(task_writer&&mutex_trylock(&port->tx_write_lock))ERET(EAGAIN);
	result=uartdm_putc_inner(dev,nonblock,value);
	if(task_writer)mutex_unlock(&port->tx_write_lock);
	return result;
}

static ssize_t uartdm_write_data_inner(
	device*dev,bool nonblock,uint8_t*str,size_t len,uint32_t flags
){
	uartdm_port*port;
	size_t done=0;
	int r;
	if(unlikely(!dev||!(port=dev->data)||!port->io.ptr||!str))ERET(EINVAL);
	uartdm_try_irq(port);
	while(done<len){
		size_t run=0;
		bool onlcr=has_bit(flags,SERIAL_WRITE_ONLCR);
		while(done+run<len){
			uint8_t value=str[done+run];
			if(onlcr&&value=='\n'&&(done+run==0||str[done+run-1]!='\r'))break;
			run++;
		}
		if(run){
			size_t offset=0;
			while(offset<run){
				size_t chunk=run-offset;
				size_t moved=0;
				if(chunk>=UARTDM_TX_DMA_MIN&&port->dma_enabled){
					r=uartdm_tx_drain(dev);
					if(r)return done?(ssize_t)done:-r;
					r=uartdm_dma_tx(port,str+done+offset,chunk,&moved);
					if(r==0&&moved){
						offset+=moved;
						continue;
					}
					if(moved)offset+=moved;
					if(port->tx_dma_submitted){
						if(!r)r=EIO;
						done+=offset;
						return done?(ssize_t)done:-r;
					}
				}
				if((r=uartdm_pio_char(port,nonblock,str[done+offset]))!=0){
					if(done+offset)done+=offset;
					return done? (ssize_t)done : -r;
				}
				port->tx_pio_bytes++;
				offset++;
			}
			done+=run;
			continue;
		}
		if((r=uartdm_pio_char(port,nonblock,'\r'))!=0)return done?(ssize_t)done:-r;
		port->tx_pio_bytes++;
		if((r=uartdm_pio_char(port,nonblock,str[done]))!=0)
			return done?(ssize_t)done:-r;
		port->tx_pio_bytes++;
		done++;
	}
	errno=0;
	return (ssize_t)done;
}

ssize_t uartdm_write_data(
	device*dev,bool nonblock,uint8_t*str,size_t len,uint32_t flags
){
	uartdm_port*port;
	ssize_t result;
	int r;
	if(unlikely(!dev||!(port=dev->data)||!port->io.ptr||!str))ERET(EINVAL);
	r=nonblock?mutex_trylock(&port->tx_write_lock):
		mutex_lock(&port->tx_write_lock);
	if(r)ERET(nonblock?EAGAIN:r);
	result=uartdm_write_data_inner(dev,nonblock,str,len,flags);
	mutex_unlock(&port->tx_write_lock);
	return result;
}

int uartdm_getc(device*dev,bool nonblock,uint8_t*value){
	uartdm_port*port;
	uint16_t received;
	int r;
	if(unlikely(!dev||!(port=dev->data)||!value||!port->io.ptr))ERET(EINVAL);
	uartdm_try_irq(port);
	for(;;){
		if(serial_ring_get(&port->rx,&received))break;
		uartdm_rx_poll(port);
		if(serial_ring_get(&port->rx,&received))break;
		if(nonblock)ERET(EAGAIN);
		if(port->irq_running)r=uartdm_rx_event_wait(dev,false);
		else r=uartdm_rx_wait(dev,false);
		if(r)return -r;
	}
	if(received&(UARTDM_RX_ERROR|UARTDM_RX_PARITY|UARTDM_RX_BREAK))ERET(EIO);
	*value=(uint8_t)received;
	errno=0;
	return 1;
}

int uartdm_tx_wait(device*dev,bool nonblock){
	uartdm_port*port;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)||!port->io.ptr))RET(EINVAL);
	if(!__atomic_load_n(&port->resources_on,__ATOMIC_ACQUIRE))RET(ENODEV);
	if(__atomic_load_n(&port->broken,__ATOMIC_ACQUIRE))RET(EIO);
	if(port->console_owned||port->early_configured||!port->irq_running){
		for(unsigned i=0;i<UARTDM_WAIT_LOOPS;i++){
			if(uartdm_read(port,UARTDM_SR)&UARTDM_SR_TX_READY)RET(0);
			if(nonblock)RET(EAGAIN);
			cpu_relax();
		}
		__atomic_store_n(&port->broken,true,__ATOMIC_RELEASE);
		RET(ETIMEDOUT);
	}
	for(unsigned i=0;i<UARTDM_WAIT_LOOPS;i++){
		if(serial_ring_has_space(&port->tx))RET(0);
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	__atomic_store_n(&port->broken,true,__ATOMIC_RELEASE);
	RET(ETIMEDOUT);
}

int uartdm_tx_drain(device*dev){
	uartdm_port*port;
	uintn_t flags;
	if(unlikely(!dev||!(port=dev->data)||!port->io.ptr))RET(EINVAL);
	flags=spinlock_lock_irqsave(&port->tx_lock);
	(void)uartdm_tx_drain_locked(port);
	port->imr&=~UARTDM_IMR_TXLEV;
	uartdm_write(port,UARTDM_IMR,port->imr);
	int r=uartdm_wait_ready(port,UARTDM_SR_TX_EMPTY,false);
	spinlock_unlock_irqrestore(&port->tx_lock,flags);
	return r;
}

static int uartdm_rx_wait(device*dev,bool nonblock){
	uartdm_port*port;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)||!port->io.ptr))RET(EINVAL);
	for(;;){
		if(!serial_ring_empty(&port->rx))RET(0);
		uartdm_rx_poll(port);
		if(!serial_ring_empty(&port->rx))RET(0);
		if(nonblock)RET(EAGAIN);
		if(port->irq_running)return uartdm_rx_event_wait(dev,false);
		cpu_relax();
	}
}

int uartdm_rx_event_wait(device*dev,bool nonblock){
	uartdm_port*port;
	uintn_t flags;
	int r=0;
	if(unlikely(!dev))RET(EINVAL);
	if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED)RET(ENODEV);
	if(unlikely(!(port=dev->data)||!port->io.ptr))RET(EINVAL);
	if(unlikely(!port->irq_running))RET(ENOTSUP);
	flags=spinlock_lock_irqsave(&port->rx_lock);
	for(;;){
		if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED){
			r=ENODEV;
			break;
		}
		if(port->rx_cancelled){
			port->rx_cancelled=false;
			r=ECANCELED;
			break;
		}
		if(!serial_ring_empty(&port->rx))break;
		if(nonblock){r=EAGAIN;break;}
		if((r=sched_handoff_wait(&port->rx_event,&port->rx_lock,&flags,0))!=0)
			break;
	}
	if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED)r=ENODEV;
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	return r;
}

void uartdm_rx_event_cancel(device*dev){
	uartdm_port*port=dev?dev->data:NULL;
	uintn_t flags;
	if(!port)return;
	flags=spinlock_lock_irqsave(&port->rx_lock);
	port->rx_cancelled=true;
	wait_queue_wake_all(&port->rx_event);
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
}

bool uartdm_dma_allowed(const uartdm_port*port){
	if(!port||!port->desc)return false;
	if(port->console_owned||port->early_configured)return false;
	return port->desc->version>=UARTDM_1P4;
}

static void uartdm_try_irq(uartdm_port*port){
	if(port->irq_claimed)return;
	if(!uartdm_irq_start(port))return;
	port->imr=UARTDM_IMR_RX_ALL;
	uartdm_write(port,UARTDM_IMR,port->imr);
	uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_RESET_STALE_INT);
	uartdm_write(port,UARTDM_DMRX,UARTDM_DMRX_FULL);
	uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_STALE_EVENT_ENABLE);
}

int uartdm_startup(uartdm_port*port){
	uint32_t mr1,mr2,level;
	int r;
	if(!port||!port->dev)return EINVAL;
	if(!port->resources_on&&(r=uartdm_prepare_resources(port))!=0)return r;
	if((r=uartdm_set_baud(port,UART_DEFAULT_BAUD))!=0)return r;
	mr2=UARTDM_MR2_BITS_PER_CHAR_8|UARTDM_MR2_PARITY_NONE|
		UARTDM_MR2_STOP_BIT_LEN_ONE;
	uartdm_write(port,UARTDM_MR2,mr2);
	level=port->rx_fifo_depth>12U?port->rx_fifo_depth-12U:port->rx_fifo_depth;
	mr1=uartdm_read(port,UARTDM_MR1);
	mr1&=~UARTDM_MR1_AUTO_RFR_LEVEL1;
	mr1&=~UARTDM_MR1_AUTO_RFR_LEVEL0;
	mr1|=(level<<2)&UARTDM_MR1_AUTO_RFR_LEVEL1;
	mr1|=level&UARTDM_MR1_AUTO_RFR_LEVEL0;
	uartdm_write(port,UARTDM_MR1,mr1);
	uartdm_try_irq(port);
	if(!port->irq_claimed){
		port->imr=0;
		uartdm_write(port,UARTDM_IMR,0);
	}
	if((r=uartdm_dma_init(port))==EPROBE_DEFER){
		uartdm_irq_stop(port);
		uartdm_release_resources(port);
		return r;
	}
	(void)uartdm_dma_rx_start(port);
	port->started=true;
	return 0;
}

int uartdm_console_start(uartdm_port*port){
	uint32_t speed=UART_DEFAULT_BAUD;
	int r;
	if(!port||!port->dev)return EINVAL;
	if(!port->resources_on&&(r=uartdm_prepare_resources(port))!=0)return r;
	of_read_u32(&port->dev->of,"current-speed",&speed);
	port->baud_rate=speed?:UART_DEFAULT_BAUD;
	port->imr=0;
	uartdm_write(port,UARTDM_IMR,0);
	uartdm_try_irq(port);
	port->started=true;
	return 0;
}

void uartdm_shutdown(uartdm_port*port){
	if(!port)return;
	uartdm_irq_stop(port);
	if(port->dev&&!serial_ring_empty(&port->tx))(void)uartdm_tx_drain(port->dev);
	uartdm_dma_release(port);
	__atomic_store_n(&port->started,false,__ATOMIC_RELEASE);
	wait_queue_wake_all(&port->rx_event);
}

static int uartdm_probe(device*dev){
	uartdm_port*port;
	const uartdm_desc*desc;
	int r;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)||!dev->of.match))RET(EINVAL);
	if(unlikely(!dev->res||dev->res->length<UARTDM_TF+sizeof(uint32_t)))RET(ENODEV);
	if(unlikely(dev->res->next))RET(ERANGE);
	if(!(desc=dev->of.match->data)||desc->version==UARTDM_LEGACY){
		dev_warn(dev,"legacy non-DM UART is not supported");
		RET(ENODEV);
	}
	uartdm_port_init(port);
	port->dev=dev,port->desc=desc;
	port->length=dev->res->length;
	port->io.base=dev->res->base;
	port->early_configured=dev->features.early;
	port->console_owned=uartdm_is_console(dev);
	dev->features.console=port->console_owned;
	dev->features.logger=port->console_owned;
	if((r=port->console_owned?uartdm_console_start(port):uartdm_startup(port))!=0)
		return r;
	dev_info(dev,"%s at 0x%"FMT_H64" (0x%"FMT_HN")%s",desc->name,
		dev->res->real,port->io.base,port->console_owned?" console":"");
	return 0;
}

static int uartdm_remove(device*dev){
	uartdm_port*port;
	int r;
	if(!dev||!(port=dev->data))return EINVAL;
	if((r=mutex_lock(&port->tx_write_lock)))return r;
	uartdm_shutdown(port);
	r=uartdm_release_resources(port);
	mutex_unlock(&port->tx_write_lock);
	return r;
}

static of_match msm_uartdm_of_match[]={
	{"qcom,msm-uartdm-v1.4",(void*)&uartdm_v1_4},
	{"qcom,msm-uartdm-v1.3",(void*)&uartdm_v1_3},
	{"qcom,msm-uartdm-v1.2",(void*)&uartdm_v1_2},
	{"qcom,msm-uartdm-v1.1",(void*)&uartdm_v1_1},
	{"qcom,msm-uartdm",(void*)&uartdm_v1_3},
	{"qcom,msm-uart",(void*)&uartdm_legacy},
	{NULL,NULL},
};

static serial_driver msm_uartdm={
	.driver = {
		.id        = "msm-uartdm",
		.name      = "Qualcomm MSM UART DM serial driver",
		.type      = DRIVER_SERIAL,
		.probe     = uartdm_probe,
		.remove    = uartdm_remove,
		.data_size = sizeof(uartdm_port),
		.of        = msm_uartdm_of_match,
		.features  = {
			.mmio = true,
			.early = true,
			.console = true,
			.logger = true,
			.translatable = true,
		},
	},
	.tty = {
		.name_prefix = "ttyDM",
		.major = 204,
		.minor = 215,
		.count = 1,
	},
	.putc = uartdm_putc,
	.task_write = uartdm_write_data,
	.getc = uartdm_getc,
	.tx_wait = uartdm_tx_wait,
	.tx_drain = uartdm_tx_drain,
	.rx_wait = uartdm_rx_wait,
	.rx_event_wait = uartdm_rx_event_wait,
	.rx_event_cancel = uartdm_rx_event_cancel,
	.get_configuration = uartdm_get_configuration,
	.set_configuration = uartdm_set_configuration,
	.get_control = uartdm_get_control,
	.set_control = uartdm_set_control,
};

REGISTER_DRIVER(msm_uartdm);
