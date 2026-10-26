/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUX_TCC_CONFIG_H
#define AUX_TCC_CONFIG_H
#define TCC_VERSION "0.9.28rc"
#define CONFIG_TCC_STATIC 1
#define CONFIG_TCC_SEMLOCK 0
#define CONFIG_TCC_BCHECK 0
#define CONFIG_TCC_BACKTRACE 0
#define CONFIG_TCC_ASM
#define CONFIG_RUNMEM_RO 2
#define CONFIG_RUNMEM_VIRTUALALLOC 1
#define CONFIG_TCCDIR "/usr/lib/script"
#define CONFIG_TCC_SYSINCLUDEPATHS "{B}/include"
#define CONFIG_TCC_LIBPATHS "{B}"
#define CONFIG_TCC_CRTPREFIX "{B}"
#endif
