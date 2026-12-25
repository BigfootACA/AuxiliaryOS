/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kiosk-policy.h"
#include<errno.h>

int wm_kiosk_policy_enter(
	wm_kiosk_policy*policy,uint32_t window_id,uint64_t window_birth
){
	if(!policy||!window_id||!window_birth){errno=EINVAL;return -1;}
	/* One which is armed waits for its window. */
	if(policy->active&&policy->window_id){errno=EBUSY;return -1;}
	policy->window_id=window_id;
	policy->window_birth=window_birth;
	policy->active=true;
	return 0;
}

int wm_kiosk_policy_arm(wm_kiosk_policy*policy){
	if(!policy){errno=EINVAL;return -1;}
	*policy=(wm_kiosk_policy){.active=true};
	return 0;
}

int wm_kiosk_policy_exit(wm_kiosk_policy*policy){
	if(!policy){errno=EINVAL;return -1;}
	if(!policy->active){errno=ENOENT;return -1;}
	*policy=(wm_kiosk_policy){0};
	return 0;
}

bool wm_kiosk_policy_allows(
	const wm_kiosk_policy*policy,uint32_t window_id,uint64_t window_birth
){
	return !policy||!policy->active||
		(policy->window_id==window_id&&policy->window_birth==window_birth);
}
