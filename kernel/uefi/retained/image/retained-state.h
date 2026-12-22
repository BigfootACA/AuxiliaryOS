/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_RETAINED_STATE_H
#define KERNEL_UEFI_RETAINED_STATE_H

#include<efi/retained-diagnostic.h>

#define EFI_RETAINED_IMAGE_SIGNATURE 0x3153524946455855
#define EFI_RETAINED_WRAPPER_SIZE 32
#define EFI_RETAINED_PAGE_SIZE 4096
#define EFI_RETAINED_CODE_VECTORS_OFFSET EFI_RETAINED_PAGE_SIZE
#define EFI_RETAINED_VECTOR_STATE_OFFSET 0
#define EFI_RETAINED_VECTOR_RESET_OFFSET 8
#define EFI_RETAINED_VECTOR_COLD_RESET_OFFSET 16
#define EFI_RETAINED_VECTOR_PARK_OFFSET 24
#define EFI_RETAINED_VECTOR_POLICY_BYTES 32
#define EFI_RETAINED_VECTOR_HANDLER_OFFSET 0x200
#define EFI_RETAINED_VECTOR_TABLE_OFFSET 0x800
#define EFI_RETAINED_VECTOR_STRIDE 0x80
#define EFI_RETAINED_VECTOR_COUNT 16
#define EFI_RETAINED_DISPATCH_STATE_BYTES sizeof(uint64_t)
#define EFI_RETAINED_FAULT_MAGIC_OFFSET 0
#define EFI_RETAINED_FAULT_COUNT_OFFSET 8
#define EFI_RETAINED_FAULT_SLOT_OFFSET 16
#define EFI_RETAINED_FAULT_CURRENT_EL_OFFSET 24
#define EFI_RETAINED_FAULT_ESR_OFFSET 32
#define EFI_RETAINED_FAULT_ELR_OFFSET 40
#define EFI_RETAINED_FAULT_FAR_OFFSET 48
#define EFI_RETAINED_FAULT_SPSR_OFFSET 56
#define EFI_RETAINED_FAULT_SCTLR_OFFSET 64
#define EFI_RETAINED_FAULT_TTBR0_OFFSET 72
#define EFI_RETAINED_FAULT_TTBR1_OFFSET 80
#define EFI_RETAINED_FAULT_TCR_OFFSET 88
#define EFI_RETAINED_FAULT_MAIR_OFFSET 96
#define EFI_RETAINED_FAULT_VBAR_OFFSET 104
#define EFI_RETAINED_FAULT_SP_OFFSET 112
#define EFI_RETAINED_FAULT_TPIDRRO_OFFSET 120
#define EFI_RETAINED_FAULT_RESET_OFFSET 128
#define EFI_RETAINED_FAULT_COLD_RESET_OFFSET 136
#define EFI_RETAINED_FAULT_PARK_OFFSET 144
#define EFI_RETAINED_FAULT_X_OFFSET 152
#define EFI_RETAINED_FAULT_CALL_X0_OFFSET 400
#define EFI_RETAINED_FAULT_CALL_X1_OFFSET 408
#define EFI_RETAINED_FAULT_BYTES 416
#define EFI_RETAINED_FAULT_CLAIM_BASE 2
#define EFI_RETAINED_FAULT_PUBLISHED_COUNT 1
#define EFI_RETAINED_FAULT_FLUSH_BYTES (EFI_RETAINED_STATE_DISABLED_OFFSET+4)

#ifndef _ASM_FILE
#include<efi/efi_spec.h>
#include<time.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include"../../lib/time-snapshot.h"

#define EFI_RETAINED_SLOT(field) ((offsetof(efi_runtime_services,field)-sizeof(efi_table_header))/sizeof(uintn_t))

typedef enum efi_retained_method{
	EFI_RETAINED_GET_TIME=EFI_RETAINED_SLOT(get_time),
	EFI_RETAINED_SET_TIME=EFI_RETAINED_SLOT(set_time),
	EFI_RETAINED_GET_WAKEUP_TIME=EFI_RETAINED_SLOT(get_wakeup_time),
	EFI_RETAINED_SET_WAKEUP_TIME=EFI_RETAINED_SLOT(set_wakeup_time),
	EFI_RETAINED_SET_VIRTUAL_MAP=EFI_RETAINED_SLOT(set_va_map),
	EFI_RETAINED_CONVERT_POINTER=EFI_RETAINED_SLOT(convert_pointer),
	EFI_RETAINED_GET_VARIABLE=EFI_RETAINED_SLOT(get_var),
	EFI_RETAINED_NEXT_VARIABLE=EFI_RETAINED_SLOT(get_next_var_name),
	EFI_RETAINED_SET_VARIABLE=EFI_RETAINED_SLOT(set_var),
	EFI_RETAINED_HIGH_MONOTONIC=EFI_RETAINED_SLOT(get_next_high_mono_count),
	EFI_RETAINED_RESET_SYSTEM=EFI_RETAINED_SLOT(reset_system),
	EFI_RETAINED_UPDATE_CAPSULE=EFI_RETAINED_SLOT(update_capsule),
	EFI_RETAINED_QUERY_CAPSULE=EFI_RETAINED_SLOT(query_capsule_caps),
	EFI_RETAINED_QUERY_VARIABLE=EFI_RETAINED_SLOT(query_var_info),
	EFI_RETAINED_METHOD_COUNT=(sizeof(efi_runtime_services)-sizeof(efi_table_header))/sizeof(uintn_t),
}efi_retained_method;

