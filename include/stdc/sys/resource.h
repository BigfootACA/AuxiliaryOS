/* Linux/POSIX resource usage and process priority interfaces. */
#ifndef _SYS_RESOURCE_H
#define _SYS_RESOURCE_H

#include<stdint.h>
#include<sys/time.h>

#ifdef __cplusplus
extern "C"{
#endif

#define PRIO_PROCESS 0
#define PRIO_PGRP    1
#define PRIO_USER    2

#define RUSAGE_SELF     0
#define RUSAGE_CHILDREN (-1)
#define RUSAGE_THREAD   1

typedef unsigned int id_t;

struct rusage{
	struct timeval ru_utime;
	struct timeval ru_stime;
	long ru_maxrss;
	long ru_ixrss;
	long ru_idrss;
	long ru_isrss;
	long ru_minflt;
	long ru_majflt;
	long ru_nswap;
	long ru_inblock;
	long ru_oublock;
	long ru_msgsnd;
	long ru_msgrcv;
	long ru_nsignals;
	long ru_nvcsw;
	long ru_nivcsw;
};

typedef uint64_t rlim_t;
struct rlimit{
	rlim_t rlim_cur;
	rlim_t rlim_max;
};
#define RLIM_INFINITY (~(rlim_t)0)

#ifdef USER
extern int getpriority(int which,id_t who);
extern int setpriority(int which,id_t who,int value);
extern int getrusage(int who,struct rusage*usage);
#endif

#ifdef __cplusplus
}
#endif
#endif
