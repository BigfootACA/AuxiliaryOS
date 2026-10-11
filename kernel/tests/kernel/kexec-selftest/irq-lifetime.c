/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kexec-test-private.h"
#include<kernel/core/irq-retirement.h>

static unsigned releases;

static void release_snapshot(irq_retirement_state*state){
	free(state->context);
	releases++;
}

static int unused_stop(const irq_retirement_state*state){
	(void)state;
	return 0;
}

void kexec_test_irq_lifetime(void){
	irq_retirement_state state={.context=malloc(32),.release=release_snapshot,.stop=unused_stop};
	if(!kexec_check(state.context!=NULL,"allocate a provider-owned IRQ retirement snapshot"))return;
	releases=0;
	irq_retirement_release(&state);
	kexec_check(releases==1&&!state.context&&!state.stop&&!state.primary,"release invalidates every cached retirement entry and frees its context");
	irq_retirement_release(&state);
	kexec_check(releases==1,"cancelled IRQ snapshot release is idempotent");
}
