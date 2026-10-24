/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_POWER_SC8541_H
#define _KERNEL_POWER_SC8541_H

#include<stdbool.h>

#ifdef __cplusplus
extern "C"{
#endif

/* Drive the external OVP gate by hand for a reverse supply; ENODEV without a charge pump. */
extern int sc8541_set_reverse_gate(bool enable);

#ifdef __cplusplus
}
#endif
#endif
