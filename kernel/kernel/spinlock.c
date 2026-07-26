//
// Created by bigfoot on 2023/10/11.
//

#include<assert.h>
#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<limits.h>
#include<stdbool.h>
#include<kernel/kernel.h>
#include<kernel/spinlock.h>
#include<platform.h>

static spinlock*locked=NULL;
static bool lock_enabled=false;

void spinlock_set_enabled(bool en){
	lock_enabled=en;
}

void spinlock_init(spinlock*s){
	s->val=0;
	s->cpu=UINT64_MAX;
	mem_barrier();
}

int spinlock_locked(spinlock*s){
	if(!lock_enabled)return 0;
	mem_barrier();
	return s->val;
}

int spinlock_trylock(spinlock*s){
	if(!lock_enabled)return 1;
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

void spinlock_force_unlock_all(void){
	if(!lock_enabled)return;
	if(!locked)return;
	arch_spin_unlock(locked);
	locked->cpu=UINT32_MAX;
}
