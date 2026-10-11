/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_CORE_RESET_HANDOFF_H
#define KERNEL_CORE_RESET_HANDOFF_H

#include<defines.h>
#include<stdint.h>
#include<list.h>

typedef enum reset_handoff_conduit{
	RESET_HANDOFF_UNAVAILABLE,
	RESET_HANDOFF_SMC,
	RESET_HANDOFF_HVC,
}reset_handoff_conduit;

/* Values only: no old kernel object, lock, executable callback or MMU alias
 * may be required by the consumer after the machine has been handed over. */
typedef struct reset_handoff_state{
	reset_handoff_conduit conduit;
	uint32_t cold;
	uint32_t warm;
	uint32_t power_off;
	uint64_t warm_argument;
}reset_handoff_state;

typedef struct reset_handoff_provider{
	list node;
	const char*name;
	int(*snapshot)(reset_handoff_state*state);
}reset_handoff_provider;

extern int reset_handoff_register(reset_handoff_provider*provider);
extern int reset_handoff_unregister(reset_handoff_provider*provider);
extern int reset_handoff_capture(reset_handoff_state*state);

#endif
