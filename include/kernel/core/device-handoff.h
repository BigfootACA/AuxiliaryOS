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
	/*
	 * Clock and power providers that check the state they hand over. Nothing
	 * may name one as a supplier, so it drains and stops after every other.
	 */
	DEVICE_HANDOFF_CLOCK_POWER,
}device_handoff_phase;

/*
 * What a participant did at its stop, kept for the next OS: report from the
 * stop (allocation-free); a later report under the same name replaces it.
 * A name longer than DEVICE_HANDOFF_RESULT_NAME-1 bytes is truncated and
 * the entry marked truncated; the field is always NUL padded. A report under
 * a new name once DEVICE_HANDOFF_RESULT_MAX names are kept is dropped and
 * counted (device_handoff_results_dropped), so the next OS can tell the
 * table is incomplete. The record it reads is described in
 * kernel/uefi/execution/handoff-results.h (version 2: dropped count in the
 * header, truncated flag in each entry).
 */
#define DEVICE_HANDOFF_RESULT_MAX 16U
#define DEVICE_HANDOFF_RESULT_NAME 24U
typedef struct device_handoff_result{
	char name[DEVICE_HANDOFF_RESULT_NAME];
	bool attempted;
	bool truncated;
	int rc;
}device_handoff_result;
extern void device_handoff_report(const char*name,bool attempted,int rc);
extern size_t device_handoff_results(device_handoff_result*out,size_t max);
extern size_t device_handoff_results_dropped(void);
extern void device_handoff_results_clear(void);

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
/* The deadline applies between callbacks; each callback still bounds its own
 * hardware wait. Zero keeps the existing unbounded drain for external callers.
 */
extern int device_handoff_drain_timeout(
	device_handoff_plan*plan,uint64_t timeout_ms
);
extern int device_handoff_cancel(device_handoff_plan*plan);
extern int device_handoff_destroy(device_handoff_plan*plan);
/* A stop failure is terminal; the caller must reset/finish, never resume host. */
extern int device_handoff_stop(device_handoff_plan*plan);
/* The participant whose stop failed, with its error, or NULL. */
extern const char*device_handoff_stop_failure(device_handoff_plan*plan,int*error);
extern device_handoff_state device_handoff_get_state(device_handoff_plan*plan);
extern size_t device_handoff_count(device_handoff_plan*plan);
/*
 * A device whose teardown removes child devices cannot stop once a plan has
 * captured participants. Its offline hook runs before that, while the machine
 * still schedules, and online brings it back when the handoff is abandoned.
 */
typedef struct device_handoff_offline device_handoff_offline;
struct device_handoff_offline{
	const char*name;
	int(*offline)(device_handoff_offline*hook);
	int(*online)(device_handoff_offline*hook);
	device_handoff_offline*next;
	/* Uses a device that has a hook too, such as a remote processor: goes first. */
	bool consumer;
	bool registered;
	bool offlined;
};

extern int device_handoff_offline_register(device_handoff_offline*hook);
/* EBUSY while the hook is offline. */
extern int device_handoff_offline_unregister(device_handoff_offline*hook);
/* Consumers, then the others in registration order; a failure brings back those already offline. */
extern int device_handoff_take_offline(void);
/* Every offline hook, in reverse order. */
extern void device_handoff_bring_online(void);

/*
 * A device that a boot debugger inside an EFI image drives itself, such as
 * the USB controller a KDNET DLL takes from the DBG2 table. Yield runs before
 * the image starts: the device is quiet and left powered, and stays out of
 * the later handoff. Restore runs only if the image returns without exiting
 * boot services.
 */
typedef struct device_debug_yield device_debug_yield;
/* A register window a boot debugger drives once the device is yielded. */
typedef struct device_debug_mmio{
	uint64_t base;
	uint64_t size;
}device_debug_mmio;
#define DEVICE_DEBUG_MMIO_MAX 4U
struct device_debug_yield{
	const char*name;
	int(*yield)(device_debug_yield*hook);
	void(*restore)(device_debug_yield*hook);
	/* Optional: the windows the debugger programs, at most max of them. */
	size_t(*mmio)(device_debug_yield*hook,device_debug_mmio*windows,size_t max);
	device_debug_yield*next;
	bool registered;
	bool yielded;
};

extern int device_debug_yield_register(device_debug_yield*hook);
/* EBUSY while the device is yielded. */
extern int device_debug_yield_unregister(device_debug_yield*hook);
/* Begins a reference-counted yield interval; one failure is logged and left alone.
 * Returns how many registered devices are held by the interval. */
extern size_t device_debug_yield_begin(void);
/* The register windows of every yielded device, at most max; returns how many. */
extern size_t device_debug_yield_mmio(device_debug_mmio*windows,size_t max);
/* Ends one interval reference and restores devices after the last one. */
extern void device_debug_yield_end(void);

/* Driver/bus lifecycle operations bracket their publication/removal callbacks.
 * A prepared snapshot rejects new mutations and refuses in-flight mutations. */
extern int device_handoff_mutation_begin(void);
extern void device_handoff_mutation_end(void);

#endif
