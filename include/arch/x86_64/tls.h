/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _X86_64_TLS_H
#define _X86_64_TLS_H
/* Use asm-generic's architecture-specific syscall slot. */
#define SYS_arch_prctl 244
#define ARCH_SET_FS 0x1002
#define ARCH_GET_FS 0x1003
#define MSR_FS_BASE 0xc0000100
#endif
