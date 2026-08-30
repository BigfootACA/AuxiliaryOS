/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _SYS_RANDOM_H
#define _SYS_RANDOM_H

#include<stddef.h>
#include<stdint.h>

#ifdef __cplusplus
extern "C"{
#endif

#define GRND_NONBLOCK 0x0001U
#define GRND_RANDOM   0x0002U
#define GRND_INSECURE 0x0004U

#ifdef USER
extern ssize_t getrandom(void*buffer,size_t length,unsigned flags);
extern int getentropy(void*buffer,size_t length);
#endif

#ifdef __cplusplus
}
#endif
#endif
