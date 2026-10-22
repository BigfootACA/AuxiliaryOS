/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * FTDI FT232BM USB serial support, including QEMU usb-serial.
 */

#define TAG "usb-ftdi"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/task/task.h>
#include<kernel/tty/serial.h>
#include<kernel/tty/tty.h>
#include<kernel/usb/usb.h>
#include"ftdi-protocol.h"

#define FTDI_RX_RING_SIZE     4096U
#define FTDI_RX_TRANSFER_SIZE 4096U
#define FTDI_TX_TRANSFER_SIZE 4096U
#define FTDI_TTY_MAJOR        188U
#define FTDI_TTY_COUNT        256U
#define FTDI_DEFAULT_BAUD     115200U

typedef struct ftdi_port{
	device*backend;
	usb_interface*interface;
	usb_endpoint*bulk_in;
	usb_endpoint*bulk_out;
	task*rx_worker;
	usb_urb rx_urb;
	spinlock rx_lock;
	wait_queue rx_wait;
	uint8_t rx_ring[FTDI_RX_RING_SIZE];
	uint8_t rx_transfer[FTDI_RX_TRANSFER_SIZE];
	uint8_t tx_transfer[FTDI_TX_TRANSFER_SIZE];
	size_t rx_head;
	size_t rx_tail;
	unsigned tty_index;
	bool connected;
	bool stopping;
	bool tty_registered;
}ftdi_port;

static uint32_t ftdi_baud_divisor(unsigned baud){
	static const uint8_t fractions[8]={0,3,2,4,1,5,6,7};
	uint32_t divisor;
	uint32_t divisor8;
	if(!baud)return 0;
	divisor8=(uint32_t)((48000000ULL+baud)/(2ULL*baud));
	divisor=(divisor8>>3)|((uint32_t)fractions[divisor8&7U]<<14);
	if(divisor==1U)divisor=0;
	else if(divisor==0x4001U)divisor=1U;
	return divisor;
}

static int ftdi_control(ftdi_port*port,uint8_t request,uint16_t value,uint16_t index){
	if(unlikely(!port||!port->interface||!port->interface->udev))return ENODEV;
	return usb_control_msg(
		port->interface->udev,USB_DIR_OUT|USB_TYPE_VENDOR|USB_RECIP_DEVICE,
		request,value,index,NULL,0,NULL
	);
}

static int ftdi_configure(ftdi_port*port){
	uint32_t divisor=ftdi_baud_divisor(FTDI_DEFAULT_BAUD);
	int r;
	if(!divisor)return EINVAL;
	if((r=ftdi_control(port,FTDI_REQUEST_RESET,FTDI_RESET_PORT,0))!=0)return r;
	if((r=ftdi_control(port,FTDI_REQUEST_SET_BAUD,(uint16_t)divisor,(uint16_t)(divisor>>16)))!=0)return r;
	if((r=ftdi_control(port,FTDI_REQUEST_SET_DATA,FTDI_DATA_8N1,0))!=0)return r;
	if((r=ftdi_control(port,FTDI_REQUEST_MODEM_CONTROL,FTDI_MODEM_DTR_HIGH|FTDI_MODEM_RTS_HIGH,0))!=0)return r;
	r=ftdi_control(port,FTDI_REQUEST_SET_LATENCY,1,0);
	return r==EPIPE||r==ENOTSUP?0:r;
}

static bool ftdi_rx_empty(const ftdi_port*port){
	return port->rx_head==port->rx_tail;
}

static bool ftdi_rx_full(const ftdi_port*port){
	return port->rx_head-port->rx_tail>=FTDI_RX_RING_SIZE;
}

static size_t ftdi_rx_store(ftdi_port*port,const uint8_t*data,size_t length){
	size_t stored=0;
	spinlock_lock(&port->rx_lock);
	while(stored<length&&!ftdi_rx_full(port)){
		port->rx_ring[port->rx_head&(FTDI_RX_RING_SIZE-1U)]=data[stored++];
		port->rx_head++;
	}
	spinlock_unlock(&port->rx_lock);
	if(stored)wait_queue_wake_all(&port->rx_wait);
	return stored;
}

