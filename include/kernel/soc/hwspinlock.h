/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_HWSPINLOCK_H
#define _KERNEL_HWSPINLOCK_H

#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/core/spinlock.h>

typedef struct device device;
typedef union of_node of_node;
typedef struct hwspinlock hwspinlock;
typedef struct hwspinlock_device hwspinlock_device;
typedef struct hwspinlock_ops hwspinlock_ops;
typedef hwspinlock*(*hwspinlock_xlate_fn)(
	hwspinlock_device*bank,const uint32_t*args,unsigned count
);

#define HWLOCK_IRQSTATE 1

struct hwspinlock_ops{
	int(*trylock)(hwspinlock*lock);
	void(*unlock)(hwspinlock*lock);
	int(*bust)(hwspinlock*lock,unsigned id);
	void(*relax)(hwspinlock*lock);
};

struct hwspinlock{
	hwspinlock_device*bank;
	spinlock lock;
	void*priv;
	bool requested;
};

struct hwspinlock_device{
	device*dev;
	const hwspinlock_ops*ops;
	int base_id;
	unsigned num_locks;
	hwspinlock_xlate_fn of_xlate;
	hwspinlock_device*next;
	bool registered;
	hwspinlock lock[];
};

extern int hwspin_lock_register(
	hwspinlock_device*bank,device*dev,const hwspinlock_ops*ops,
	int base_id,unsigned num_locks
);
extern int hwspin_lock_unregister(hwspinlock_device*bank);
extern hwspinlock*hwspin_lock_request(void);
extern hwspinlock*hwspin_lock_request_specific(unsigned id);
extern int hwspin_lock_free(hwspinlock*lock);
extern int hwspin_lock_bust(hwspinlock*lock,unsigned id);
extern int hwspin_lock_to_id(const hwspinlock*lock);

extern int of_hwspin_lock_get_id(of_node*node,int index);
extern int of_hwspin_lock_get_id_by_name(of_node*node,const char*name);
extern int of_hwspin_lock_get_id_byname(of_node*node,const char*name);

extern int __hwspin_trylock(hwspinlock*lock,int mode,uintn_t*flags);
extern int __hwspin_lock_timeout(
	hwspinlock*lock,unsigned timeout_ms,int mode,uintn_t*flags
);
extern void __hwspin_unlock(hwspinlock*lock,int mode,uintn_t*flags);

static inline int hwspin_trylock(hwspinlock*lock){
	return __hwspin_trylock(lock,0,NULL);
}

static inline int hwspin_trylock_irqsave(hwspinlock*lock,uintn_t*flags){
	return __hwspin_trylock(lock,HWLOCK_IRQSTATE,flags);
}

static inline int hwspin_lock_timeout(hwspinlock*lock,unsigned timeout_ms){
	return __hwspin_lock_timeout(lock,timeout_ms,0,NULL);
}

static inline int hwspin_lock_timeout_irqsave(
	hwspinlock*lock,unsigned timeout_ms,uintn_t*flags
){
	return __hwspin_lock_timeout(lock,timeout_ms,HWLOCK_IRQSTATE,flags);
}

static inline void hwspin_unlock(hwspinlock*lock){
	__hwspin_unlock(lock,0,NULL);
}

static inline void hwspin_unlock_irqrestore(hwspinlock*lock,uintn_t flags){
	__hwspin_unlock(lock,HWLOCK_IRQSTATE,&flags);
}

#endif
