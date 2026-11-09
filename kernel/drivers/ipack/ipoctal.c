/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * GE/SBS IP-OCTAL IndustryPack serial device.
 */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<platform.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/ipack.h>
#include<kernel/mm/mmio.h>
#include<kernel/task/task.h>
#include<kernel/tty/serial.h>
#include<kernel/tty/tty.h>
#include"ipoctal.h"
#include"scc2698.h"
#include"../serial/ring.h"

typedef struct ipoctal ipoctal;
typedef struct ipoctal_channel ipoctal_channel;

struct ipoctal_channel{
	ipoctal*owner;
	device*dev;
	uint8_t*base;
	uint8_t*block;
	unsigned index;
	uint8_t tx_irq_mask;
	uint8_t rx_irq_mask;
	bool active;
	bool tty_registered;
	spinlock rx_lock;
	spinlock tx_lock;
	wait_queue rx_event;
	serial_ring rx;
	serial_ring tx;
};

struct ipoctal{
	ipack_device*ipdev;
	uint8_t*int_space;
	device*backends[IPOCTAL_CHANNEL_COUNT];
	bool irq_registered;
};

static uint8_t ipoctal_read(ipoctal_channel*channel,unsigned offset){
	return mmio_read8(channel->base+offset);
}

static void ipoctal_write(ipoctal_channel*channel,unsigned offset,uint8_t value){
	mmio_write8(channel->base+offset,value);
}

static uint8_t ipoctal_block_read(ipoctal_channel*channel,unsigned offset){
	return mmio_read8(channel->block+offset);
}

static void ipoctal_block_write(
	ipoctal_channel*channel,unsigned offset,uint8_t value
){
	mmio_write8(channel->block+offset,value);
}

static void ipoctal_channel_reset(ipoctal_channel*channel){
	ipoctal_write(channel,IPOCTAL_CR,
		IPOCTAL_CR_DISABLE_RX|IPOCTAL_CR_DISABLE_TX);
	ipoctal_write(channel,IPOCTAL_CR,IPOCTAL_CR_RESET_RX);
	ipoctal_write(channel,IPOCTAL_CR,IPOCTAL_CR_RESET_TX);
	ipoctal_write(channel,IPOCTAL_CR,IPOCTAL_CR_RESET_ERROR);
	ipoctal_write(channel,IPOCTAL_CR,IPOCTAL_CR_RESET_MR);
	ipoctal_write(channel,IPOCTAL_MR,
		IPOCTAL_MR1_8_BITS|IPOCTAL_MR1_ERROR_CHAR|IPOCTAL_MR1_RX_READY);
	ipoctal_write(channel,IPOCTAL_MR,IPOCTAL_MR2_1_STOP);
	ipoctal_write(channel,IPOCTAL_CSR,IPOCTAL_CSR_9600);
}

static void ipoctal_rx_service(ipoctal_channel*channel){
	bool received=false;
	uintn_t flags=spinlock_lock_irqsave(&channel->rx_lock);
	for(unsigned i=0;i<SERIAL_RING_SIZE*2U;i++){
		uint8_t status;
		uint16_t value;
		if(!(ipoctal_block_read(channel,IPOCTAL_BLOCK_ISR)&channel->rx_irq_mask))break;
		status=ipoctal_read(channel,IPOCTAL_SR);
		if(!(status&IPOCTAL_SR_RX_READY))break;
		value=ipoctal_read(channel,IPOCTAL_RHR);
		if(status&IPOCTAL_SR_ERROR)value|=IPOCTAL_RX_ERROR;
		if(serial_ring_put(&channel->rx,value))received=true;
	}
	if(received)wait_queue_wake_all(&channel->rx_event);
	spinlock_unlock_irqrestore(&channel->rx_lock,flags);
}

