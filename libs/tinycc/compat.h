/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _ASM_FILE
#include<stdint.h>
#include"../../user/script/execmem.h"
#undef likely
#undef force_inline
#undef noreturn
#include"../../kernel/lib/math/include/math-extra.h"
#include<sys/auxv.h>
#define PAGESIZE getauxval(AT_PAGESZ)
#ifndef SCRIPT_HOST_TEST
extern long double scalbnl(long double,int);
#define ldexpl scalbnl
#endif
extern char**environ;
#endif
