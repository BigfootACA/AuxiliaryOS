/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TESTS_KEXEC_PHYSICAL_PROBE_H
#define KERNEL_TESTS_KEXEC_PHYSICAL_PROBE_H

#define KEXEC_PROBE_UART_OFFSET 800
#define KEXEC_PROBE_DATA_OFFSET 808
#define KEXEC_PROBE_CPU_COUNT_OFFSET 816
#define KEXEC_PROBE_CPU_IDS_OFFSET 824
#define KEXEC_PROBE_CPU_LIMIT 64
#define KEXEC_PROBE_MAILBOX_OFFSET (KEXEC_PROBE_CPU_IDS_OFFSET+KEXEC_PROBE_CPU_LIMIT*8)
#define KEXEC_PROBE_PSCI_AFFINITY_INFO 0xc4000004
#define KEXEC_PROBE_PSCI_CPU_ON 0xc4000003
#define KEXEC_PROBE_PSCI_CPU_OFF 0x84000002
#define KEXEC_PROBE_PSCI_SYSTEM_OFF 0x84000008
#define KEXEC_PROBE_AFFINITY_OFF 1
#define KEXEC_PROBE_AP_MARKER 0x5a75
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
	uint64_t cpu_count;
	uint64_t cpu_ids[KEXEC_PROBE_CPU_LIMIT];
	uint64_t mailboxes[KEXEC_PROBE_CPU_LIMIT];
}kexec_physical_probe;

static_assert(offsetof(kexec_physical_probe,uart)==KEXEC_PROBE_UART_OFFSET,"physical UART probe ABI");
static_assert(offsetof(kexec_physical_probe,destination)==KEXEC_PROBE_DATA_OFFSET,"physical data probe ABI");
static_assert(offsetof(kexec_physical_probe,cpu_count)==KEXEC_PROBE_CPU_COUNT_OFFSET,"physical CPU count ABI");
static_assert(offsetof(kexec_physical_probe,cpu_ids)==KEXEC_PROBE_CPU_IDS_OFFSET,"physical CPU identities ABI");
static_assert(offsetof(kexec_physical_probe,mailboxes)==KEXEC_PROBE_MAILBOX_OFFSET,"physical AP mailbox ABI");
static_assert(sizeof(kexec_physical_probe)<=4096,"physical CPU probe record fits in its retained page");

extern const uint8_t kexec_physical_probe_start[],kexec_physical_probe_end[];
#endif
#endif
