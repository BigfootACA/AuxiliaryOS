#ifndef _SYS_AUXV_H
#define _SYS_AUXV_H
#include<elf.h>
#if defined(__aarch64__)
#include<asm/hwcap.h>
#endif
#ifdef __cplusplus
extern "C"{
#endif

/* The value the kernel gave this program for an AT_* key, or 0 with errno ENOENT. */
extern unsigned long getauxval(unsigned long type);

#ifdef __cplusplus
}
#endif
#endif
