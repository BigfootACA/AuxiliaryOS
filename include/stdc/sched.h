#ifndef _SCHED_H
#define _SCHED_H

#include<stddef.h>
#include<stdint.h>

#define CLONE_NEWNS     0x00020000
#define CLONE_NEWCGROUP 0x02000000
#define CLONE_NEWUTS    0x04000000
#define CLONE_NEWIPC    0x08000000
#define CLONE_NEWUSER   0x10000000
#define CLONE_NEWPID    0x20000000
#define CLONE_NEWNET    0x40000000
#define CLONE_NEWTIME   0x00000080
#define CLONE_FS        0x00000200
#define CLONE_FILES     0x00000400
#define CLONE_SYSVSEM   0x00040000

#define CLONE_NEWNS     0x00020000
#define CLONE_NEWCGROUP 0x02000000
#define CLONE_NEWUTS    0x04000000
#define CLONE_NEWIPC    0x08000000
#define CLONE_NEWUSER   0x10000000
#define CLONE_NEWPID    0x20000000
#define CLONE_NEWNET    0x40000000
#define CLONE_NEWTIME   0x00000080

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
extern int unshare(int flags);
extern int setns(int fd,int nstype);
extern int unshare(int flags);
extern int setns(int fd,int nstype);
extern int sched_setaffinity(int pid,size_t size,const cpu_set_t*set);
extern int sched_getaffinity(int pid,size_t size,cpu_set_t*set);
#endif

#endif
