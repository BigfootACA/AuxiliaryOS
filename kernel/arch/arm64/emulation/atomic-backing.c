/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<arch/arm64/emulated-atomic.h>
#include<errno.h>
#include<string.h>

#define ATOMIC_COMPARE_WIDTH(_type) \
	case sizeof(_type):{ \
		_type before,after; \
		memcpy(&before,expected,sizeof(before)); \
		memcpy(&after,desired,sizeof(after)); \
		*exchanged=__atomic_compare_exchange_n((_type*)backing,&before,after,false,__ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST); \
		memcpy(expected,&before,sizeof(before)); \
		return 0; \
	}

static void compare_pair(void*backing,void*expected,const void*desired,bool*exchanged){
	uint64_t before[2],after[2],old_first,old_second,write_first,write_second;
	uint32_t retry,matched;
	memcpy(before,expected,sizeof(before));
	memcpy(after,desired,sizeof(after));
	/* A paired exclusive load can tear. Even a mismatch is validated by a
	 * successful same-value STXP before publishing the observed pair. Native
	 * scalar/pair writes and every alias participate in the hardware monitor. */
	__asm__ volatile(
		"dmb ish\n"
		"1: ldaxp %0, %1, [%6]\n"
		"cmp %0, %7\n"
		"ccmp %1, %8, #0, eq\n"
		"cset %w5, eq\n"
		"csel %2, %9, %0, eq\n"
		"csel %3, %10, %1, eq\n"
		"stlxp %w4, %2, %3, [%6]\n"
		"cbnz %w4, 1b\n"
		"dmb ish\n"
		:"=&r"(old_first),"=&r"(old_second),"=&r"(write_first),"=&r"(write_second),"=&r"(retry),"=&r"(matched)
		:"r"(backing),"r"(before[0]),"r"(before[1]),"r"(after[0]),"r"(after[1])
		:"cc","memory"
	);
	before[0]=old_first,before[1]=old_second;
	memcpy(expected,before,sizeof(before));
	*exchanged=matched;
}

int arm64_atomic_compare_exchange(void*backing,size_t size,void*expected,const void*desired,bool*exchanged){
	if(!backing||!expected||!desired||!exchanged||!size||(size&(size-1))||size>16)return EINVAL;
	if((uintn_t)backing&(size-1))return EFAULT;
	switch(size){
		ATOMIC_COMPARE_WIDTH(uint8_t)
		ATOMIC_COMPARE_WIDTH(uint16_t)
		ATOMIC_COMPARE_WIDTH(uint32_t)
		ATOMIC_COMPARE_WIDTH(uint64_t)
		case 16:compare_pair(backing,expected,desired,exchanged);return 0;
		default:return EINVAL;
	}
}

#undef ATOMIC_COMPARE_WIDTH
