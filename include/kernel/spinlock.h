#ifndef _KERNEL_SPINLOCK_H
#define _KERNEL_SPINLOCK_H
#ifdef __cplusplus
extern "C"{
#endif
typedef struct spinlock spinlock;
#if defined(HAVE_uintn_t)
struct spinlock{
	volatile uintn_t val;
	volatile uintn_t cpu;
};
#if defined(static_assert)
static_assert(sizeof(spinlock)==WORD_SIZE*2,"spinlock size mismatch");
#endif
#define HAVE_spinlock
#endif
#if defined(header_func)
#if defined(HAVE_bool)
extern void spinlock_set_enabled(bool en);
#endif
extern void spinlock_init(spinlock*s);
extern int spinlock_locked(spinlock*s);
extern int spinlock_trylock(spinlock*s);
extern void spinlock_unlock(spinlock*s);
extern void spinlock_lock(spinlock*s);
#if defined(HAVE_uintn_t)
/*
 * Take a lock with interrupts masked on this cpu, and put the previous mask
 * back on release. A lock that an interrupt handler can also want must be
 * taken this way, or the handler deadlocks against the task it interrupted.
 * The saved value is returned rather than unconditionally unmasking, so
 * nesting inside an already masked region does not enable interrupts early.
 */
extern uintn_t spinlock_lock_irqsave(spinlock*s);
extern void spinlock_unlock_irqrestore(spinlock*s,uintn_t flags);
#endif
extern void spinlock_force_unlock_all(void);
extern void arch_spin_lock(spinlock*s);
extern int arch_spin_trylock(spinlock*s);
extern void arch_spin_unlock(spinlock*s);
#define spinlock_with(_s,_expr...) do{\
	spinlock_lock(_s);\
	_expr;\
	spinlock_unlock(_s);\
}while(0)
#define spinlock_with_val(_s,_type,_expr) ({\
	_type _val;\
	spinlock_with(_s,_val=(_expr));\
	(_val);\
})
#define spinlock_then_return(_s,_type,_expr) do{\
	return spinlock_with_val(_s,_type,_expr);\
}while(0)
#define spinlock_lock_func(_name,_ret,_arg,_val,_lock,_expr,_err,_end...) _ret _name _arg{\
	_ret ret;\
	if(unlikely(!(_expr)))return (_err);\
	spinlock_with(_lock,ret=(_name##_locked _val));\
	_end;\
	return ret;\
}
#define spinlock_lock_func_void(_name,_arg,_val,_lock,_expr,_end...) void _name _arg{\
	if(unlikely(!(_expr)))return;\
	spinlock_with(_lock,_name##_locked _val);\
	_end;\
}
#define spinlock_initiator (spinlock){0}
#define spinlock_acquire spinlock_lock
#define spinlock_release spinlock_unlock
#endif
#ifdef __cplusplus
}
#endif
#endif
