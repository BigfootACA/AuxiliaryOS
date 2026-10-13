//
// Created by bigfoot on 2023/10/11.
//

#include<assert.h>
#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<limits.h>
#include<stdbool.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/irq.h>
#include<platform.h>

static spinlock*locked=NULL;
static bool lock_enabled=false;

void spinlock_set_enabled(bool en){
	lock_enabled=en;
}

void spinlock_init(spinlock*s){
	s->val=0;
	s->cpu=UINTN_MAX;
	mem_barrier();
}

int spinlock_locked(spinlock*s){
	if(!lock_enabled)return 0;
	mem_barrier();
	return s->val;
}

int spinlock_trylock(spinlock*s){
	/*
	 * A lock is a real no-op before the scheduler/interrupt machinery is
	 * enabled.  Keep trylock's normal contract (zero means acquired) in
	 * that phase as well; callers must not silently skip protected work
	 * during early boot.
	 */
	if(!lock_enabled)return 0;
	mem_barrier();
	int r=arch_spin_trylock(s);
	mem_barrier();
	return r;
}

void spinlock_unlock(spinlock*s){
	if(!lock_enabled)return;
	mem_barrier();
	arch_spin_unlock(s);
	mem_barrier();
}

void spinlock_lock(spinlock*s){
	if(!lock_enabled)return;
	mem_barrier();
	arch_spin_lock(s);
	mem_barrier();
}

/*
 * The interrupt masking has to happen before the lock is taken, not after.
 * Between the two an interrupt could arrive, and a handler that wanted this
 * lock would spin on it forever waiting for a task that cannot run until the
 * handler returns.
 */
uintn_t spinlock_lock_irqsave(spinlock*s){
	uintn_t flags=irq_save();
	spinlock_lock(s);
	return flags;
}

void spinlock_unlock_irqrestore(spinlock*s,uintn_t flags){
	spinlock_unlock(s);
	irq_restore(flags);
}

void spinlock_force_unlock_all(void){
	if(!lock_enabled)return;
	if(!locked)return;
	arch_spin_unlock(locked);
	locked->cpu=UINTN_MAX;
}
