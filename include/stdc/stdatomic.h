/* C11 atomics backed by the compiler's lock-free __atomic operations. */
#ifndef _STDATOMIC_H
#define _STDATOMIC_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

#define ATOMIC_BOOL_LOCK_FREE     __GCC_ATOMIC_BOOL_LOCK_FREE
#define ATOMIC_CHAR_LOCK_FREE     __GCC_ATOMIC_CHAR_LOCK_FREE
#define ATOMIC_SHORT_LOCK_FREE    __GCC_ATOMIC_SHORT_LOCK_FREE
#define ATOMIC_INT_LOCK_FREE      __GCC_ATOMIC_INT_LOCK_FREE
#define ATOMIC_LONG_LOCK_FREE     __GCC_ATOMIC_LONG_LOCK_FREE
#define ATOMIC_LLONG_LOCK_FREE    __GCC_ATOMIC_LLONG_LOCK_FREE
#define ATOMIC_POINTER_LOCK_FREE  __GCC_ATOMIC_POINTER_LOCK_FREE

typedef enum memory_order{
	memory_order_relaxed=__ATOMIC_RELAXED,
	memory_order_consume=__ATOMIC_CONSUME,
	memory_order_acquire=__ATOMIC_ACQUIRE,
	memory_order_release=__ATOMIC_RELEASE,
	memory_order_acq_rel=__ATOMIC_ACQ_REL,
	memory_order_seq_cst=__ATOMIC_SEQ_CST,
}memory_order;

#define ATOMIC_VAR_INIT(_v) (_v)
#define atomic_init(_p,_v) __atomic_store_n(__atomic_ptr(_p),(_v),__ATOMIC_RELAXED)

typedef _Atomic _Bool atomic_bool;
typedef _Atomic char atomic_char;
typedef _Atomic signed char atomic_schar;
typedef _Atomic unsigned char atomic_uchar;
typedef _Atomic short atomic_short;
typedef _Atomic unsigned short atomic_ushort;
typedef _Atomic int atomic_int;
typedef _Atomic unsigned atomic_uint;
typedef _Atomic long atomic_long;
typedef _Atomic unsigned long atomic_ulong;
typedef _Atomic long long atomic_llong;
typedef _Atomic unsigned long long atomic_ullong;
typedef _Atomic int_least8_t atomic_int_least8_t;
typedef _Atomic uint_least8_t atomic_uint_least8_t;
typedef _Atomic int_least16_t atomic_int_least16_t;
typedef _Atomic uint_least16_t atomic_uint_least16_t;
typedef _Atomic int_least32_t atomic_int_least32_t;
typedef _Atomic uint_least32_t atomic_uint_least32_t;
typedef _Atomic int_least64_t atomic_int_least64_t;
typedef _Atomic uint_least64_t atomic_uint_least64_t;
typedef _Atomic int_fast8_t atomic_int_fast8_t;
typedef _Atomic uint_fast8_t atomic_uint_fast8_t;
typedef _Atomic int_fast16_t atomic_int_fast16_t;
typedef _Atomic uint_fast16_t atomic_uint_fast16_t;
typedef _Atomic int_fast32_t atomic_int_fast32_t;
typedef _Atomic uint_fast32_t atomic_uint_fast32_t;
typedef _Atomic int_fast64_t atomic_int_fast64_t;
typedef _Atomic uint_fast64_t atomic_uint_fast64_t;
typedef _Atomic intptr_t atomic_intptr_t;
typedef _Atomic uintptr_t atomic_uintptr_t;
typedef _Atomic size_t atomic_size_t;
typedef _Atomic ptrdiff_t atomic_ptrdiff_t;

#define atomic_thread_fence(_o) __atomic_thread_fence((_o))
#define atomic_signal_fence(_o) __atomic_signal_fence((_o))
/* Clang rejects atomic-qualified pointers in the typed __atomic builtins. */
#define __atomic_ptr(_p) ((__typeof_unqual__(*(_p))*)(_p))
#define atomic_is_lock_free(_p) __atomic_is_lock_free(sizeof(*(_p)),__atomic_ptr(_p))
#define atomic_store_explicit(_p,_v,_o) __atomic_store_n(__atomic_ptr(_p),(_v),(_o))
#define atomic_load_explicit(_p,_o) __atomic_load_n(__atomic_ptr(_p),(_o))
#define atomic_exchange_explicit(_p,_v,_o) __atomic_exchange_n(__atomic_ptr(_p),(_v),(_o))
#define atomic_compare_exchange_strong_explicit(_p,_e,_d,_s,_f) \
	__atomic_compare_exchange_n(__atomic_ptr(_p),(_e),(_d),false,(_s),(_f))
#define atomic_compare_exchange_weak_explicit(_p,_e,_d,_s,_f) \
	__atomic_compare_exchange_n(__atomic_ptr(_p),(_e),(_d),true,(_s),(_f))
#define atomic_fetch_add_explicit(_p,_v,_o) __atomic_fetch_add(__atomic_ptr(_p),(_v),(_o))
#define atomic_fetch_sub_explicit(_p,_v,_o) __atomic_fetch_sub(__atomic_ptr(_p),(_v),(_o))
#define atomic_fetch_or_explicit(_p,_v,_o) __atomic_fetch_or(__atomic_ptr(_p),(_v),(_o))
#define atomic_fetch_xor_explicit(_p,_v,_o) __atomic_fetch_xor(__atomic_ptr(_p),(_v),(_o))
#define atomic_fetch_and_explicit(_p,_v,_o) __atomic_fetch_and(__atomic_ptr(_p),(_v),(_o))

#define atomic_store(_p,_v) atomic_store_explicit((_p),(_v),memory_order_seq_cst)
#define atomic_load(_p) atomic_load_explicit((_p),memory_order_seq_cst)
#define atomic_exchange(_p,_v) atomic_exchange_explicit((_p),(_v),memory_order_seq_cst)
#define atomic_compare_exchange_strong(_p,_e,_d) \
	atomic_compare_exchange_strong_explicit((_p),(_e),(_d),memory_order_seq_cst,memory_order_seq_cst)
#define atomic_compare_exchange_weak(_p,_e,_d) \
	atomic_compare_exchange_weak_explicit((_p),(_e),(_d),memory_order_seq_cst,memory_order_seq_cst)
#define atomic_fetch_add(_p,_v) atomic_fetch_add_explicit((_p),(_v),memory_order_seq_cst)
#define atomic_fetch_sub(_p,_v) atomic_fetch_sub_explicit((_p),(_v),memory_order_seq_cst)
#define atomic_fetch_or(_p,_v) atomic_fetch_or_explicit((_p),(_v),memory_order_seq_cst)
#define atomic_fetch_xor(_p,_v) atomic_fetch_xor_explicit((_p),(_v),memory_order_seq_cst)
#define atomic_fetch_and(_p,_v) atomic_fetch_and_explicit((_p),(_v),memory_order_seq_cst)

typedef struct atomic_flag{ _Atomic unsigned char value; }atomic_flag;
#define ATOMIC_FLAG_INIT {0}
#define atomic_flag_test_and_set_explicit(_p,_o) \
	__atomic_test_and_set(__atomic_ptr(&(_p)->value),(_o))
#define atomic_flag_clear_explicit(_p,_o) __atomic_clear(__atomic_ptr(&(_p)->value),(_o))
#define atomic_flag_test_and_set(_p) \
	atomic_flag_test_and_set_explicit((_p),memory_order_seq_cst)
#define atomic_flag_clear(_p) \
	atomic_flag_clear_explicit((_p),memory_order_seq_cst)

#endif
