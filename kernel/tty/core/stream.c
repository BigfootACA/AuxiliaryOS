/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"tty-private.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/tty/serial.h>

struct tty_rx_subscription{
	list node;
	tty_endpoint*endpoint;
	tty_rx_wake wake;
	void*context;
	uint8_t*fifo;
	size_t capacity;
	size_t head;
	size_t count;
	uint64_t dropped;
	bool armed;
	wait_queue ready;
};

int tty_backend_enter(tty_port*port,device**backend){
	device*dev;
	int r=0;
	spinlock_lock(&port->lock);
	if(port->disconnected||!(dev=port->backend))r=ENODEV;
	else if(port->in_flight==UINT_MAX)r=EOVERFLOW;
	else port->in_flight++;
	spinlock_unlock(&port->lock);
	if(r)return r;
	spinlock_lock(&dev->lock);
	if(dev->status!=DEVICE_STARTED||!dev->driver||dev->driver->type!=DRIVER_SERIAL)r=ENODEV;
	spinlock_unlock(&dev->lock);
	if(r)tty_backend_exit(port);
	else *backend=dev;
	return r;
}

void tty_backend_exit(tty_port*port){
	spinlock_lock(&port->lock);
	if(WARN_ON(!port->in_flight)){
		spinlock_unlock(&port->lock);
		return;
	}
	port->in_flight--;
	spinlock_unlock(&port->lock);
	wait_queue_wake_all(&port->idle_wait);
}

int tty_endpoint_write(tty_endpoint*endpoint,bool nonblock,const void*data,size_t bytes,size_t*written){
	device*backend;
	ssize_t result;
	int r;
	if(!endpoint||!written||(!data&&bytes))RET(EINVAL);
	*written=0;
	if(!bytes)return 0;
	if(!endpoint->port->output_capable)RET(ENOTSUP);
	if((r=tty_backend_enter(endpoint->port,&backend)))return r;
	result=serial_call_write_flags(backend,nonblock,(uint8_t*)data,bytes,0);
	tty_backend_exit(endpoint->port);
	if(result<0)RET((int)-result);
	*written=(size_t)result;
	return 0;
}

int tty_endpoint_drain(tty_endpoint*endpoint){
	device*backend;
	bool supported;
	int r;
	if(!endpoint)RET(EINVAL);
	if((r=tty_backend_enter(endpoint->port,&backend)))return r;
	spinlock_lock(&backend->lock);
	supported=((serial_driver*)backend->driver)->tx_drain!=NULL;
	spinlock_unlock(&backend->lock);
	if(supported)r=serial_call_drain(backend);
	else r=ENOTSUP;
	tty_backend_exit(endpoint->port);
	return r;
}

int tty_endpoint_lend(tty_endpoint*endpoint,bool lent){
	device*backend;
	serial_lend lend;
	int r;
	if(!endpoint)RET(EINVAL);
	if((r=tty_backend_enter(endpoint->port,&backend)))return r;
	spinlock_lock(&backend->lock);
	lend=((serial_driver*)backend->driver)->lend;
	spinlock_unlock(&backend->lock);
	r=lend?lend(backend,lent):ENOTSUP;
	tty_backend_exit(endpoint->port);
	return r;
}

int tty_endpoint_lent_active(tty_endpoint*endpoint,bool active){
	device*backend;
	serial_lent_active set;
	int r;
	if(!endpoint)RET(EINVAL);
	if((r=tty_backend_enter(endpoint->port,&backend)))return r;
	spinlock_lock(&backend->lock);
	set=((serial_driver*)backend->driver)->lent_active;
	spinlock_unlock(&backend->lock);
	r=set?set(backend,active):ENOTSUP;
	tty_backend_exit(endpoint->port);
	return r;
}

void tty_rx_publish_locked(tty_port*port,uint8_t byte){
	list*entry;
	for(entry=list_first(port->subscribers);entry;entry=list_next(entry)){
		tty_rx_subscription*subscription=container_of(entry,tty_rx_subscription,node);
		if(subscription->count==subscription->capacity){
			if(subscription->dropped!=UINT64_MAX)subscription->dropped++;
			continue;
		}
		subscription->fifo[(subscription->head+subscription->count)%subscription->capacity]=byte;
		subscription->count++;
		if(subscription->count==1){
			wait_queue_wake_all(&subscription->ready);
			if(subscription->armed&&subscription->wake)subscription->wake(subscription->context);
		}
	}
}

void tty_rx_disconnect_locked(tty_port*port){
	list*entry;
	for(entry=list_first(port->subscribers);entry;entry=list_next(entry)){
		tty_rx_subscription*subscription=container_of(entry,tty_rx_subscription,node);
		wait_queue_wake_all(&subscription->ready);
		if(subscription->armed&&subscription->wake)subscription->wake(subscription->context);
	}
}

