/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_CORE_DEVICE_HANDOFF_H
#define KERNEL_CORE_DEVICE_HANDOFF_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>

typedef struct device_handoff_participant device_handoff_participant;
typedef struct device_handoff_plan device_handoff_plan;
struct device;

typedef enum device_handoff_state{
	DEVICE_HANDOFF_PREPARING,
	DEVICE_HANDOFF_READY,
	DEVICE_HANDOFF_DRAINING,
	DEVICE_HANDOFF_DRAINED,
	DEVICE_HANDOFF_STOPPING,
	DEVICE_HANDOFF_STOPPED,
	DEVICE_HANDOFF_CANCELLED,
}device_handoff_state;

typedef enum device_handoff_phase{
	DEVICE_HANDOFF_PRODUCER,
	/* After every producer, whether or not it declared the IOMMU it uses. */
	DEVICE_HANDOFF_IOMMU,
	DEVICE_HANDOFF_INTERRUPT_TRANSLATOR,
}device_handoff_phase;

typedef struct device_handoff_ops{
	/* Prepare retains resources only; release handles partial preparation. */
	int(*prepare)(device_handoff_participant*participant,void**prepared);
	/* Drain is reversible and runs while normal scheduling/IRQs are available. */
	int(*drain)(device_handoff_participant*participant,void*prepared);
	void(*rollback)(device_handoff_participant*participant,void*prepared);
	void(*release)(device_handoff_participant*participant,void*prepared);
	/* Stop is irreversible, allocation-free, and confirms the hardware stopped. */
	int(*stop)(device_handoff_participant*participant,void*prepared);
	/* Read-only under DMA registry spinlocks; no allocation or other locks. */
	bool(*owns_dma)(device_handoff_participant*participant,void*prepared,struct device*owner);
}device_handoff_ops;

struct device_handoff_participant{
	const char*name;
	const device_handoff_ops*ops;
	void*context;
	/* Suppliers stay available until all consumers have drained/stopped. */
	device_handoff_participant*const*suppliers;
	size_t supplier_count;
	/* Among dependency leaves, stop ordinary producers before IRQ DMA. */
	device_handoff_phase phase;
	device_handoff_participant*registry_next;
	unsigned pins;
	bool registered;
};

/* Participant, name, methods and supplier array remain immutable while
 * registered. Unregister returns EBUSY while a plan pins any participant. */
extern int device_handoff_register(device_handoff_participant*participant);
extern int device_handoff_unregister(device_handoff_participant*participant);
extern device_handoff_plan*device_handoff_prepare(void);
/* Wait for in-flight lifecycle callbacks before reserving topology. Runs only
 * with normal scheduling/IRQs; zero keeps the nonblocking prepare contract. */
extern device_handoff_plan*device_handoff_prepare_timeout(uint64_t timeout_ms);
extern int device_handoff_drain(device_handoff_plan*plan);
extern int device_handoff_cancel(device_handoff_plan*plan);
extern int device_handoff_destroy(device_handoff_plan*plan);
/* A stop failure is terminal; the caller must reset/finish, never resume host. */
extern int device_handoff_stop(device_handoff_plan*plan);
/* The participant whose stop failed, with its error, or NULL. */
extern const char*device_handoff_stop_failure(device_handoff_plan*plan,int*error);
extern device_handoff_state device_handoff_get_state(device_handoff_plan*plan);
extern size_t device_handoff_count(device_handoff_plan*plan);
/* Driver/bus lifecycle operations bracket their publication/removal callbacks.
 * A prepared snapshot rejects new mutations and refuses in-flight mutations. */
extern int device_handoff_mutation_begin(void);
extern void device_handoff_mutation_end(void);

#endif
