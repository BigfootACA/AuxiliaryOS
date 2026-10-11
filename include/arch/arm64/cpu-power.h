/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef ARCH_ARM64_CPU_POWER_H
#define ARCH_ARM64_CPU_POWER_H

#define ARM64_CPU_OFF_SMC 2
#define ARM64_CPU_OFF_HVC 3
#define ARM64_CPU_OFF_POWER_STATE 0x10000

#ifndef _ASM_FILE
#include<defines.h>
#include<stdint.h>
#include<call.h>

static_assert(ARM64_CPU_OFF_SMC==arm_call_method_smc,"CPU_OFF SMC conduit ABI");
static_assert(ARM64_CPU_OFF_HVC==arm_call_method_hvc,"CPU_OFF HVC conduit ABI");
extern int64_t arm64_cpu_power_off(arm_call_method method,uint32_t function);
#endif
#endif
