#ifndef _ASSERT_H
#define _ASSERT_H
#ifdef USER
#include<defines.h>
#endif
#ifdef __cplusplus
extern "C"{
#endif
#define assert(x) ((void)(unlikely((x))||(__assert_fail(#x,__FILE__,__LINE__,__func__),0)))
extern void __assert_fail(const char*,const char*,int,const char*);
#define static_assert _Static_assert
#ifdef __cplusplus
}
#endif
#endif