static void ftdi_rx_packets(ftdi_port*port,size_t length){
	size_t packet_size=port->bulk_in->max_packet_size;
	size_t dropped=0;
	for(size_t offset=0;offset<length;offset+=packet_size){
		size_t packet=MIN(packet_size,length-offset);
		size_t payload=packet>FTDI_STATUS_SIZE?packet-FTDI_STATUS_SIZE:0;
		if(payload)dropped+=payload-ftdi_rx_store(port,port->rx_transfer+offset+FTDI_STATUS_SIZE,payload);
	}
	if(dropped)dev_warn(port->backend,"dropped %zu receive bytes because the tty ring is full",dropped);
}

static void ftdi_rx_failed(ftdi_port*port){
	__atomic_store_n(&port->connected,false,__ATOMIC_RELEASE);
	wait_queue_wake_all(&port->rx_wait);
}

static int ftdi_rx_worker(void*argument){
	ftdi_port*port=argument;
	int r=0;
	while(!__atomic_load_n(&port->stopping,__ATOMIC_ACQUIRE)){
		usb_fill_bulk_urb(
			&port->rx_urb,port->interface->udev,port->bulk_in->desc.bEndpointAddress,
			port->rx_transfer,sizeof(port->rx_transfer),NULL,NULL
		);
		port->rx_urb.timeout_ms=USB_NO_TIMEOUT;
		r=usb_submit_urb(&port->rx_urb);
		if(__atomic_load_n(&port->stopping,__ATOMIC_ACQUIRE))break;
		if(!r){
			if(port->rx_urb.actual_length)ftdi_rx_packets(port,port->rx_urb.actual_length);
			continue;
		}
		if(r!=ECANCELED&&r!=ENODEV&&r!=ESHUTDOWN)
			dev_warn(port->backend,"receive transfer failed: %s",strerror(r));
		break;
	}
	ftdi_rx_failed(port);
	return r==ECANCELED||r==ENODEV||r==ESHUTDOWN?0:r;
}

static int ftdi_getc(device*dev,bool nonblock,uint8_t*value){
	ftdi_port*port;
	if(unlikely(!dev||!(port=dev->data)||!value))ERET(EINVAL);
	spinlock_lock(&port->rx_lock);
	if(ftdi_rx_empty(port)){
		bool connected=__atomic_load_n(&port->connected,__ATOMIC_ACQUIRE);
		spinlock_unlock(&port->rx_lock);
		if(!connected)ERET(ENODEV);
		(void)nonblock;
		ERET(EAGAIN);
	}
	*value=port->rx_ring[port->rx_tail&(FTDI_RX_RING_SIZE-1U)];
	port->rx_tail++;
	spinlock_unlock(&port->rx_lock);
	errno=0;
	return 1;
}

static int ftdi_rx_event_wait(device*dev,bool nonblock){
	ftdi_port*port;
	int r=0;
	if(unlikely(!dev))RET(EINVAL);
	if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED)RET(ENODEV);
	if(unlikely(!(port=dev->data)))RET(EINVAL);
	spinlock_lock(&port->rx_lock);
	for(;;){
		if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED||!__atomic_load_n(&port->connected,__ATOMIC_ACQUIRE)){
			r=ENODEV;
			break;
		}
		if(!ftdi_rx_empty(port))break;
		if(nonblock){
			r=EAGAIN;
			break;
		}
		if((r=wait_queue_wait_guarded(&port->rx_wait,&port->rx_lock))!=0)break;
	}
	if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED||!__atomic_load_n(&port->connected,__ATOMIC_ACQUIRE))r=ENODEV;
	spinlock_unlock(&port->rx_lock);
	return r;
}

static void ftdi_rx_event_cancel(device*dev){
	ftdi_port*port=dev?dev->data:NULL;
	if(!port)return;
	spinlock_lock(&port->rx_lock);
	wait_queue_wake_all(&port->rx_wait);
	spinlock_unlock(&port->rx_lock);
}

