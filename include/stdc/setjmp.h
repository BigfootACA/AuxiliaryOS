#ifndef _SETJMP_H
#define _SETJMP_H

#include<stdint.h>

#if WORD_SIZE==4
typedef struct{ uint32_t registers[32]; }jmp_buf[1];
#else
typedef struct{ uint64_t registers[22]; }jmp_buf[1];
#endif

extern int setjmp(jmp_buf environment) __attribute__((returns_twice));
extern _Noreturn void longjmp(jmp_buf environment,int value);

#endif
