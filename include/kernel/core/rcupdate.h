/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_CORE_RCUPDATE_H
#define _KERNEL_CORE_RCUPDATE_H

struct rcu_head{
	struct rcu_head*next;
	void(*func)(struct rcu_head*head);
};

#define rcu_dereference(p) __atomic_load_n(&(p),__ATOMIC_ACQUIRE)
#define rcu_access_pointer(p) __atomic_load_n(&(p),__ATOMIC_RELAXED)
#define rcu_assign_pointer(p,v) __atomic_store_n(&(p),(v),__ATOMIC_RELEASE)
#define RCU_INIT_POINTER(p,v) __atomic_store_n(&(p),(v),__ATOMIC_RELAXED)

extern void rcu_read_lock(void);
extern void rcu_read_unlock(void);
extern void call_rcu(struct rcu_head*head,void(*func)(struct rcu_head*head));
extern void synchronize_rcu(void);
extern void rcu_barrier(void);
/* For sched_lock_release(): the wake that a section holding it owed. */
extern void rcu_run_deferred(void);
#endif
