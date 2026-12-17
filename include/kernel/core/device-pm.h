/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_CORE_DEVICE_PM_H
#define KERNEL_CORE_DEVICE_PM_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>

/*
 * Device phase of system suspend (s2idle).
 *
 * A driver takes part by setting both driver.suspend and driver.resume;
 * device_register() refuses a driver with only one of them. The core calls
 * suspend on a STARTED device, consumers and children before their
 * suppliers and parents, before the scheduler freeze, and resume in the
 * exact reverse order after the thaw. Both run in task context on any CPU,
 * may sleep, allocate, take mutexes, queue and flush their own work and wait
 * for their IRQs, and must bound every wait themselves.
 *
 * suspend returns 0 once the device is quiet; resume is then called exactly
 * once. EBUSY or EAGAIN is a transient refusal; any other error means the
 * device failed and must be left running as if suspend was never called.
 * Either aborts the cycle: the devices already suspended are resumed in
 * reverse order, and the refusing one is not. A resume error is logged and
 * stops autosleep; the driver still owns its recovery.
 *
 * Callbacks must not:
 * - call suspend_inhibit*(), suspend_allow() or kern_reboot*(), or wait on a
 *   task that may be inside them;
 * - register, unregister, probe or remove a device, prepare a device handoff,
 *   or wait on work that does or retries any of those (pwrctrl, deferred PCIe
 *   bring-up): lifecycle mutations fail with EBUSY during the suspend pass;
 * - return with a spinlock held.
 * Hence a bus controller whose resume enumerates its children again (USB
 * host, PCIe root complex) cannot use these callbacks.
 *
 * Other tasks see the same EBUSY while the suspend pass runs. Deferred
 * probes get another pass when it ends; a PCI function bind refused then is
 * dropped, as it is during any device observation, until the next rescan.
 *
 * Order comes from the removal relation: the parent plus the firmware
 * supplier references (clocks, resets, power domains, IOMMUs, interconnects,
 * DMA, PHYs, PWMs, IIO channels, interrupts, GPIOs, regulators, pinctrl,
 * extcon, mailboxes, SMEM states, NVMEM cells and memory regions). A
 * dependency expressed only through an OF graph endpoint, an rpmsg/glink
 * channel, ACPI _DEP or iommu-map/msi-map is not seen; a driver that has one
 * must not implement the callbacks.
 *
 * Devices whose references form a cycle are ordered as one group: the core
 * breaks an edge inside the cycle, deepest device first, so a supplier in
 * the cycle may be suspended before a consumer in the same cycle. A driver
 * in such a cycle must tolerate that, or not implement the callbacks.
 *
 * A device is skipped, staying up for the whole cycle, unless every running
 * consumer and child also takes part; its own suppliers are then skipped
 * too. Between the suspend and resume passes a suspended device cannot be
 * removed or unregistered (EBUSY), and a new consumer or child defers its
 * probe until resume.
 */

typedef struct device_pm_cycle device_pm_cycle;
typedef struct device_pm_report{
	/* Device that refused or failed suspend, "" if none. */
	char device[64];
	/* Its errno, or ETIMEDOUT, ECANCELED, EBUSY or ENOMEM for the phase. */
	int error;
	/* First device whose resume failed, "" if none. */
	char resume_device[64];
	unsigned suspended,skipped,resume_errors;
}device_pm_report;

/*
 * Task context, no locks held. Returns the suspended set, possibly empty,
 * or NULL after rolling back, with the reason in report. The timeout bounds
 * the whole pass and is checked between callbacks; cancelled, if given, is
 * checked before every callback.
 */
extern device_pm_cycle*device_pm_suspend_all(
	uint64_t timeout_ms,bool(*cancelled)(void*),void*arg,device_pm_report*report
);
/* Resume in reverse order and free the cycle. Returns the first resume error. */
extern int device_pm_resume_all(device_pm_cycle*cycle,device_pm_report*report);
/* Id of the device whose callback runs now, for a transition that gives up. */
extern bool device_pm_current(char*id,size_t size);

#endif
