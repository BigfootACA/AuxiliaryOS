/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_TASK_WAIT_BIT_H
#define _KERNEL_TASK_WAIT_BIT_H

#include<kernel/task/task.h>

#ifdef __cplusplus
extern "C"{
#endif

extern wait_queue*bit_waitqueue(const unsigned long*word,unsigned bit);
extern int wait_on_bit(unsigned long*word,unsigned bit);
/* Clear the bit with release ordering before waking. Collisions are harmless. */
extern void wake_up_bit(unsigned long*word,unsigned bit);

#ifdef __cplusplus
}
#endif
#endif
