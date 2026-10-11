/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TESTS_KEXEC_PHYSICAL_PROBE_H
#define KERNEL_TESTS_KEXEC_PHYSICAL_PROBE_H

#define KEXEC_PROBE_UART_OFFSET 800
#define KEXEC_PROBE_DATA_OFFSET 808
#define KEXEC_PROBE_GPRS_OFFSET 0
#define KEXEC_PROBE_SP_OFFSET 248
#define KEXEC_PROBE_Q_OFFSET(n) (256+(n)*16)
#define KEXEC_PROBE_NZCV_OFFSET 768
#define KEXEC_PROBE_SCTLR_OFFSET 776
#define KEXEC_PROBE_EL_OFFSET 784
#define KEXEC_PROBE_DAIF_OFFSET 792
#define KEXEC_PROBE_FPSR_OFFSET 800
#define KEXEC_PROBE_FPCR_OFFSET 808
#define KEXEC_PROBE_FRAME_SIZE 832
#define KEXEC_PROBE_UART_TX_FULL (1<<5)
#define KEXEC_PROBE_MARKER 0x5a

#ifndef _ASM_FILE
#include<kernel/core/kexec.h>
#include<stddef.h>

typedef struct kexec_physical_probe{
	kexec_target expected;
	uint64_t uart;
	uint64_t destination;
}kexec_physical_probe;

static_assert(offsetof(kexec_physical_probe,uart)==KEXEC_PROBE_UART_OFFSET,"physical UART probe ABI");
static_assert(offsetof(kexec_physical_probe,destination)==KEXEC_PROBE_DATA_OFFSET,"physical data probe ABI");

extern const uint8_t kexec_physical_probe_start[],kexec_physical_probe_end[];
#endif
#endif