int tty_rx_subscribe(tty_endpoint*endpoint,size_t capacity,tty_rx_wake wake,void*context,tty_rx_subscription**out){
	tty_rx_subscription*subscription;
	tty_port*port;
	int r=0;
	if(!endpoint||!out||!capacity||capacity>TTY_RX_FIFO_MAX)RET(EINVAL);
	*out=NULL;
	port=endpoint->port;
	if(!port->input_capable)RET(ENOTSUP);
	if(!(subscription=zalloc(sizeof(*subscription))))RET(ENOMEM);
	if(!(subscription->fifo=malloc(capacity))){
		free(subscription);
		RET(ENOMEM);
	}
	subscription->endpoint=tty_endpoint_ref(endpoint);
	if(!subscription->endpoint){
		free(subscription->fifo);
		free(subscription);
		RET(EOVERFLOW);
	}
	subscription->capacity=capacity;
	subscription->ready=(wait_queue)wait_queue_initiator("tty-raw-ready");
	subscription->wake=wake;
	subscription->context=context;
	spinlock_lock(&port->lock);
	if(port->disconnected)r=ENODEV;
	else if(port->subscriber_count>=TTY_RX_SUBSCRIBERS_MAX)r=ENOSPC;
	else{
		list_obj_add(&port->subscribers,&subscription->node);
		port->subscriber_count++;
	}
	spinlock_unlock(&port->lock);
	if(r){
		tty_endpoint_put(subscription->endpoint);
		free(subscription->fifo);
		free(subscription);
		return r;
	}
	wait_queue_wake_all(&port->receiver_wait);
	if((r=tty_start_receiver(port))){
		tty_rx_unsubscribe(subscription);
		return r;
	}
	spinlock_lock(&port->lock);
	if(port->disconnected)r=ENODEV;
	else{
		*out=subscription;
		subscription->armed=true;
		if(subscription->count&&subscription->wake)subscription->wake(subscription->context);
	}
	spinlock_unlock(&port->lock);
	if(r)tty_rx_unsubscribe(subscription);
	if(r)return r;
	return 0;
}

int tty_rx_read(tty_rx_subscription*subscription,void*data,size_t capacity,size_t*read){
	tty_port*port;
	size_t count;
	int r=0;
	if(!subscription||!read||(!data&&capacity))RET(EINVAL);
	*read=0;
	if(!capacity)return 0;
	port=subscription->endpoint->port;
	spinlock_lock(&port->lock);
	count=MIN(capacity,subscription->count);
	if(!subscription->count)r=port->disconnected?ENODEV:EAGAIN;
	else{
		for(size_t index=0;index<count;index++)((uint8_t*)data)[index]=subscription->fifo[(subscription->head+index)%subscription->capacity];
		subscription->head=(subscription->head+count)%subscription->capacity;
		subscription->count-=count;
	}
	spinlock_unlock(&port->lock);
	*read=count;
	return r;
}

int tty_rx_reset(tty_rx_subscription*subscription){
	tty_port*port;
	int r;
	if(!subscription)RET(EINVAL);
	port=subscription->endpoint->port;
	spinlock_lock(&port->lock);
	subscription->head=subscription->count=0;
	subscription->dropped=0;
	r=port->disconnected?ENODEV:0;
	spinlock_unlock(&port->lock);
	return r;
}

int tty_rx_status(tty_rx_subscription*subscription,tty_rx_state*state){
	tty_port*port;
	if(!subscription||!state)RET(EINVAL);
	port=subscription->endpoint->port;
	spinlock_lock(&port->lock);
	state->available=subscription->count;
	state->dropped=subscription->dropped;
	state->disconnected=port->disconnected;
	spinlock_unlock(&port->lock);
	return 0;
}

int tty_rx_wait(tty_rx_subscription*subscription,uint64_t timeout_ms){
	int r=0;
	if(!subscription)return EINVAL;
	tty_port*port=subscription->endpoint->port;
	spinlock_lock(&port->lock);
	if(port->disconnected)r=ENODEV;
	else if(!subscription->count){
		if(!timeout_ms)r=ETIMEDOUT;
		else r=wait_queue_wait_guarded_timeout(&subscription->ready,&port->lock,timeout_ms);
	}
	spinlock_unlock(&port->lock);
	return r;
}

void tty_rx_unsubscribe(tty_rx_subscription*subscription){
	tty_port*port;
	if(!subscription)return;
	port=subscription->endpoint->port;
	spinlock_lock(&port->lock);
	list_obj_strip(&port->subscribers,&subscription->node);
	port->subscriber_count--;
	spinlock_unlock(&port->lock);
	tty_endpoint_put(subscription->endpoint);
	free(subscription->fifo);
	free(subscription);
}
