/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _ARM_SYSCALL_NR_H
#define _ARM_SYSCALL_NR_H

/* Separate EABI-numbered aliases from the existing native SVC numbers. */
#define ARM_EABI_SYSCALL_BASE 0x40000000U
#define ARM_EABI_SYSCALL(nr) (ARM_EABI_SYSCALL_BASE+(nr))

#endif
