/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_INTERACTION_DISPLAY_HANDOFF_H
#define KERNEL_INTERACTION_DISPLAY_HANDOFF_H

#include<kernel/interaction/display/display-endpoint.h>
#include<kernel/mm/pinned-range.h>

typedef struct display_handoff display_handoff;

typedef struct display_handoff_frame{
	mm_pinned_region*memory;
	display_mode mode;
}display_handoff_frame;

typedef struct display_handoff_ops{
	/* Optional: whether the device can retain scanout in its current state. */
	bool(*supported)(device*dev);
	int(*prepare)(device*dev,const display_handoff_frame*frame,void**prepared);
	/* Tasks have retired. Drain may rebind scanout and must be reversible. */
	int(*drain)(device*dev,void*prepared);
	int(*rollback)(device*dev,void*prepared);
	void(*release)(device*dev,void*prepared);
	/* Confirm retained native scanout; no allocation or kernel worker is allowed. */
	int(*commit)(device*dev,void*prepared);
	/* Optional: keep the addresses a later prepare will scan memory at free
	 * from now on. EBUSY: they are already in use, choose other memory. */
	int(*reserve)(device*dev,mm_pinned_region*memory);
	/* Optional: undo reserve when memory is given back before a handoff. */
	int(*unreserve)(device*dev,mm_pinned_region*memory);
}display_handoff_ops;

/* The caller preserves memory in its kexec plan. The display pin prevents
 * mode replacement/unplug until cancellation or the irreversible commit;
 * framebuffer PA, pixels, dimensions and format never change at handoff. */
extern int display_handoff_prepare(display_endpoint*endpoint,const display_handoff_frame*frame,display_handoff**out);
extern int display_handoff_drain(display_handoff*handoff);
/* Failed rollback/release retains the reservation and memory until recovery. */
extern int display_handoff_rollback(display_handoff*handoff);
extern int display_handoff_release(display_handoff*handoff);
extern int display_handoff_commit(display_handoff*handoff);
extern bool display_endpoint_handoff_supported(display_endpoint*endpoint);
/* For memory that may become a handoff frame: 0 when the backend has nothing
 * to reserve, EBUSY when the memory cannot be scanned out natively. */
extern int display_endpoint_handoff_reserve(display_endpoint*endpoint,mm_pinned_region*memory);
extern int display_endpoint_handoff_unreserve(display_endpoint*endpoint,mm_pinned_region*memory);
/* Transfer a failed reversible lease to its endpoint without dropping pins.
 * The former owner must no longer access it; recovery takes that ownership. */
extern void display_handoff_abandon(display_handoff*handoff);
extern int display_endpoint_handoff_recover(display_endpoint*endpoint);

#endif
