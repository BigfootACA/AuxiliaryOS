/*
 * Small lock-free rings used by interrupt-driven serial ports.
 *
 * Each ring has one producer and one consumer. Drivers serialize interrupt and
 * polling consumers separately. Indices are monotonic, and a producer publishes
 * a slot only after writing it.
 */
#ifndef _KERNEL_SERIAL_RING_H
#define _KERNEL_SERIAL_RING_H

#include <defines.h>
#include <stdbool.h>
#include <stdint.h>

#define SERIAL_RING_ORDER 8U
#define SERIAL_RING_SIZE  (1U << SERIAL_RING_ORDER)
#define SERIAL_RING_MASK  (SERIAL_RING_SIZE - 1U)

typedef struct serial_ring{
	uint16_t data[SERIAL_RING_SIZE];
	uint32_t head;
	uint32_t tail;
}serial_ring;

static inline bool serial_ring_empty(const serial_ring*r){
	uint32_t head=__atomic_load_n(&r->head,__ATOMIC_ACQUIRE);
	uint32_t tail=__atomic_load_n(&r->tail,__ATOMIC_RELAXED);
	return head==tail;
}

static inline bool serial_ring_put(serial_ring*r,uint16_t value){
	uint32_t head=__atomic_load_n(&r->head,__ATOMIC_RELAXED);
	uint32_t tail=__atomic_load_n(&r->tail,__ATOMIC_ACQUIRE);
	if(unlikely(head-tail>=SERIAL_RING_SIZE))return false;
	r->data[head&SERIAL_RING_MASK]=value;
	__atomic_store_n(&r->head,head+1,__ATOMIC_RELEASE);
	return true;
}

static inline bool serial_ring_get(serial_ring*r,uint16_t*value){
	uint32_t tail=__atomic_load_n(&r->tail,__ATOMIC_RELAXED);
	uint32_t head=__atomic_load_n(&r->head,__ATOMIC_ACQUIRE);
	if(unlikely(tail==head))return false;
	if(value)*value=r->data[tail&SERIAL_RING_MASK];
	__atomic_store_n(&r->tail,tail+1,__ATOMIC_RELEASE);
	return true;
}

static inline bool serial_ring_has_space(const serial_ring*r){
	uint32_t head=__atomic_load_n(&r->head,__ATOMIC_RELAXED);
	uint32_t tail=__atomic_load_n(&r->tail,__ATOMIC_ACQUIRE);
	return head-tail<SERIAL_RING_SIZE;
}

#endif
