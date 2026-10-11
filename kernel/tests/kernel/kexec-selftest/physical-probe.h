/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TESTS_KEXEC_PHYSICAL_PROBE_H
#define KERNEL_TESTS_KEXEC_PHYSICAL_PROBE_H

#define KEXEC_PROBE_UART_OFFSET 800
#define KEXEC_PROBE_DATA_OFFSET 808
#define KEXEC_PROBE_CPU_COUNT_OFFSET 816
#define KEXEC_PROBE_CPU_IDS_OFFSET 824
#define KEXEC_PROBE_CPU_LIMIT 64
#define KEXEC_PROBE_MAILBOX_OFFSET (KEXEC_PROBE_CPU_IDS_OFFSET+KEXEC_PROBE_CPU_LIMIT*8)
#define KEXEC_PROBE_RS_TIME_OFFSET (KEXEC_PROBE_MAILBOX_OFFSET+KEXEC_PROBE_CPU_LIMIT*8)
#define KEXEC_PROBE_RS_VARIABLE_OFFSET (KEXEC_PROBE_RS_TIME_OFFSET+8)
#define KEXEC_PROBE_RS_MONOTONIC_OFFSET (KEXEC_PROBE_RS_VARIABLE_OFFSET+8)
#define KEXEC_PROBE_RS_RESET_OFFSET (KEXEC_PROBE_RS_MONOTONIC_OFFSET+8)
#define KEXEC_PROBE_RS_VIRTUAL_MAP_OFFSET (KEXEC_PROBE_RS_RESET_OFFSET+8)
#define KEXEC_PROBE_TIME_OUTPUT_OFFSET (KEXEC_PROBE_RS_VIRTUAL_MAP_OFFSET+8)
#define KEXEC_PROBE_CAPS_OUTPUT_OFFSET (KEXEC_PROBE_TIME_OUTPUT_OFFSET+16)
#define KEXEC_PROBE_MONOTONIC_OUTPUT_OFFSET (KEXEC_PROBE_CAPS_OUTPUT_OFFSET+12)
#define KEXEC_PROBE_VARIABLE_OUTPUT_OFFSET (KEXEC_PROBE_MONOTONIC_OUTPUT_OFFSET+4)
#define KEXEC_PROBE_VARIABLE_SIZE_OFFSET (KEXEC_PROBE_VARIABLE_OUTPUT_OFFSET+8)
#define KEXEC_PROBE_VARIABLE_NAME_OFFSET (KEXEC_PROBE_VARIABLE_SIZE_OFFSET+8)
#define KEXEC_PROBE_VARIABLE_GUID_OFFSET (KEXEC_PROBE_VARIABLE_NAME_OFFSET+8)
#define KEXEC_PROBE_RUNTIME_MAP_OFFSET (KEXEC_PROBE_VARIABLE_GUID_OFFSET+16)
#define KEXEC_PROBE_VARIABLE_VALUE 0x713a9825
#define KEXEC_PROBE_EFI_RESET_SHUTDOWN 2
#define KEXEC_PROBE_RUNTIME_MAP_STRIDE 40
#define KEXEC_PROBE_RUNTIME_MAP_SIZE (2*KEXEC_PROBE_RUNTIME_MAP_STRIDE)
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
#include<efi/efi_spec.h>

typedef struct kexec_physical_probe{
	kexec_target expected;
	uint64_t uart;
	uint64_t destination;
	uint64_t cpu_count;
	uint64_t cpu_ids[KEXEC_PROBE_CPU_LIMIT];
	uint64_t mailboxes[KEXEC_PROBE_CPU_LIMIT];
	uint64_t get_time;
	uint64_t get_variable;
	uint64_t high_monotonic;
	uint64_t reset;
	uint64_t set_virtual_map;
	efi_time time;
	efi_time_capabilities caps;
	uint32_t monotonic;
	uint64_t variable;
	uint64_t variable_size;
	char16 variable_name[4];
	efi_guid variable_guid;
	efi_memory_descriptor runtime_map[2];
}kexec_physical_probe;

static_assert(offsetof(kexec_physical_probe,uart)==KEXEC_PROBE_UART_OFFSET,"physical UART probe ABI");
static_assert(offsetof(kexec_physical_probe,destination)==KEXEC_PROBE_DATA_OFFSET,"physical data probe ABI");
static_assert(offsetof(kexec_physical_probe,cpu_count)==KEXEC_PROBE_CPU_COUNT_OFFSET,"physical CPU count ABI");
static_assert(offsetof(kexec_physical_probe,cpu_ids)==KEXEC_PROBE_CPU_IDS_OFFSET,"physical CPU identities ABI");
static_assert(offsetof(kexec_physical_probe,mailboxes)==KEXEC_PROBE_MAILBOX_OFFSET,"physical AP mailbox ABI");
static_assert(sizeof(kexec_physical_probe)<=4096,"physical CPU probe record fits in its retained page");
static_assert(offsetof(kexec_physical_probe,get_time)==KEXEC_PROBE_RS_TIME_OFFSET,"physical runtime entry ABI");
static_assert(offsetof(kexec_physical_probe,time)==KEXEC_PROBE_TIME_OUTPUT_OFFSET,"physical RTC output ABI");
static_assert(offsetof(kexec_physical_probe,variable_size)==KEXEC_PROBE_VARIABLE_SIZE_OFFSET,"physical variable size ABI");
static_assert(offsetof(kexec_physical_probe,runtime_map)==KEXEC_PROBE_RUNTIME_MAP_OFFSET,"physical virtual-map ABI");
static_assert(sizeof(efi_memory_descriptor)==KEXEC_PROBE_RUNTIME_MAP_STRIDE,"physical map stride ABI");
static_assert(RESET_SHUTDOWN==KEXEC_PROBE_EFI_RESET_SHUTDOWN,"physical ResetSystem ABI");

extern const uint8_t kexec_physical_probe_start[],kexec_physical_probe_end[];
#endif
#endif