#undef EFI_RETAINED_SLOT

typedef enum efi_retained_phase{
	EFI_RETAINED_BOOT_SERVICES,
	EFI_RETAINED_EXITING,
	EFI_RETAINED_PHYSICAL,
	EFI_RETAINED_CONVERTING,
	EFI_RETAINED_VIRTUAL,
}efi_retained_phase;

typedef enum efi_retained_reset_conduit{
	EFI_RETAINED_RESET_UNAVAILABLE,
	EFI_RETAINED_RESET_SMC,
	EFI_RETAINED_RESET_HVC,
}efi_retained_reset_conduit;

#define EFI_RETAINED_MAP_LIMIT 1024U
#define EFI_RETAINED_EVENT_LIMIT 128U
#define EFI_RETAINED_FIXUP_LIMIT 4096U
#define EFI_RETAINED_VARIABLE_BYTES (1024U*1024U)
#define EFI_RETAINED_VARIABLE_PAGE_COUNT (EFI_RETAINED_VARIABLE_BYTES/EFI_RETAINED_PAGE_SIZE)
#define EFI_RETAINED_VARIABLE_BLOCK_ORDER 4U
#define EFI_RETAINED_VARIABLE_BLOCK_PAGES (1U<<EFI_RETAINED_VARIABLE_BLOCK_ORDER)
#define EFI_RETAINED_VARIABLE_BLOCK_COUNT (EFI_RETAINED_VARIABLE_PAGE_COUNT/EFI_RETAINED_VARIABLE_BLOCK_PAGES)
#define EFI_RETAINED_VARIABLE_MAX (64U*1024U)
#define EFI_RETAINED_NAME_CHARACTERS 256U
#define EFI_RETAINED_MEMORY_DESCRIPTOR_VERSION 1U
#define EFI_RETAINED_OPTIONAL_POINTER 1U

typedef efi_clock_snapshot efi_retained_clock;

typedef struct efi_retained_variable{
	efi_guid guid;
	uint32_t attributes;
	uint32_t name_bytes;
	uint32_t data_bytes;
	uint32_t record_bytes;
}efi_retained_variable;

typedef struct efi_retained_event{
	uintn_t function;
	uintn_t handle;
	uintn_t context;
}efi_retained_event;

typedef struct efi_retained_fault{
	uint64_t magic;
	uint64_t count;
	uint64_t slot;
	uint64_t current_el;
	uint64_t esr;
	uint64_t elr;
	uint64_t far;
	uint64_t spsr;
	uint64_t sctlr;
	uint64_t ttbr0;
	uint64_t ttbr1;
	uint64_t tcr;
	uint64_t mair;
	uint64_t vbar;
	uint64_t sp;
	/* Original TPIDRRO_EL0; the vector entry uses SP_EL0 to hold x17. */
	uint64_t tpidrro;
	uint64_t reset;
	uint64_t cold_reset;
	uint64_t park;
	uint64_t x[31];
	uint64_t call_x0;
	uint64_t call_x1;
}efi_retained_fault;

typedef struct efi_retained_fixup{
	uintn_t address;
	uintn_t original;
}efi_retained_fixup;

typedef struct efi_retained_image_header{
	uint64_t signature;
	uint64_t bytes;
	uint64_t wrappers;
	uint64_t methods;
	uint64_t code_bytes;
	uint64_t dispatch_state;
	uint64_t dispatcher;
}efi_retained_image_header;

typedef struct efi_retained_state{
	efi_retained_fault fault;
	uint32_t lock;
	uint32_t disabled;
	efi_retained_reason reason;
	efi_retained_phase phase;
	efi_retained_diagnostic diagnostic;
	uint64_t physical;
	efi_retained_clock clock;
	uint32_t high_monotonic;
	efi_retained_reset_conduit reset;
	uint32_t cold_reset;
	uint32_t warm_reset;
	uint32_t power_off;
	uint64_t warm_argument;
	uint64_t code;
	uint64_t code_bytes;
	uint64_t dispatch;
	uint64_t dispatch_bytes;
	uint64_t dispatch_state;
	uint64_t wrappers;
	uint64_t stubs;
	uint32_t stub_stride;
	uint32_t stub_runtime_offset;
	uint64_t system;
	uint64_t runtime;
	size_t memory_count;
	efi_memory_descriptor memory[EFI_RETAINED_MAP_LIMIT];
	efi_memory_descriptor proposed[EFI_RETAINED_MAP_LIMIT];
	size_t event_count;
	efi_retained_event events[EFI_RETAINED_EVENT_LIMIT];
	size_t fixup_count;
	efi_retained_fixup fixups[EFI_RETAINED_FIXUP_LIMIT];
	size_t variable_bytes;
	size_t variable_storage_used;
	uint64_t variable_pages[EFI_RETAINED_VARIABLE_PAGE_COUNT];
}efi_retained_state;

