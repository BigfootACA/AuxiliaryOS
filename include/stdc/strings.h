#ifndef _STRINGS_H
#define _STRINGS_H

#include<stdint.h>
#include<string.h>

extern int bcmp(const void*left,const void*right,size_t length);
extern void bcopy(const void*source,void*destination,size_t length);
extern void bzero(void*destination,size_t length);

static inline int ffs(int value){ return __builtin_ffs(value); }
static inline int ffsl(long value){ return __builtin_ffsl(value); }
static inline int ffsll(long long value){ return __builtin_ffsll(value); }

#endif
