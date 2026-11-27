/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_VIDEO_KIOSK_GUARD_H
#define _KERNEL_VIDEO_KIOSK_GUARD_H

#include<stdint.h>
#include<stdbool.h>

typedef enum kiosk_guard_state{
	KIOSK_GUARD_NORMAL=0,
	KIOSK_GUARD_KIOSK_ACTIVE,
	KIOSK_GUARD_RECOVERY_LOCKED,
}kiosk_guard_state;

typedef struct kiosk_guard_status{
	kiosk_guard_state state;
	uint64_t generation;
	uint64_t display_epoch;
	uint64_t input_epoch;
	/* True until an external measured boot source is installed. */
	bool online_app_only;
}kiosk_guard_status;

extern int kiosk_guard_display_check(const void*owner);
extern int kiosk_guard_input_check(bool synthetic);
extern int kiosk_guard_status_get(kiosk_guard_status*status);
extern int kiosk_guard_activate(void);
extern int kiosk_guard_recover(void);
extern int kiosk_guard_boot_unavailable(void);

#endif