static void ipoctal_tx_service(ipoctal_channel*channel){
	uint16_t value;
	uintn_t flags=spinlock_lock_irqsave(&channel->tx_lock);
	while((ipoctal_read(channel,IPOCTAL_SR)&IPOCTAL_SR_TX_READY)&&
		serial_ring_get(&channel->tx,&value))
		ipoctal_write(channel,IPOCTAL_THR,(uint8_t)value);
	if(serial_ring_empty(&channel->tx))
		ipoctal_write(channel,IPOCTAL_CR,IPOCTAL_CR_DISABLE_TX);
	spinlock_unlock_irqrestore(&channel->tx_lock,flags);
}

static bool ipoctal_irq_dispatch(void*arg){
	ipoctal*board=arg;
	bool handled=false;
	if(!board||!board->int_space)return false;
	(void)mmio_read16(board->int_space+IPOCTAL_INT_ACK0);
	(void)mmio_read16(board->int_space+IPOCTAL_INT_ACK1);
	for(unsigned i=0;i<IPOCTAL_CHANNEL_COUNT;i++){
		ipoctal_channel*channel;
		uint8_t isr;
		if(!board->backends[i])continue;
		channel=board->backends[i]->data;
		if(!channel||!channel->active)continue;
		isr=ipoctal_block_read(channel,IPOCTAL_BLOCK_ISR);
		if(isr&channel->rx_irq_mask)ipoctal_rx_service(channel),handled=true;
		if(isr&channel->tx_irq_mask)ipoctal_tx_service(channel),handled=true;
	}
	return handled;
}

static bool ipoctal_irq_can_run(ipoctal_channel*channel){
	return channel&&channel->active&&channel->owner->irq_registered&&sched_can_block();
}

