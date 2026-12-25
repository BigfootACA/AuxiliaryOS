/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_WINDOW_MANAGER_KIOSK_POLICY_H
#define AUXILIARYOS_USER_WINDOW_MANAGER_KIOSK_POLICY_H

#include<stdbool.h>
#include<stdint.h>

typedef struct wm_kiosk_policy wm_kiosk_policy;

/* An id is free for anyone to take once its window is gone; its birth is not. */
struct wm_kiosk_policy{
	uint32_t window_id;
	uint64_t window_birth;
	bool active;
};

/* Entering binds the policy to one nonzero client window. */
extern int wm_kiosk_policy_enter(
	wm_kiosk_policy*policy,uint32_t window_id,uint64_t window_birth
);
/* Confinement with no window yet: nothing is allowed until one is entered. */
extern int wm_kiosk_policy_arm(wm_kiosk_policy*policy);
extern int wm_kiosk_policy_exit(wm_kiosk_policy*policy);
extern bool wm_kiosk_policy_allows(
	const wm_kiosk_policy*policy,uint32_t window_id,uint64_t window_birth
);

#endif
