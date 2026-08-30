/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _SYS_TIME_H
#define _SYS_TIME_H
#include<stdint.h>
#include<time.h>
#ifdef __cplusplus
extern "C"{
#endif

typedef int64_t suseconds_t;

struct timeval{
	time_t tv_sec;
	suseconds_t tv_usec;
};

struct timezone{
	int tz_minuteswest;
	int tz_dsttime;
};

#define timerisset(t) ((t)->tv_sec||(t)->tv_usec)
#define timerclear(t) ((t)->tv_sec=(t)->tv_usec=0)
#define timercmp(a,b,CMP) \
	(((a)->tv_sec==(b)->tv_sec)?((a)->tv_usec CMP (b)->tv_usec): \
	((a)->tv_sec CMP (b)->tv_sec))
#define timeradd(a,b,r) do{ \
	(r)->tv_sec=(a)->tv_sec+(b)->tv_sec; \
	(r)->tv_usec=(a)->tv_usec+(b)->tv_usec; \
	if((r)->tv_usec>=1000000){ \
		(r)->tv_sec++; \
		(r)->tv_usec-=1000000; \
	} \
}while(0)
#define timersub(a,b,r) do{ \
	(r)->tv_sec=(a)->tv_sec-(b)->tv_sec; \
	(r)->tv_usec=(a)->tv_usec-(b)->tv_usec; \
	if((r)->tv_usec<0){ \
		(r)->tv_sec--; \
		(r)->tv_usec+=1000000; \
	} \
}while(0)

#ifdef USER
extern int gettimeofday(struct timeval*restrict tv,void*restrict tz);
extern int settimeofday(const struct timeval*tv,const struct timezone*tz);
extern int adjtime(const struct timeval*delta,struct timeval*old_delta);
#endif

#ifdef __cplusplus
}
#endif
#endif
