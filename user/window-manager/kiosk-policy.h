/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_WINDOW_MANAGER_KIOSK_POLICY_H
#define AUXILIARYOS_USER_WINDOW_MANAGER_KIOSK_POLICY_H

#include<stdbool.h>
#include<stdint.h>

typedef struct wm_kiosk_policy wm_kiosk_policy;

struct wm_kiosk_policy{
	uint32_t window_id;
	bool active;
};

/* Entering binds the policy to one nonzero client window. */
extern int wm_kiosk_policy_enter(wm_kiosk_policy*policy,uint32_t window_id);
extern int wm_kiosk_policy_exit(wm_kiosk_policy*policy);
extern bool wm_kiosk_policy_allows(
	const wm_kiosk_policy*policy,uint32_t window_id
);

#endif
