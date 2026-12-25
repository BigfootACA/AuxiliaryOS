/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_KEXEC_ARM64_PSCI_ENTRY_PRIVATE_H
#define KERNEL_KEXEC_ARM64_PSCI_ENTRY_PRIVATE_H

#define KEXEC_PSCI_VECTOR_OFFSET 0x1000
#define KEXEC_PSCI_HEADER_OFFSET 0x2000
#define KEXEC_PSCI_SLOTS_OFFSET 0x2040
#define KEXEC_PSCI_SLOT_SIZE 608
#define KEXEC_PSCI_SLOT_MPIDR 0
#define KEXEC_PSCI_SLOT_ENTRY 8
#define KEXEC_PSCI_SLOT_CONTEXT 16
#define KEXEC_PSCI_SLOT_STATE 24
#define KEXEC_PSCI_SLOT_LEVEL 32
#define KEXEC_PSCI_SLOT_RESULT 40
#define KEXEC_PSCI_SLOT_CALLS 48
#define KEXEC_PSCI_SLOT_HEADER 56
#define KEXEC_PSCI_SLOT_FAULT_ESR 64
#define KEXEC_PSCI_SLOT_FAULT_ELR 72
#define KEXEC_PSCI_SLOT_CHOOSING 80
#define KEXEC_PSCI_SLOT_TICKET 88
#define KEXEC_PSCI_HEADER_VECTORS 0
#define KEXEC_PSCI_HEADER_SECONDARY 8
#define KEXEC_PSCI_HEADER_COUNT 16
#define KEXEC_PSCI_HEADER_SLOTS 24
#define KEXEC_PSCI_HEADER_INSTALL 32

#ifndef _ASM_FILE
#include"handoff-private.h"

typedef struct kexec_psci_slot{
	uint64_t mpidr,entry,context,state,level;
	int64_t result;
	uint64_t calls,header;
	uint64_t fault_esr;
	uint64_t fault_elr;
	uint64_t choosing,ticket;
	uint8_t stack[512];
}kexec_psci_slot;

typedef struct kexec_psci_header{
	uint64_t vectors,secondary,count,slots,install;
}kexec_psci_header;

static_assert(sizeof(kexec_psci_slot)==KEXEC_PSCI_SLOT_SIZE,"PSCI slot ABI");
static_assert(offsetof(kexec_psci_slot,header)==KEXEC_PSCI_SLOT_HEADER,"PSCI header pointer ABI");
static_assert(offsetof(kexec_psci_slot,choosing)==KEXEC_PSCI_SLOT_CHOOSING,"PSCI lock ABI");
static_assert(offsetof(kexec_psci_slot,ticket)==KEXEC_PSCI_SLOT_TICKET,"PSCI ticket ABI");
extern uint64_t kexec_psci_claim(kexec_psci_slot*caller,kexec_psci_slot*target);
extern int kexec_arm64_psci_prepare(kexec_arm64_handoff*handoff);
extern const uint8_t kexec_psci_start[],kexec_psci_end[];
extern const uint8_t kexec_psci_install[],kexec_psci_secondary[],kexec_psci_sync[];
#endif
#endif
