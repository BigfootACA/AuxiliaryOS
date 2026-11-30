/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * The serdev tty bridge device (docs/design/uart-gamepad-mcu.md section 4.5):
 * a generic serial device, created by serdev core under a UART host that no
 * driver uses, whose serial operations go through the serdev client it holds.
 * It is marked private_tty, so it only ever has its own node.
 */

#define TAG "serdev-tty"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/tty/serial.h>
#include<kernel/tty/serdev.h>
#include"serdev-tty.h"

#define SERDEV_TTY_RING 4096U

typedef struct serdev_tty{
	struct serdev_controller*ctrl;
	struct serdev_device*client;
	bool port;
	spinlock lock;
	wait_queue rx_wait;
	uint8_t ring[SERDEV_TTY_RING];
	size_t head,count;
	uint64_t overflow;
}serdev_tty;

static size_t serdev_tty_receive(struct serdev_device*client,const uint8_t*data,size_t count){
	device*dev=serdev_device_get_drvdata(client);
	serdev_tty*t=dev->data;
	spinlock_lock(&t->lock);
	for(size_t i=0;i<count;i++){
		if(t->count==SERDEV_TTY_RING){t->overflow++;continue;}
		t->ring[(t->head+t->count)%SERDEV_TTY_RING]=data[i];
		t->count++;
	}
	spinlock_unlock(&t->lock);
	wait_queue_wake_all(&t->rx_wait);
	return count;
}

static const struct serdev_device_ops serdev_tty_client_ops={.receive_buf=serdev_tty_receive};

static int serdev_tty_getc(device*dev,bool nonblock,uint8_t*c){
	serdev_tty*t=dev->data;
	(void)nonblock;
	spinlock_lock(&t->lock);
	int r=EAGAIN;
	if(t->count){
		*c=t->ring[t->head];
		t->head=(t->head+1U)%SERDEV_TTY_RING;
		t->count--;
		r=0;
	}
	spinlock_unlock(&t->lock);
	return r;
}

static size_t serdev_tty_read(device*dev,bool nonblock,uint8_t*data,size_t length){
	size_t n=0;
	while(n<length&&!serdev_tty_getc(dev,nonblock,&data[n]))n++;
	return n;
}

static ssize_t serdev_tty_write(device*dev,bool nonblock,uint8_t*data,size_t length,uint32_t flags){
	serdev_tty*t=dev->data;
	(void)flags;
	return serdev_device_write(t->client,data,length,nonblock?0:1000);
}

static int serdev_tty_putc(device*dev,bool nonblock,uint8_t c){
	ssize_t n=serdev_tty_write(dev,nonblock,&c,1,0);
	return n==1?0:n<0?(int)-n:EAGAIN;
}

static int serdev_tty_rx_wait(device*dev,bool nonblock){
	serdev_tty*t=dev->data;
	int r=0;
	spinlock_lock(&t->lock);
	while(!t->count&&__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)==DEVICE_STARTED){
		if(nonblock){r=EAGAIN;break;}
		if((r=wait_queue_wait_guarded(&t->rx_wait,&t->lock)))break;
	}
	spinlock_unlock(&t->lock);
	if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED)return ENODEV;
	return r;
}

static void serdev_tty_rx_cancel(device*dev){
	serdev_tty*t=dev->data;
	wait_queue_wake_all(&t->rx_wait);
}

static int serdev_tty_tx_drain(device*dev){
	serdev_tty*t=dev->data;
	return serdev_device_wait_until_sent(t->client,1000);
}

void serdev_tty_set_controller(device*dev,struct serdev_controller*c){((serdev_tty*)dev->data)->ctrl=c;}
void serdev_tty_set_port(device*dev,bool registered){((serdev_tty*)dev->data)->port=registered;}
bool serdev_tty_has_port(device*dev){return ((serdev_tty*)dev->data)->port;}
struct serdev_device*serdev_tty_client(device*dev){return ((serdev_tty*)dev->data)->client;}

struct serdev_device*serdev_tty_take_client(device*dev){
	serdev_tty*t=dev->data;
	struct serdev_device*d=t->client;
	t->client=NULL;
	wait_queue_wake_all(&t->rx_wait);
	return d;
}

/* The bridge takes the free client of the controller serdev core made it for. */
static int serdev_tty_probe(device*dev){
	serdev_tty*t=dev->data;
	struct serdev_controller*c=t->ctrl;
	int r;
	if(!c)return ENODEV;
	spinlock_init(&t->lock);
	t->rx_wait=wait_queue_initiator("serdev-tty-rx");
	t->head=t->count=0,t->overflow=0;
	if(!(t->client=serdev_device_alloc(c)))return errno?:EBUSY;
	t->client->consumer=dev;
	serdev_device_set_drvdata(t->client,dev);
	serdev_device_set_client_ops(t->client,&serdev_tty_client_ops);
	if((r=serdev_device_open(t->client))){
		(void)serdev_device_put(t->client);
		t->client=NULL;
		return r;
	}
	return 0;
}

/* Serdev core released the client before the remove; nothing else is held. */
static int serdev_tty_remove(device*dev){
	serdev_tty_rx_cancel(dev);
	return 0;
}

serial_driver serdev_tty_driver={
	.driver={
		.id="serdev-tty",
		.name="serdev tty bridge",
		.type=DRIVER_SERIAL,
		.data_size=sizeof(serdev_tty),
		.probe=serdev_tty_probe,
		.remove=serdev_tty_remove,
	},
	.getc=serdev_tty_getc,
	.putc=serdev_tty_putc,
	.read=serdev_tty_read,
	.write=serdev_tty_write,
	.rx_wait=serdev_tty_rx_wait,
	.rx_event_wait=serdev_tty_rx_wait,
	.rx_event_cancel=serdev_tty_rx_cancel,
	.tx_drain=serdev_tty_tx_drain,
};