static_assert(EFI_RETAINED_VARIABLE_PAGE_COUNT%EFI_RETAINED_VARIABLE_BLOCK_PAGES==0,
	"retained variable blocks cover the snapshot");

static_assert(sizeof(efi_retained_image_header)==56,"runtime image header ABI");
static_assert(sizeof(efi_retained_variable)%sizeof(uint64_t)==0,"runtime variable record alignment");
static_assert(offsetof(efi_retained_fault,magic)==0,"runtime fault magic ABI");
static_assert(offsetof(efi_retained_fault,count)==8,"runtime fault count ABI");
static_assert(offsetof(efi_retained_fault,reset)==128,"runtime fault reset ABI");
static_assert(offsetof(efi_retained_fault,park)==144,"runtime fault park ABI");
static_assert(offsetof(efi_retained_fault,x)==152,"runtime fault registers ABI");
static_assert(offsetof(efi_retained_fault,call_x0)==400,"runtime reset call x0 ABI");
static_assert(offsetof(efi_retained_fault,call_x1)==408,"runtime reset call x1 ABI");
static_assert(sizeof(efi_retained_fault)==EFI_RETAINED_FAULT_BYTES,"runtime fault record size ABI");
static_assert(EFI_RETAINED_STATE_LOCK_OFFSET==EFI_RETAINED_FAULT_BYTES,"runtime lock offset ABI");
static_assert(offsetof(efi_retained_state,lock)==EFI_RETAINED_STATE_LOCK_OFFSET,"runtime lock ABI");
static_assert(offsetof(efi_retained_state,disabled)==EFI_RETAINED_STATE_DISABLED_OFFSET,"runtime disabled flag ABI");
static_assert(offsetof(efi_retained_state,reason)==EFI_RETAINED_STATE_REASON_OFFSET,"runtime failure reason ABI");
static_assert(offsetof(efi_retained_state,phase)==EFI_RETAINED_STATE_PHASE_OFFSET,"runtime phase ABI");
static_assert(offsetof(efi_retained_state,diagnostic)==EFI_RETAINED_STATE_DIAGNOSTIC_OFFSET,"runtime diagnostic ABI");
static_assert(offsetof(efi_retained_state,physical)==EFI_RETAINED_STATE_HEAD_BYTES,"runtime state physical ABI");
static_assert(EFI_RETAINED_FAULT_CLAIM_BASE>EFI_RETAINED_FAULT_PUBLISHED_COUNT,"runtime fault claim marker is distinct from completion");
static_assert(EFI_RETAINED_VECTOR_POLICY_BYTES<=EFI_RETAINED_VECTOR_HANDLER_OFFSET,"runtime vector policy fits before the handler");
static_assert(EFI_RETAINED_VECTOR_HANDLER_OFFSET<EFI_RETAINED_VECTOR_TABLE_OFFSET,"runtime vector handler precedes the table");
static_assert(EFI_RETAINED_VECTOR_TABLE_OFFSET<EFI_RETAINED_PAGE_SIZE,"runtime vector table fits below the page end");
static_assert(EFI_RETAINED_PAGE_SIZE-EFI_RETAINED_VECTOR_TABLE_OFFSET==EFI_RETAINED_VECTOR_COUNT*EFI_RETAINED_VECTOR_STRIDE,"runtime vector table stride ABI");

extern efi_status efi_retained_dispatch(
	uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t unused,efi_retained_method method,efi_retained_state*state
);
extern bool efi_retained_lock(efi_retained_state*state);
extern void efi_retained_unlock(efi_retained_state*state);
extern efi_status efi_retained_now(const efi_retained_clock*clock,uint64_t counter,efi_time*value);
extern efi_status efi_retained_get_time(efi_retained_state*state,efi_time*value,efi_time_capabilities*caps);
extern efi_status efi_retained_set_time(efi_retained_state*state,const efi_time*value);
extern efi_status efi_retained_get_alarm(efi_retained_state*state,bool*enabled,bool*pending,efi_time*value);
extern efi_status efi_retained_variable_get(
	efi_retained_state*state,const char16*name,const efi_guid*guid,uint32_t*attributes,uintn_t*size,void*data
);
extern efi_status efi_retained_variable_next(efi_retained_state*state,uintn_t*size,char16*name,efi_guid*guid);
extern efi_status efi_retained_variable_query(efi_retained_state*state,uint32_t attributes,uint64_t*max,uint64_t*remaining,uint64_t*size);
extern efi_status efi_retained_set_virtual_map(efi_retained_state*state,uintn_t bytes,uintn_t stride,uint32_t version,const void*map);
extern efi_status efi_retained_convert(efi_retained_state*state,uintn_t disposition,void**address);
extern efi_status efi_retained_reset(efi_retained_state*state,efi_reset_type type);

#endif
#endif
