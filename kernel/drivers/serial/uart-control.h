/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_SERIAL_UART_CONTROL_H
#define KERNEL_SERIAL_UART_CONTROL_H

#include<assert.h>
#include<errno.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/core/of.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/sync.h>

#define UART_DEFAULT_BAUD 115200U
#define UART_DEFAULT_DATA_BITS 8U

typedef struct uart_control_guard{
	device*dev;
	spinlock*tx;
	spinlock*rx;
	spinlock*control;
	uintn_t flags;
}uart_control_guard;

/* No spinlock is retained while clock providers or the configuration mutex sleep. */
static inline int uart_control_clock_rate(device*dev,const char*name,bool index_fallback,uint64_t*rate){
	uint32_t frequency=0;
	clk*clock;
	int r;
	if(of_read_u32(&dev->of,"clock-frequency",&frequency)==0&&frequency){
		*rate=frequency;
		return 0;
	}
	clock=clk_get(dev,name);
	if(!clock){
		r=errno;
		if(r!=ENOENT&&r!=EINVAL&&r!=ENODEV)return r?:ENODATA;
		if(!index_fallback)return r?:ENODATA;
		if(!(clock=clk_get_index(dev,0)))return errno?:ENODATA;
	}
	*rate=clk_get_rate(clock);
	clk_put(clock);
	return *rate?0:ENODATA;
}

/* Serial output takes dev->lock before dev->tx_lock; never wait behind either. */
static inline void uart_control_tx_owner_set(spinlock*lock){
	cpu*c=cpu_get_current();
	__atomic_store_n(&lock->cpu,c?c->index:UINTN_MAX,__ATOMIC_RELEASE);
}

static inline void uart_control_tx_owner_clear(spinlock*lock){
	__atomic_store_n(&lock->cpu,UINTN_MAX,__ATOMIC_RELEASE);
}

static inline int uart_control_trylock(uart_control_guard*guard,device*dev,spinlock*tx,spinlock*rx,spinlock*control){
	if(spinlock_trylock(&dev->lock))return EBUSY;
	if(dev->status!=DEVICE_STARTED){
		spinlock_unlock(&dev->lock);
		return ENODEV;
	}
	if(spinlock_trylock(&dev->tx_lock)){
		spinlock_unlock(&dev->lock);
		return EBUSY;
	}
	uintn_t flags=irq_save();
	if(spinlock_trylock(tx))goto busy;
	uart_control_tx_owner_set(tx);
	if(spinlock_trylock(rx))goto busy_tx;
	if(spinlock_trylock(control))goto busy_rx;
	*guard=(uart_control_guard){.dev=dev,.tx=tx,.rx=rx,.control=control,.flags=flags};
	return 0;
	busy_rx:
	spinlock_unlock(rx);
	busy_tx:
	uart_control_tx_owner_clear(tx);
	spinlock_unlock(tx);
	busy:
	spinlock_unlock(&dev->tx_lock);
	spinlock_unlock(&dev->lock);
	irq_restore(flags);
	return EBUSY;
}

static inline void uart_control_unlock(uart_control_guard*guard){
	spinlock_unlock(guard->control);
	spinlock_unlock(guard->rx);
	uart_control_tx_owner_clear(guard->tx);
	spinlock_unlock(guard->tx);
	spinlock_unlock(&guard->dev->tx_lock);
	spinlock_unlock(&guard->dev->lock);
	irq_restore(guard->flags);
}

static inline uint64_t uart_control_divide_round(uint64_t numerator,uint64_t denominator){
	uint64_t quotient=numerator/denominator;
	uint64_t remainder=numerator%denominator;
	return quotient+(remainder>=denominator-remainder);
}

#endif