static ssize_t ftdi_bulk_write(ftdi_port*port,uint8_t*data,size_t length){
	size_t actual;
	size_t done=0;
	int r;
	while(done<length){
		actual=0;
		r=usb_bulk_msg(
			port->interface->udev,port->bulk_out->desc.bEndpointAddress,
			data+done,length-done,&actual
		);
		if(r)return done?(ssize_t)done:-r;
		if(!actual)return done?(ssize_t)done:-EIO;
		done+=actual;
	}
	return (ssize_t)done;
}

static ssize_t ftdi_write(device*dev,bool nonblock,uint8_t*data,size_t length,uint32_t flags){
	ftdi_port*port;
	size_t done=0;
	(void)nonblock;
	if(unlikely(!dev||!(port=dev->data)||(!data&&length)))ERET(EINVAL);
	if(unlikely(!__atomic_load_n(&port->connected,__ATOMIC_ACQUIRE)||!port->interface||!port->interface->udev))ERET(ENODEV);
	if(!has_bit(flags,SERIAL_WRITE_ONLCR))return ftdi_bulk_write(port,data,length);
	while(done<length){
		size_t start=done;
		size_t used=0;
		ssize_t sent;
		while(done<length&&used<sizeof(port->tx_transfer)){
			if(data[done]=='\n'&&(done==0||data[done-1]!='\r')){
				if(sizeof(port->tx_transfer)-used<2U)break;
				port->tx_transfer[used++]='\r';
			}
			port->tx_transfer[used++]=data[done++];
		}
		sent=ftdi_bulk_write(port,port->tx_transfer,used);
		if(sent<0)return start?(ssize_t)start:sent;
	}
	return (ssize_t)done;
}

static int ftdi_serial_probe(device*dev){
	ftdi_port*port;
	int r;
	if(unlikely(!dev||!(port=dev->data)||!port->interface||!port->bulk_in||!port->bulk_out))return EINVAL;
	port->backend=dev;
	spinlock_init(&port->rx_lock);
	port->rx_wait=(wait_queue)wait_queue_initiator("ftdi-rx");
	usb_init_urb(&port->rx_urb);
	__atomic_store_n(&port->connected,true,__ATOMIC_RELEASE);
	if((r=ftdi_configure(port))!=0)goto fail;
	port->rx_worker=task_create_kernel_ex("ftdi-rx",ftdi_rx_worker,port,TASK_PRIORITY_DEFAULT,false);
	if(!port->rx_worker){
		r=errno?:ENOMEM;
		goto fail;
	}
	if((r=task_start(port->rx_worker))!=0){
		task_free(port->rx_worker);
		port->rx_worker=NULL;
		goto fail;
	}
	dev_info(dev,"FTDI FT232 serial at %u baud",FTDI_DEFAULT_BAUD);
	return 0;
fail:
	__atomic_store_n(&port->connected,false,__ATOMIC_RELEASE);
	return r;
}

static int ftdi_serial_remove(device*dev){
	ftdi_port*port;
	int r=0;
	if(unlikely(!dev||!(port=dev->data)))return EINVAL;
	__atomic_store_n(&port->stopping,true,__ATOMIC_RELEASE);
	ftdi_rx_failed(port);
	// a cancel would miss a transfer the worker submits right after it, which never ends
	usb_poison_urb(&port->rx_urb);
	if(port->rx_worker)do{
		r=task_join(port->rx_worker,NULL);
	}while(r==EINTR);
	if(r)return r;
	port->rx_worker=NULL;
	port->interface=NULL;
	port->bulk_in=NULL;
	port->bulk_out=NULL;
	return 0;
}

static serial_driver ftdi_serial_driver={
	.driver={
		.id="usb-ftdi",
		.name="FTDI USB serial",
		.type=DRIVER_SERIAL,
		.data_size=sizeof(ftdi_port),
		.probe=ftdi_serial_probe,
		.remove=ftdi_serial_remove,
	},
	.tty={
		.name_prefix="ttyUSB",
		.major=FTDI_TTY_MAJOR,
		.count=1,
	},
	.getc=ftdi_getc,
	.write=ftdi_write,
	.rx_event_wait=ftdi_rx_event_wait,
	.rx_event_cancel=ftdi_rx_event_cancel,
};

