#ifndef _SCHED_H
#define _SCHED_H

#include<stddef.h>
#include<stdint.h>

#define CPU_SETSIZE 1024
#define __CPU_BITS (8*sizeof(unsigned long))

typedef struct cpu_set_t{
	unsigned long bits[CPU_SETSIZE/__CPU_BITS];
}cpu_set_t;

#define CPU_ZERO(set) __builtin_memset((set),0,sizeof(cpu_set_t))
#define CPU_SET(cpu,set) ((set)->bits[(unsigned)(cpu)/__CPU_BITS]|= \
	1UL<<((unsigned)(cpu)%__CPU_BITS))
#define CPU_CLR(cpu,set) ((set)->bits[(unsigned)(cpu)/__CPU_BITS]&= \
	~(1UL<<((unsigned)(cpu)%__CPU_BITS)))
#define CPU_ISSET(cpu,set) (!!((set)->bits[(unsigned)(cpu)/__CPU_BITS]& \
	(1UL<<((unsigned)(cpu)%__CPU_BITS))))

#ifdef USER
extern int sched_yield(void);
extern int sched_setaffinity(int pid,size_t size,const cpu_set_t*set);
extern int sched_getaffinity(int pid,size_t size,cpu_set_t*set);
#endif

#endif
