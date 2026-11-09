/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * QEMU Red Hat PCI serial controller, based on the standard 16550 UART
 * register interface used by Linux 8250_pci.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/irq.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/mm/mmio.h>
#include<kernel/pci/pci.h>
#include<kernel/task/task.h>
#include<kernel/tty/serial.h>
#include<kernel/tty/tty.h>
#include<platform.h>
#include"ring.h"
#include"pci-serial-internal.h"

#define PCI_SERIAL_VENDOR          0x1b36U
#define PCI_SERIAL_DEVICE          0x0002U
#define PCI_SERIAL_DEVICE_2X       0x0003U
#define PCI_SERIAL_DEVICE_4X       0x0004U
#define PCI_SERIAL_BAR             0U
#define PCI_SERIAL_PORT_STRIDE     8U
#define PCI_SERIAL_MAX_PORTS       4U
#define PCI_SERIAL_TTY_COUNT       32U

#define UART_RBR                    0x00U
#define UART_THR                    0x00U
#define UART_IER                    0x01U
#define UART_FCR                    0x02U
#define UART_IIR                    0x02U
#define UART_LCR                    0x03U
#define UART_MCR                    0x04U
#define UART_LSR                    0x05U

#define UART_IER_RDI                BIT(0)
#define UART_IER_THRI               BIT(1)
#define UART_IER_RLSI               BIT(2)
#define UART_IIR_NONE               BIT(0)
#define UART_IIR_THRI               0x02U
#define UART_IIR_RDI                0x04U
#define UART_IIR_RLSI               0x06U
#define UART_IIR_RTO                0x0cU
#define UART_LCR_DLAB               BIT(7)
#define UART_LSR_DR                 BIT(0)
#define UART_LSR_OE                 BIT(1)
#define UART_LSR_PE                 BIT(2)
#define UART_LSR_FE                 BIT(3)
#define UART_LSR_BI                 BIT(4)
#define UART_LSR_THRE               BIT(5)
#define UART_LSR_TEMT               BIT(6)
#define UART_LSR_RXERR              (UART_LSR_OE|UART_LSR_PE|UART_LSR_FE|UART_LSR_BI)
#define PCI_SERIAL_RX_ERROR         BIT(8)

typedef struct pci_serial_controller pci_serial_controller;
typedef struct pci_serial_port pci_serial_port;

struct pci_serial_port{
	pci_serial_controller*controller;
	device*dev;
	uint8_t*base;
	unsigned index;
	unsigned tty_index;
	bool tty_registered;
	bool active;
	uint32_t ier;
	spinlock control_lock;
	spinlock rx_lock;
	spinlock tx_lock;
	wait_queue rx_event;
	serial_ring rx;
	serial_ring tx;
};

struct pci_serial_controller{
	pci_dev*pdev;
	uint8_t*base;
	unsigned count;
	unsigned irq;
	bool irq_registered;
	bool interrupts_enabled;
	bool vectors_allocated;
	pci_serial_port*ports[PCI_SERIAL_MAX_PORTS];
	device*backends[PCI_SERIAL_MAX_PORTS];
};

static inline uint8_t pci_serial_read(pci_serial_port*port,unsigned offset){
	return mmio_read8(port->base+offset);
}

static inline void pci_serial_write(pci_serial_port*port,unsigned offset,uint8_t value){
	mmio_write8(port->base+offset,value);
}

static void pci_serial_ier_update(
	pci_serial_port*port,uint32_t set,uint32_t clear
){
	uintn_t flags=spinlock_lock_irqsave(&port->control_lock);
	port->ier=(port->ier|set)&~clear;
	pci_serial_write(port,UART_IER,(uint8_t)port->ier);
	spinlock_unlock_irqrestore(&port->control_lock,flags);
}

static void pci_serial_rx_service(pci_serial_port*port){
	bool received=false;
	uintn_t flags=spinlock_lock_irqsave(&port->rx_lock);
	unsigned count=SERIAL_RING_SIZE*2U;
	while(count--){
		uint32_t lsr=pci_serial_read(port,UART_LSR);
		uint16_t value;
		if(!(lsr&UART_LSR_DR))break;
		value=pci_serial_read(port,UART_RBR);
		if(lsr&UART_LSR_RXERR)value|=PCI_SERIAL_RX_ERROR;
		if(serial_ring_put(&port->rx,value))received=true;
	}
	if(received)wait_queue_wake_all(&port->rx_event);
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
}

