#ifndef _KERNEL_ATOMIC_H
#define _KERNEL_ATOMIC_H
#ifdef __cplusplus
extern "C"{
#endif
typedef struct atomic32 atomic32;
typedef struct atomic64 atomic64;
#if defined(HAVE_uint32_t)
struct atomic32{
	volatile uint32_t counter;
};
#if defined(header_func)&&defined(force_inline)
header_func force_inline void atomic32_init(atomic32*v){
	v->counter=0;
}
header_func force_inline uint32_t atomic32_read(atomic32*v){
	return v->counter;
}
header_func force_inline uint32_t atomic32_set(atomic32*v,uint32_t i){
	return (v->counter=i);
}
header_func force_inline uint32_t atomic32_or(atomic32*v,uint32_t i){
	return __sync_or_and_fetch(&v->counter,i);
}
header_func force_inline uint32_t atomic32_xor(atomic32*v,uint32_t i){
	return __sync_xor_and_fetch(&v->counter,i);
}
header_func force_inline uint32_t atomic32_and(atomic32*v,uint32_t i){
	return __sync_and_and_fetch(&v->counter,i);
}
header_func force_inline uint32_t atomic32_nand(atomic32*v,uint32_t i){
	return __atomic_nand_fetch(&v->counter,i,__ATOMIC_SEQ_CST);
}
header_func force_inline uint32_t atomic32_add(atomic32*v,uint32_t i){
	return __sync_add_and_fetch(&v->counter,i);
}
header_func force_inline uint32_t atomic32_sub(atomic32*v,uint32_t i){
	return __sync_sub_and_fetch(&v->counter,i);
}
header_func force_inline uint32_t atomic32_inc(atomic32*v){
	return __sync_fetch_and_add(&v->counter,1);
}
header_func force_inline uint32_t atomic32_dec(atomic32*v){
	return __sync_fetch_and_sub(&v->counter,1);
}
header_func force_inline uint32_t atomic32_dec_and_test(atomic32*v){
	return !(__sync_sub_and_fetch(&v->counter,1));
}
header_func force_inline uint32_t atomic32_inc_and_test(atomic32*v){
	return !(__sync_add_and_fetch(&v->counter,1));
}
header_func force_inline uint32_t atomic32_sub_and_test(atomic32*v,uint32_t i){
	return !(__sync_sub_and_fetch(&v->counter,i));
}
header_func force_inline uint32_t atomic32_add_and_test(atomic32*v,uint32_t i){
	return !(__sync_add_and_fetch(&v->counter,i));
}
header_func force_inline uint32_t atomic32_test_and_dec(atomic32*v){
	return !(__sync_fetch_and_sub(&v->counter,1));
}
header_func force_inline uint32_t atomic32_test_and_inc(atomic32*v){
	return !(__sync_fetch_and_add(&v->counter,1));
}
header_func force_inline uint32_t atomic32_test_and_sub(atomic32*v,uint32_t i){
	return !(__sync_fetch_and_sub(&v->counter,i));
}
header_func force_inline uint32_t atomic32_test_and_add(atomic32*v,uint32_t i){
	return !(__sync_fetch_and_add(&v->counter,i));
}
header_func force_inline uint32_t atomic32_test_and_set(atomic32*v,uint32_t i){
	return __sync_lock_test_and_set(&v->counter,i);
}
header_func force_inline int atomic32_has_flag(atomic32*v,uint32_t flag){
	return (atomic32_read(v)&flag)==flag;
}
header_func force_inline void atomic32_release(atomic32*v){
	__sync_lock_release(&v->counter);
}
#define ATOMIC32_VALUE(_val) (atomic32){.counter=(_val)}
#define HAVE_atomic32
#endif
#endif
#if defined(HAVE_uint64_t)
struct atomic64{
	volatile uint64_t counter;
};
#if defined(header_func)&&defined(force_inline)
header_func force_inline void atomic64_init(atomic64*v){
	v->counter=0;
}
header_func force_inline uint64_t atomic64_read(atomic64*v){
	return v->counter;
}
header_func force_inline uint64_t atomic64_set(atomic64*v,uint64_t i){
	return (v->counter=i);
}
header_func force_inline uint64_t atomic64_or(atomic64*v,uint64_t i){
	return __sync_or_and_fetch(&v->counter,i);
}
header_func force_inline uint64_t atomic64_xor(atomic64*v,uint64_t i){
	return __sync_xor_and_fetch(&v->counter,i);
}
header_func force_inline uint64_t atomic64_and(atomic64*v,uint64_t i){
	return __sync_and_and_fetch(&v->counter,i);
}
header_func force_inline uint64_t atomic64_nand(atomic64*v,uint64_t i){
	return __atomic_nand_fetch(&v->counter,i,__ATOMIC_SEQ_CST);
}
header_func force_inline uint64_t atomic64_add(atomic64*v,uint64_t i){
	return __sync_add_and_fetch(&v->counter,i);
}
header_func force_inline uint64_t atomic64_sub(atomic64*v,uint64_t i){
	return __sync_sub_and_fetch(&v->counter,i);
}
header_func force_inline uint64_t atomic64_inc(atomic64*v){
	return __sync_fetch_and_add(&v->counter,1);
}
header_func force_inline uint64_t atomic64_dec(atomic64*v){
	return __sync_fetch_and_sub(&v->counter,1);
}
header_func force_inline uint64_t atomic64_dec_and_test(atomic64*v){
	return !(__sync_sub_and_fetch(&v->counter,1));
}
header_func force_inline uint64_t atomic64_inc_and_test(atomic64*v){
	return !(__sync_add_and_fetch(&v->counter,1));
}
header_func force_inline uint64_t atomic64_sub_and_test(atomic64*v,uint64_t i){
	return !(__sync_sub_and_fetch(&v->counter,i));
}
header_func force_inline uint64_t atomic64_add_and_test(atomic64*v,uint64_t i){
	return !(__sync_add_and_fetch(&v->counter,i));
}
header_func force_inline uint64_t atomic64_test_and_dec(atomic64*v){
	return !(__sync_fetch_and_sub(&v->counter,1));
}
header_func force_inline uint64_t atomic64_test_and_inc(atomic64*v){
	return !(__sync_fetch_and_add(&v->counter,1));
}
header_func force_inline uint64_t atomic64_test_and_sub(atomic64*v,uint64_t i){
	return !(__sync_fetch_and_sub(&v->counter,i));
}
header_func force_inline uint64_t atomic64_test_and_add(atomic64*v,uint64_t i){
	return !(__sync_fetch_and_add(&v->counter,i));
}
header_func force_inline uint64_t atomic64_test_and_set(atomic64*v,uint64_t i){
	return __sync_lock_test_and_set(&v->counter,i);
}
header_func force_inline int atomic64_has_flag(atomic64*v,uint64_t flag){
	return (atomic64_read(v)&flag)==flag;
}
header_func force_inline void atomic64_release(atomic64*v){
	__sync_lock_release(&v->counter);
}
#define ATOMIC64_VALUE(_val) (atomic64){.counter=(_val)}
#define HAVE_atomic64
#endif
#endif
#if BIT_LEN==32
typedef atomic32 atomic_t;
#define atomic_init atomic32_init
#define atomic_read atomic32_read
#define atomic_set atomic32_set
#define atomic_or atomic32_or
#define atomic_xor atomic32_xor
#define atomic_and atomic32_and
#define atomic_nand atomic32_nand
#define atomic_add atomic32_add
#define atomic_sub atomic32_sub
#define atomic_inc atomic32_inc
#define atomic_dec atomic32_dec
#define atomic_dec_and_test atomic32_dec_and_test
#define atomic_inc_and_test atomic32_inc_and_test
#define atomic_sub_and_test atomic32_sub_and_test
#define atomic_add_and_test atomic32_add_and_test
#define atomic_test_and_dec atomic32_test_and_dec
#define atomic_test_and_inc atomic32_test_and_inc
#define atomic_test_and_sub atomic32_test_and_sub
#define atomic_test_and_add atomic32_test_and_add
#define atomic_test_and_set atomic32_test_and_set
#define atomic_has_flag atomic32_has_flag
#define atomic_release atomic32_release
#define ATOMIC_VALUE ATOMIC32_VALUE
#define HAVE_atomic_t
#elif BIT_LEN==64
typedef atomic64 atomic_t;
#define atomic_init atomic64_init
#define atomic_read atomic64_read
#define atomic_set atomic64_set
#define atomic_or atomic64_or
#define atomic_xor atomic64_xor
#define atomic_and atomic64_and
#define atomic_nand atomic64_nand
#define atomic_add atomic64_add
#define atomic_sub atomic64_sub
#define atomic_inc atomic64_inc
#define atomic_dec atomic64_dec
#define atomic_dec_and_test atomic64_dec_and_test
#define atomic_inc_and_test atomic64_inc_and_test
#define atomic_sub_and_test atomic64_sub_and_test
#define atomic_add_and_test atomic64_add_and_test
#define atomic_test_and_dec atomic64_test_and_dec
#define atomic_test_and_inc atomic64_test_and_inc
#define atomic_test_and_sub atomic64_test_and_sub
#define atomic_test_and_add atomic64_test_and_add
#define atomic_test_and_set atomic64_test_and_set
#define atomic_has_flag atomic64_has_flag
#define atomic_release atomic64_release
#define ATOMIC_VALUE ATOMIC64_VALUE
#define HAVE_atomic_t
#endif
#ifdef __cplusplus
}
#endif
#endif