static int ftdi_endpoints(ftdi_port*port){
	usb_host_interface*alternate=port->interface->cur_altsetting;
	if(!alternate)return ENODEV;
	for(unsigned index=0;index<alternate->num_endpoints;index++){
		usb_endpoint*endpoint=&alternate->endpoints[index];
		if(usb_endpoint_type(endpoint)!=USB_ENDPOINT_XFER_BULK)continue;
		if(usb_endpoint_dir_in(endpoint)){
			if(port->bulk_in)return EINVAL;
			port->bulk_in=endpoint;
		}else{
			if(port->bulk_out)return EINVAL;
			port->bulk_out=endpoint;
		}
	}
	if(!port->bulk_in||!port->bulk_out||port->bulk_in->max_packet_size<=FTDI_STATUS_SIZE)return ENODEV;
	return 0;
}

static int ftdi_register_dynamic_tty(device*backend,ftdi_port*port){
	char name[32];
	int r;
	if(!tty_is_initialized())return 0;
	for(unsigned index=0;index<FTDI_TTY_COUNT;index++){
		snprintf(name,sizeof(name),"ttyUSB%u",index);
		r=tty_register_port(name,FTDI_TTY_MAJOR,index,backend);
		if(r==EEXIST)continue;
		if(r)return r;
		port->tty_index=index;
		port->tty_registered=true;
		return 0;
	}
	return ENOSPC;
}

static void ftdi_free_backend(device*backend){
	if(!backend)return;
	device_mem_free_all(backend);
	free(backend->data);
	free(backend);
}

static int ftdi_usb_probe(usb_interface*interface,const usb_device_id*id){
	device*backend;
	ftdi_port*port;
	usb_device*udev;
	int cleanup,r;
	(void)id;
	if(unlikely(!interface||!(udev=interface->udev)||!udev->bus))return EINVAL;
	if(unlikely(!(backend=device_create_by_driver(&ftdi_serial_driver.driver))))return errno?:ENOMEM;
	port=backend->data;
	port->interface=interface;
	if((r=ftdi_endpoints(port))!=0)goto fail;
	snprintf(backend->id,sizeof(backend->id),"usb-ftdi-%d-%u-%u",udev->bus->busnum,udev->port,interface->number);
	if((r=device_register(drv_system,backend))!=0)goto fail;
	if((r=driver_call_probe(backend))!=0)goto unregister;
	if((r=ftdi_register_dynamic_tty(backend,port))!=0)goto unregister;
	usb_set_intfdata(interface,backend);
	return 0;
unregister:
	if((cleanup=device_unregister(backend))!=0){
		dev_warn(backend,"failed to release rejected FTDI serial device: %s",strerror(cleanup));
		return r;
	}
fail:
	ftdi_free_backend(backend);
	return r;
}

static void ftdi_usb_disconnect(usb_interface*interface){
	device*backend=usb_get_intfdata(interface);
	int r;
	if(!backend)return;
	usb_set_intfdata(interface,NULL);
	if((r=device_unregister(backend))!=0)
		dev_warn(backend,"failed to stop disconnected FTDI serial device: %s",strerror(r));
	/* Existing tty file objects retain the non-refcounted backend pointer. */
}

static const usb_device_id ftdi_usb_ids[]={
	{USB_DEVICE(FTDI_VENDOR_ID,FTDI_FT232_PRODUCT_ID)},
	{USB_DEVICE(FTDI_VENDOR_ID,FTDI_BRAILLE_PRODUCT_ID)},
	{},
};

static usb_driver ftdi_usb_driver={
	.name="usb-ftdi",
	.id_table=ftdi_usb_ids,
	.probe=ftdi_usb_probe,
	.disconnect=ftdi_usb_disconnect,
};

static void ftdi_usb_init(void){
	int r=usb_register_driver(&ftdi_usb_driver);
	if(r&&r!=EEXIST)log_warn("register FTDI USB serial driver failed: %s",strerror(r));
}

REGISTER_DRIVER(ftdi_serial_driver);
KERNEL_CONSTRUCTOR(ftdi_usb_init);