static int ipoctal_tx_wait(device*dev,bool nonblock){
	ipoctal_channel*channel=dev?dev->data:NULL;
	if(!channel||!channel->active)RET(EINVAL);
	while(ipoctal_irq_can_run(channel)&&!serial_ring_has_space(&channel->tx)){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	while(!(ipoctal_read(channel,IPOCTAL_SR)&IPOCTAL_SR_TX_READY)){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	return 0;
}

static int ipoctal_rx_wait(device*dev,bool nonblock){
	ipoctal_channel*channel=dev?dev->data:NULL;
	if(!channel||!channel->active)RET(EINVAL);
	if(!serial_ring_empty(&channel->rx))RET(0);
	while(ipoctal_irq_can_run(channel)&&serial_ring_empty(&channel->rx)){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	while(!(ipoctal_read(channel,IPOCTAL_SR)&IPOCTAL_SR_RX_READY)){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	return 0;
}

static int ipoctal_rx_event_wait(device*dev,bool nonblock){
	ipoctal_channel*channel=dev?dev->data:NULL;
	uintn_t flags;
	int r=0;
	if(!channel||!channel->active)RET(EINVAL);
	if(!ipoctal_irq_can_run(channel))RET(ENOTSUP);
	flags=spinlock_lock_irqsave(&channel->rx_lock);
	while(serial_ring_empty(&channel->rx)){
		if(nonblock){r=EAGAIN;break;}
		if((r=wait_queue_wait_guarded_irqsave(
			&channel->rx_event,&channel->rx_lock,&flags
		))!=0)break;
	}
	spinlock_unlock_irqrestore(&channel->rx_lock,flags);
	return r;
}

static int ipoctal_putc(device*dev,bool nonblock,uint8_t value){
	ipoctal_channel*channel=dev?dev->data:NULL;
	int r;
	if(!channel||!channel->active)ERET(EINVAL);
	if((r=ipoctal_tx_wait(dev,nonblock))!=0)return-r;
	if(ipoctal_irq_can_run(channel)){
		uintn_t flags=spinlock_lock_irqsave(&channel->tx_lock);
		if(!serial_ring_put(&channel->tx,value)){
			spinlock_unlock_irqrestore(&channel->tx_lock,flags);
			ERET(EAGAIN);
		}
		ipoctal_write(channel,IPOCTAL_CR,IPOCTAL_CR_ENABLE_TX);
		spinlock_unlock_irqrestore(&channel->tx_lock,flags);
	}else ipoctal_write(channel,IPOCTAL_THR,value);
	errno=0;
	return 1;
}

static int ipoctal_getc(device*dev,bool nonblock,uint8_t*value){
	ipoctal_channel*channel=dev?dev->data:NULL;
	uint16_t data;
	uintn_t flags;
	int r;
	if(!value)ERET(EINVAL);
	if(!channel||!channel->active)ERET(EINVAL);
retry:
	if((r=ipoctal_rx_wait(dev,nonblock))!=0)return-r;
	flags=spinlock_lock_irqsave(&channel->rx_lock);
	if(!serial_ring_get(&channel->rx,&data)){
		spinlock_unlock_irqrestore(&channel->rx_lock,flags);
		if(nonblock)ERET(EAGAIN);
		goto retry;
	}
	spinlock_unlock_irqrestore(&channel->rx_lock,flags);
	if(data&IPOCTAL_RX_ERROR)ERET(EIO);
	*value=(uint8_t)data;
	errno=0;
	return 1;
}

static int ipoctal_tx_drain(device*dev){
	ipoctal_channel*channel=dev?dev->data:NULL;
	uint16_t value;
	if(!channel||!channel->active)RET(EINVAL);
	while(serial_ring_get(&channel->tx,&value)){
		while(!(ipoctal_read(channel,IPOCTAL_SR)&IPOCTAL_SR_TX_READY))cpu_relax();
		ipoctal_write(channel,IPOCTAL_THR,(uint8_t)value);
	}
	ipoctal_write(channel,IPOCTAL_CR,IPOCTAL_CR_DISABLE_TX);
	return 0;
}

static int ipoctal_backend_probe(device*dev){
	ipoctal_channel*channel=dev?dev->data:NULL;
	if(!channel||!channel->base||!channel->owner)RET(EINVAL);
	channel->dev=dev;
	spinlock_init(&channel->rx_lock);
	spinlock_init(&channel->tx_lock);
	channel->rx_event=(wait_queue)wait_queue_initiator("ipoctal-rx");
	channel->active=true;
	return 0;
}

static int ipoctal_backend_remove(device*dev){
	ipoctal_channel*channel=dev?dev->data:NULL;
	if(!channel)RET(EINVAL);
	channel->active=false;
	wait_queue_wake_all(&channel->rx_event);
	return 0;
}

static serial_driver ipoctal_serial={
	.driver={
		.id="ipoctal-serial",
		.name="IP-OCTAL SCC2698 serial port",
		.type=DRIVER_SERIAL,
		.data_size=sizeof(ipoctal_channel),
		.probe=ipoctal_backend_probe,
		.remove=ipoctal_backend_remove,
	},
	.tty={
		.name_prefix="ttyIP",
		.major=205,
		.minor=0,
		.count=1,
	},
	.putc=ipoctal_putc,
	.getc=ipoctal_getc,
	.tx_wait=ipoctal_tx_wait,
	.tx_drain=ipoctal_tx_drain,
	.rx_wait=ipoctal_rx_wait,
	.rx_event_wait=ipoctal_rx_event_wait,
};

static int ipoctal_destroy_backends(ipoctal*board){
	int first=0;
	if(!board)return EINVAL;
	for(unsigned i=0;i<IPOCTAL_CHANNEL_COUNT;i++)if(board->backends[i]){
		device*backend=board->backends[i];
		int r=device_unregister(backend);
		if(r){
			if(!first)first=r;
			continue;
		}
		free(backend->data),free(backend);
		board->backends[i]=NULL;
	}
	return first;
}

static int ipoctal_probe(ipack_device*dev){
	ipoctal*board;
	int cleanup;
	int r;
	if(!dev||!dev->region[IPACK_IO_SPACE].address||
		!dev->region[IPACK_INT_SPACE].address)RET(ENODEV);
	if(!(board=zalloc(sizeof(*board))))RET(ENOMEM);
	board->ipdev=dev;
	dev->driver_data=board;
	board->int_space=dev->region[IPACK_INT_SPACE].address;
	for(unsigned i=0;i<IPOCTAL_CHANNEL_COUNT;i++){
		device*backend=device_create_by_driver(&ipoctal_serial.driver);
		ipoctal_channel*channel;
		if(!backend){r=errno?:ENOMEM;goto fail;}
		channel=backend->data;
		channel->owner=board;
		channel->index=i;
		channel->block=(uint8_t*)dev->region[IPACK_IO_SPACE].address+
			(i/2U)*IPOCTAL_BLOCK_SIZE;
		channel->base=channel->block+(i&1U)*IPOCTAL_CHANNEL_SIZE;
		channel->tx_irq_mask=(i&1U)?IPOCTAL_ISR_TX_B:IPOCTAL_ISR_TX_A;
		channel->rx_irq_mask=(i&1U)?IPOCTAL_ISR_RX_B:IPOCTAL_ISR_RX_A;
		ipoctal_channel_reset(channel);
		if(!(i&1U))ipoctal_block_write(channel,IPOCTAL_BLOCK_IMR,
			IPOCTAL_IMR_TX_A|IPOCTAL_IMR_RX_A|IPOCTAL_IMR_BREAK_A|
			IPOCTAL_IMR_TX_B|IPOCTAL_IMR_RX_B|IPOCTAL_IMR_BREAK_B);
		snprintf(backend->id,sizeof(backend->id),"ipoctal-%u-%u-%u",
			dev->bus->number,dev->slot,i);
		if((r=device_register(drv_system,backend))!=0){
			free(backend->data),free(backend);
			goto fail;
		}
		board->backends[i]=backend;
		if((r=driver_call_probe(backend))!=0){
			goto fail;
		}
	}
	if((r=ipack_request_irq(dev,ipoctal_irq_dispatch,board))!=0)goto fail;
	board->irq_registered=true;
	dev->driver_data=board;
	log_info("IP-OCTAL %u.%u registered eight serial channels",
		dev->bus->number,dev->slot);
	return 0;
fail:
	cleanup=ipoctal_destroy_backends(board);
	if(cleanup)return cleanup;
	dev->driver_data=NULL;
	free(board);
	return r;
}

static int ipoctal_remove(ipack_device*dev){
	ipoctal*board=dev?dev->driver_data:NULL;
	int r;
	if(!board)return 0;
	if(board->irq_registered)ipack_free_irq(dev),board->irq_registered=false;
	if((r=ipoctal_destroy_backends(board))!=0)return r;
	dev->driver_data=NULL;
	free(board);
	return 0;
}

static const ipack_device_id ipoctal_ids[]={
	IPACK_DEVICE(IPACK_ID_VERSION_1,IPACK1_VENDOR_ID_SBS,
		IPACK1_DEVICE_ID_SBS_OCTAL_232),
	IPACK_DEVICE(IPACK_ID_VERSION_1,IPACK1_VENDOR_ID_SBS,
		IPACK1_DEVICE_ID_SBS_OCTAL_422),
	IPACK_DEVICE(IPACK_ID_VERSION_1,IPACK1_VENDOR_ID_SBS,
		IPACK1_DEVICE_ID_SBS_OCTAL_485),
	{},
};

static ipack_driver ipoctal_driver={
	.name="ipoctal",
	.id_table=ipoctal_ids,
	.probe=ipoctal_probe,
	.remove=ipoctal_remove,
};

static void ipoctal_init(void){
	(void)ipack_driver_register(&ipoctal_driver);
}

REGISTER_DRIVER(ipoctal_serial);
KERNEL_CONSTRUCTOR(ipoctal_init);