static bool pci_serial_tx_drain_locked(pci_serial_port*port){
	uint16_t value;
	while((pci_serial_read(port,UART_LSR)&UART_LSR_THRE)&&
		serial_ring_get(&port->tx,&value))
		pci_serial_write(port,UART_THR,(uint8_t)value);
	return !serial_ring_empty(&port->tx);
}

static void pci_serial_tx_service(pci_serial_port*port){
	uintn_t flags=spinlock_lock_irqsave(&port->tx_lock);
	bool pending=pci_serial_tx_drain_locked(port);
	pci_serial_ier_update(
		port,pending?UART_IER_THRI:0,pending?0:UART_IER_THRI
	);
	spinlock_unlock_irqrestore(&port->tx_lock,flags);
}

static bool pci_serial_irq(unsigned irq,void*argument){
	pci_serial_controller*controller=argument;
	bool handled=false;
	(void)irq;
	if(unlikely(!controller))return false;
	for(unsigned index=0;index<controller->count;index++){
		pci_serial_port*port=controller->ports[index];
		if(!port||!__atomic_load_n(&port->active,__ATOMIC_ACQUIRE))continue;
		for(unsigned pass=0;pass<SERIAL_RING_SIZE;pass++){
			uint32_t iir=pci_serial_read(port,UART_IIR);
			uint32_t id=iir&0x0eU;
			if(iir&UART_IIR_NONE)break;
			handled=true;
			switch(id){
				case UART_IIR_RDI:
				case UART_IIR_RLSI:
				case UART_IIR_RTO:
					pci_serial_rx_service(port);
					break;
				case UART_IIR_THRI:
					pci_serial_tx_service(port);
					break;
				default:
					(void)pci_serial_read(port,UART_LSR);
					break;
			}
		}
	}
	return handled;
}

static bool pci_serial_interrupts_active(pci_serial_port*port){
	return port&&__atomic_load_n(&port->active,__ATOMIC_ACQUIRE)&&port->controller&&
		__atomic_load_n(&port->controller->interrupts_enabled,__ATOMIC_ACQUIRE)&&
		port->controller->irq_registered;
}

static bool pci_serial_irq_can_run(pci_serial_port*port){
	return pci_serial_interrupts_active(port)&&sched_can_block();
}

static int pci_serial_tx_wait(device*dev,bool nonblock){
	pci_serial_port*port=dev?dev->data:NULL;
	if(unlikely(!port||!port->active))RET(EINVAL);
	while(pci_serial_irq_can_run(port)&&!serial_ring_has_space(&port->tx)){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	if(pci_serial_irq_can_run(port))RET(0);
	while(!(pci_serial_read(port,UART_LSR)&UART_LSR_THRE)){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	RET(0);
}

static int pci_serial_tx_drain(device*dev){
	pci_serial_port*port=dev?dev->data:NULL;
	uint16_t value;
	uintn_t flags;
	if(unlikely(!port||!port->active))RET(EINVAL);
	flags=spinlock_lock_irqsave(&port->tx_lock);
	while(serial_ring_get(&port->tx,&value)){
		while(!(pci_serial_read(port,UART_LSR)&UART_LSR_THRE))cpu_relax();
		pci_serial_write(port,UART_THR,(uint8_t)value);
	}
	pci_serial_ier_update(port,0,UART_IER_THRI);
	while(!(pci_serial_read(port,UART_LSR)&UART_LSR_TEMT))cpu_relax();
	spinlock_unlock_irqrestore(&port->tx_lock,flags);
	RET(0);
}

static int pci_serial_rx_wait(device*dev,bool nonblock){
	pci_serial_port*port=dev?dev->data:NULL;
	if(unlikely(!port||!port->active))RET(EINVAL);
	if(!serial_ring_empty(&port->rx))RET(0);
	while(pci_serial_irq_can_run(port)&&serial_ring_empty(&port->rx)){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	if(!serial_ring_empty(&port->rx))RET(0);
	while(!(pci_serial_read(port,UART_LSR)&UART_LSR_DR)){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	RET(0);
}

static int pci_serial_rx_event_wait(device*dev,bool nonblock){
	pci_serial_port*port;
	uintn_t flags;
	int r=0;
	if(unlikely(!dev))RET(EINVAL);
	if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED)RET(ENODEV);
	if(unlikely(!(port=dev->data)))RET(EINVAL);
	if(!__atomic_load_n(&port->active,__ATOMIC_ACQUIRE))RET(ENODEV);
	if(unlikely(!pci_serial_irq_can_run(port)))RET(ENOTSUP);
	flags=spinlock_lock_irqsave(&port->rx_lock);
	for(;;){
		if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED||!__atomic_load_n(&port->active,__ATOMIC_ACQUIRE)){
			r=ENODEV;
			break;
		}
		if(!serial_ring_empty(&port->rx))break;
		if(!pci_serial_interrupts_active(port)){
			r=ENOTSUP;
			break;
		}
		if(nonblock){
			r=EAGAIN;
			break;
		}
		if((r=wait_queue_wait_guarded_irqsave(
			&port->rx_event,&port->rx_lock,&flags
		))!=0)break;
	}
	if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED||!__atomic_load_n(&port->active,__ATOMIC_ACQUIRE))r=ENODEV;
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	return r;
}

static void pci_serial_rx_event_cancel(device*dev){
	pci_serial_port*port=dev?dev->data:NULL;
	if(!port)return;
	uintn_t flags=spinlock_lock_irqsave(&port->rx_lock);
	wait_queue_wake_all(&port->rx_event);
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
}

static bool pci_serial_tx_start(pci_serial_port*port,uint8_t value){
	bool queued;
	uintn_t flags=spinlock_lock_irqsave(&port->tx_lock);
	queued=serial_ring_put(&port->tx,value);
	if(queued){
		bool pending=pci_serial_tx_drain_locked(port);
		pci_serial_ier_update(
			port,pending?UART_IER_THRI:0,pending?0:UART_IER_THRI
		);
	}
	spinlock_unlock_irqrestore(&port->tx_lock,flags);
	return queued;
}

static void pci_serial_tx_poll(pci_serial_port*port,uint8_t value){
	uint16_t queued;
	uintn_t flags=spinlock_lock_irqsave(&port->tx_lock);
	while(serial_ring_get(&port->tx,&queued)){
		while(!(pci_serial_read(port,UART_LSR)&UART_LSR_THRE))cpu_relax();
		pci_serial_write(port,UART_THR,(uint8_t)queued);
	}
	while(!(pci_serial_read(port,UART_LSR)&UART_LSR_THRE))cpu_relax();
	pci_serial_write(port,UART_THR,value);
	spinlock_unlock_irqrestore(&port->tx_lock,flags);
}

static int pci_serial_putc(device*dev,bool nonblock,uint8_t value){
	pci_serial_port*port=dev?dev->data:NULL;
	int r;
	if(unlikely(!port||!port->active))ERET(EINVAL);
	if((r=pci_serial_tx_wait(dev,nonblock))!=0)return -r;
	if(pci_serial_irq_can_run(port)){
		if(!pci_serial_tx_start(port,value))ERET(EAGAIN);
	}else{
		if(nonblock&&!(pci_serial_read(port,UART_LSR)&UART_LSR_THRE))ERET(EAGAIN);
		pci_serial_tx_poll(port,value);
	}
	errno=0;
	return 1;
}

static int pci_serial_getc(device*dev,bool nonblock,uint8_t*value){
	pci_serial_port*port=dev?dev->data:NULL;
	uint16_t data;
	uintn_t flags;
	int r;
	if(unlikely(!value))ERET(EINVAL);
	*value=0;
	if(unlikely(!port||!port->active))ERET(EINVAL);
retry:
	if((r=pci_serial_rx_wait(dev,nonblock))!=0)return -r;
	flags=spinlock_lock_irqsave(&port->rx_lock);
	if(!serial_ring_get(&port->rx,&data)){
		uint32_t lsr=pci_serial_read(port,UART_LSR);
		if(!(lsr&UART_LSR_DR)){
			spinlock_unlock_irqrestore(&port->rx_lock,flags);
			if(nonblock)ERET(EAGAIN);
			goto retry;
		}
		data=pci_serial_read(port,UART_RBR);
		if(lsr&UART_LSR_RXERR)data|=PCI_SERIAL_RX_ERROR;
	}
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	if(data&PCI_SERIAL_RX_ERROR)ERET(EIO);
	*value=(uint8_t)data;
	errno=0;
	return 1;
}

static int pci_serial_backend_probe(device*dev){
	pci_serial_port*port=dev?dev->data:NULL;
	uint8_t lcr;
	if(unlikely(!port||!port->base))RET(EINVAL);
	port->dev=dev;
	spinlock_init(&port->control_lock);
	spinlock_init(&port->rx_lock);
	spinlock_init(&port->tx_lock);
	port->rx_event=(wait_queue)wait_queue_initiator("pci-serial-rx");
	lcr=pci_serial_read(port,UART_LCR);
	if(lcr&UART_LCR_DLAB)pci_serial_write(port,UART_LCR,lcr&~UART_LCR_DLAB);
	pci_serial_write(port,UART_IER,0);
	pci_serial_write(port,UART_FCR,0xc7U);
	pci_serial_write(port,UART_MCR,0x0bU);
	port->ier=UART_IER_RDI|UART_IER_RLSI;
	__atomic_store_n(&port->active,true,__ATOMIC_RELEASE);
	return 0;
}

static int pci_serial_backend_remove(device*dev){
	pci_serial_port*port=dev?dev->data:NULL;
	if(!port)return EINVAL;
	__atomic_store_n(&port->active,false,__ATOMIC_RELEASE);
	pci_serial_write(port,UART_IER,0);
	wait_queue_wake_all(&port->rx_event);
	return 0;
}

static serial_driver pci_serial_backend={
	.driver={
		.id="pci-serial-port",
		.name="QEMU PCI 16550 serial port",
		.type=DRIVER_SERIAL,
		.data_size=sizeof(pci_serial_port),
		.probe=pci_serial_backend_probe,
		.remove=pci_serial_backend_remove,
		.features={.logger=true},
	},
	.tty={
		.name_prefix="ttyS",
		.major=4,
		.minor=64,
		.count=1,
	},
	.putc=pci_serial_putc,
	.getc=pci_serial_getc,
	.tx_wait=pci_serial_tx_wait,
	.tx_drain=pci_serial_tx_drain,
	.rx_wait=pci_serial_rx_wait,
	.rx_event_wait=pci_serial_rx_event_wait,
	.rx_event_cancel=pci_serial_rx_event_cancel,
};

static int pci_serial_register_dynamic_tty(device*backend,pci_serial_port*port){
	char name[32];
	int r;
	if(!tty_is_initialized())return 0;
	for(unsigned index=0;index<PCI_SERIAL_TTY_COUNT;index++){
		snprintf(name,sizeof(name),"ttyS%u",index);
		r=tty_register_port(name,4,64U+index,backend);
		if(r==EEXIST)continue;
		if(r)return r;
		port->tty_index=index,port->tty_registered=true;
		return 0;
	}
	return ENOSPC;
}

static void pci_serial_free_backend(device*backend){
	if(!backend)return;
	device_mem_free_all(backend);
	free(backend->data);
	free(backend);
}

static int pci_serial_unregister_backend(device*backend){
	return pci_serial_release_unregistered(
		backend,device_unregister,pci_serial_free_backend);
}

static unsigned pci_serial_port_count(const struct pci_device_id*id){
	return id&&(id->driver_data<=PCI_SERIAL_MAX_PORTS)?
		(unsigned)id->driver_data:0;
}

static int pci_serial_quiesce(pci_dev*pdev);

static int pci_serial_probe(
	pci_dev*pdev,const struct pci_device_id*id
){
	pci_serial_controller*controller;
	unsigned count=pci_serial_port_count(id);
	bool retained=false;
	int vector,r;
	if(unlikely(!pdev||!count||
		!(pdev->resource[PCI_SERIAL_BAR].flags&PCI_RESOURCE_IO)||
		pci_resource_len(pdev,PCI_SERIAL_BAR)<
		(size_t)count*PCI_SERIAL_PORT_STRIDE))RET(ENODEV);
	if(!(controller=zalloc(sizeof(*controller))))RET(ENOMEM);
	controller->pdev=pdev,controller->count=count;
	if((r=pci_enable_device(pdev))!=0)goto fail;
	if(!(controller->base=pci_iomap(pdev,PCI_SERIAL_BAR))){r=EFAULT;goto disable;}
	vector=pci_alloc_irq_vectors(pdev,1,1,PCI_IRQ_MSI|PCI_IRQ_LEGACY);
	if(vector!=1){r=vector<0?-vector:ENODEV;goto disable;}
	controller->vectors_allocated=true;
	if((vector=pci_irq_vector(pdev,0))<0){r=-vector;goto vectors;}
	controller->irq=(unsigned)vector;
	if((r=irq_register(controller->irq,pci_serial_irq,controller,"pci-serial"))!=0)goto vectors;
	controller->irq_registered=true;
	for(unsigned index=0;index<count;index++){
		device*backend=device_create_by_driver(&pci_serial_backend.driver);
		pci_serial_port*port;
		if(!backend){r=errno?:ENOMEM;goto backends;}
		port=backend->data;
		port->controller=controller;
		port->base=controller->base+index*PCI_SERIAL_PORT_STRIDE;
		port->index=index;
		snprintf(backend->id,sizeof(backend->id),"pci-serial-%s-port-%u",pdev->name,index);
		if((r=device_register(drv_system,backend))!=0){
			pci_serial_free_backend(backend);
			goto backends;
		}
		if((r=driver_call_probe(backend))!=0){
			int cleanup=pci_serial_unregister_backend(backend);
			if(cleanup){
				controller->ports[index]=port,controller->backends[index]=backend;
				goto backends;
			}
			goto backends;
		}
		controller->ports[index]=port,controller->backends[index]=backend;
		if((r=pci_serial_register_dynamic_tty(backend,port))!=0)
			dev_warn(backend,"dynamic tty registration failed: %s",strerror(r));
	}
	pci_set_drvdata(pdev,controller);
	irq_enable(controller->irq);
	for(unsigned index=0;index<count;index++)
		pci_serial_ier_update(controller->ports[index],0,0);
	__atomic_store_n(&controller->interrupts_enabled,true,__ATOMIC_RELEASE);
	dev_info(pci_dma_device(pdev),"QEMU PCI 16550 serial controller with %u port%s, IRQ %u",
		count,count==1?"":"s",controller->irq);
	return 0;
backends:
	for(unsigned index=0;index<count;index++)if(controller->backends[index]){
		int cleanup=pci_serial_unregister_backend(controller->backends[index]);
		if(cleanup){
			dev_warn(controller->backends[index],
				"serial backend retained after failed removal: %s",
				strerror(cleanup));
			retained=true;
			continue;
		}
		controller->backends[index]=NULL,controller->ports[index]=NULL;
	}
	if(retained){
		pci_set_drvdata(pdev,controller);
		(void)pci_serial_quiesce(pdev);
		return 0;
	}
	irq_disable(controller->irq);
	(void)irq_unregister_handler(controller->irq,pci_serial_irq,controller);
	controller->irq_registered=false;
vectors:
	if(controller->vectors_allocated)pci_free_irq_vectors(pdev);
disable:
	pci_disable_device(pdev);
fail:
	free(controller);
	return r;
}

static int pci_serial_quiesce(pci_dev*pdev){
	pci_serial_controller*controller=pci_get_drvdata(pdev);
	if(!controller)return 0;
	__atomic_store_n(&controller->interrupts_enabled,false,__ATOMIC_RELEASE);
	if(controller->irq_registered)irq_disable(controller->irq);
	for(unsigned index=0;index<controller->count;index++){
		pci_serial_port*port=controller->ports[index];
		if(port){
			__atomic_store_n(&port->active,false,__ATOMIC_RELEASE);
			pci_serial_write(port,UART_IER,0);
			wait_queue_wake_all(&port->rx_event);
		}
	}
	return 0;
}

static void pci_serial_remove(pci_dev*pdev){
	pci_serial_controller*controller=pci_get_drvdata(pdev);
	if(!controller)return;
	(void)pci_serial_quiesce(pdev);
	if(controller->irq_registered){
		(void)irq_unregister_handler(controller->irq,pci_serial_irq,controller);
		controller->irq_registered=false;
	}
	for(unsigned index=0;index<controller->count;index++)if(controller->backends[index]){
		int r=pci_serial_unregister_backend(controller->backends[index]);
		if(r){
			dev_warn(controller->backends[index],
				"serial backend retained after failed removal: %s",strerror(r));
			return;
		}
		controller->backends[index]=NULL,controller->ports[index]=NULL;
	}
	if(controller->vectors_allocated)pci_free_irq_vectors(pdev);
	pci_set_drvdata(pdev,NULL);
	pci_disable_device(pdev);
	free(controller);
}

static const struct pci_device_id pci_serial_ids[]={
	{.vendor=PCI_SERIAL_VENDOR,.device=PCI_SERIAL_DEVICE,.driver_data=1},
	{.vendor=PCI_SERIAL_VENDOR,.device=PCI_SERIAL_DEVICE_2X,.driver_data=2},
	{.vendor=PCI_SERIAL_VENDOR,.device=PCI_SERIAL_DEVICE_4X,.driver_data=4},
	{},
};

static pci_driver pci_serial_driver={
	.name="pci-serial",
	.id_table=pci_serial_ids,
	.probe=pci_serial_probe,
	.quiesce=pci_serial_quiesce,
	.remove=pci_serial_remove,
};

REGISTER_DRIVER(pci_serial_backend);
REGISTER_PCI_DRIVER(pci_serial_driver);
