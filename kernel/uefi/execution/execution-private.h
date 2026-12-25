/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_EXECUTION_PRIVATE_H
#define KERNEL_UEFI_EXECUTION_PRIVATE_H

#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<context.h>
#include<kernel/task/context.h>
#include<kernel/core/initdata.h>
#include"../domain/domain-private.h"
#include<kernel/task/exec.h>
#include<kernel/soc/dma-handoff.h>
#include<kernel/task/pe-load.h>
#include<efi/efi_spec.h>
#include<efi/protocols/loaded_image.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/cache.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/reset-handoff.h>
#include<kernel/task/fd.h>
#include<kernel/task/signal.h>
#include<kernel/time/timer.h>
#include<crc.h>
#include<kernel/firmware/table.h>
#include<kernel/firmware/acpi.h>
#include<kernel/firmware/efi-path.h>
#include<kernel/firmware/efi-protocol.h>
#include<kernel/firmware/efi-variable.h>
#include"service-id.h"
#include"../domain/event-private.h"
#include"image-private.h"
#include<arch/arm64/emulated-cpu.h>
#include<arch/arm64/emulated-pmu.h>

#define EFI_CONFIGURATION_CAPACITY 16U

#define EFI_SVC_IMMEDIATE 0xEF10U
#define EFI_STUB_SIZE 16U
#define EFI_TARGET_REVISION ((2U<<16)|100U)
#define EFI_CALLBACK_DEPTH 8U

typedef enum efi_guest_argument_abi{
	EFI_GUEST_REGISTER_ARGUMENTS=8,
	EFI_GUEST_ARGUMENTS_MAX=16,
	EFI_GUEST_STACK_ALIGNMENT=16,
}efi_guest_argument_abi;

typedef enum efi_event_continuation_type{
	EFI_EVENT_CONTINUE_NONE,
	EFI_EVENT_CONTINUE_CHECK,
	EFI_EVENT_CONTINUE_WAIT,
	EFI_EVENT_CONTINUE_BOOT_EXIT,
	EFI_EVENT_CONTINUE_DELAY,
}efi_event_continuation_type;

typedef struct efi_event_continuation{
	efi_event_continuation_type type;
	efi_event_wait_cursor cursor;
	uintn_t handle;
	uintn_t*handles;
	size_t count;
	uintn_t index_address;
	uint64_t deadline;
}efi_event_continuation;

typedef struct efi_guest_frame{
#if defined(HAVE_cpu_context_aarch64)
	cpu_context_aarch64 cpu;
#endif
	efi_tpl tpl;
	uintn_t tls;
	efi_image_record*previous;
	efi_event_continuation continuation;
	uint64_t stack_selector;
	arm64_emulated_level level;
}efi_guest_frame;

typedef struct efi_callback_frame{
	efi_guest_frame guest;
	efi_event_notification notification;
	uint64_t saved_daif;
	bool interrupt;
}efi_callback_frame;

typedef enum efi_image_call_type{
	EFI_IMAGE_CALL_START,
	EFI_IMAGE_CALL_UNLOAD,
	EFI_IMAGE_CALL_GUEST,
}efi_image_call_type;

struct efi_execution;
typedef struct efi_guest_call_ops{
	void(*complete)(struct efi_execution*image,task*owner,cpu_context*context,void*data,efi_status status);
	void(*release)(void*data);
}efi_guest_call_ops;

typedef struct efi_image_call{
	efi_guest_frame guest;
	efi_image_record*target;
	efi_image_record*code_target;
	struct efi_provider_instance*code_provider;
	bool code_provider_background;
	efi_image_call_type type;
	unsigned callback_depth;
	uintn_t exit_size;
	uintn_t exit_data;
	uintn_t stack;
	const efi_guest_call_ops*ops;
	void*data;
	uint64_t handle_key;
}efi_image_call;

typedef struct efi_execution_tables{
	efi_system_table system;
	efi_boot_services boot;
	efi_runtime_services runtime;
	efi_simple_text_output_protocol output[2];
	efi_simple_text_output_mode mode[2];
	char16 vendor[16];
	efi_configuration_table configuration[EFI_CONFIGURATION_CAPACITY];
}efi_execution_tables;

typedef enum efi_configuration_copy{
	EFI_CONFIG_COPY_ACPI_RECLAIM=FIRMWARE_TABLE_FORMAT_COUNT,
	EFI_CONFIG_COPY_ACPI_NVS,
	EFI_CONFIG_COPY_RUNTIME_PROPERTIES,
	EFI_CONFIG_COPY_MEMORY_ATTRIBUTES,
	EFI_CONFIG_COPY_DEBUG_IMAGE_INFO,
	EFI_CONFIG_COPY_COUNT,
}efi_configuration_copy;

typedef enum efi_execution_kind{
	EFI_EXECUTION_IMAGE,
	EFI_EXECUTION_DISPATCHER,
	EFI_EXECUTION_AP,
}efi_execution_kind;

#define EFI_EXECUTION_RESET_TO_RUNNER UINT32_C(0x80000000)

typedef struct efi_execution{
	exec_binding binding;
	list node;
	efi_domain*domain;
	task*owner;
	device_dma_handoff_mode dma_handoff;
	struct efi_console_device*console_input;
	efi_image_record*root;
	efi_image_record*current;
	uint64_t handle_key;
	efi_execution_kind kind;
	uintn_t service_stack;
	bool stopping;
	bool ap_stopping;
	void*mp_state;
	void*mp_ap;
	unsigned call_depth;
	efi_image_call calls[EFI_IMAGE_CALL_DEPTH];
	efi_tpl tpl;
	bool tpl_registered;
	unsigned callback_depth;
	efi_callback_frame callbacks[EFI_CALLBACK_DEPTH];
	efi_event_continuation continuation;
	bool returned;
	bool terminating;
	bool registered;
	bool service_resume;
	arm64_emulated_cpu arm64_cpu;
	struct efi_arm64_cpu_state*arm64_translation_state;
	struct efi_arm64_cpu_state*arm64_el2_translation_state;
	arm64_emulated_pmu arm64_pmu;
	struct efi_boot_exit*boot_exit;
	struct efi_el1_thread*el1;
	/* The loader calling ExitBootServices has had its kernel errata patch. */
	bool nt_errata;
	/* The image was started through an explicit EFI boot entry. */
	bool explicit_domain;
	/* Counted in the Runtime's prepared images. */
	bool prepared;
	bool reset_to_runner;
	/* This execution, task and image may take over the physical machine. */
	bool handoff_authorized;
}efi_execution;

extern const exec_binding_ops efi_execution_ops;
extern int efi_execution_tables_create(efi_domain*domain);
extern void efi_execution_abort(efi_execution*image,uint64_t pc,const char*reason);
/* Logs registers, emulated EL1 state, backtrace, stack and code. */
extern void efi_execution_report(efi_execution*image,const cpu_context*context,const char*reason);
extern efi_status efi_service_watchdog(efi_execution*image,const uint64_t*arguments);
struct efi_service_trace_call;
extern efi_status efi_service_memory(
	efi_execution*image,efi_service_id service,const uint64_t*args,
	struct efi_service_trace_call*trace
);
extern efi_status efi_service_memory_map(efi_execution*image,const uint64_t*args);
extern efi_status efi_service_runtime(efi_execution*image,efi_service_id service,const uint64_t*args);
extern efi_status efi_service_event(efi_execution*image,efi_service_id service,const uint64_t*args);
extern efi_status efi_service_console(efi_execution*image,efi_service_id service,const uint64_t*args);
extern efi_status efi_service_protocol(efi_execution*image,efi_service_id service,const uint64_t*args);
typedef struct efi_protocol_handle_output{
	mm_struct*mm;
	uintn_t address;
}efi_protocol_handle_output;
extern bool efi_service_protocol_output(mm_struct*mm,uintn_t address,size_t size);
extern bool efi_guest_memory_range(mm_struct*mm,uintn_t address,size_t size,uint32_t permissions);
extern efi_status efi_service_protocol_open(efi_execution*image,efi_service_id service,const uint64_t*args);
extern efi_status efi_service_protocol_install(efi_execution*image,const uint64_t*args,const efi_guid*guid);
extern efi_status efi_service_protocol_multiple(efi_execution*image,efi_service_id service,cpu_context*context);
extern efi_status efi_service_protocol_path(efi_execution*image,const uint64_t*args);
extern int efi_configuration_populate_locked(efi_domain*domain,efi_execution_tables*tables,uintn_t physical,uintn_t*copies,size_t*pages);
/* efi_axrm=0: the next OS gets the EFI map alone, and no table of the RAM left out of it. */
extern bool efi_configuration_axrm;
extern bool efi_configuration_reset_supported(const reset_handoff_state*reset);
extern efi_status efi_configuration_refresh_memory_attributes(efi_domain*domain);
#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
extern void efi_acpi_test_observe(const efi_domain *domain,
	const acpi_snapshot *snapshot,
	uint64_t generation,
	const acpi_region regions[ACPI_REGION_COUNT]);
extern void efi_acpi_test_observe_ebs(const efi_domain *domain, uint64_t key);
#endif
/* The register address of the published SPCR console; ENOENT without one. */
extern int efi_configuration_console(efi_domain*domain,uint64_t*address);
/* 0 when [base,base+size), in whole pages, lies inside one register block of
 * a debug port this Runtime's DBG2 describes; EACCES otherwise. */
extern int efi_configuration_debug_port(efi_domain*domain,uint64_t base,uint64_t size);
#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
/* A DBG2 a test publishes in place of the Runtime's own; NULL uses the Runtime's. */
extern const struct acpi_header*efi_configuration_test_dbg2;
#endif
#if defined(__aarch64__)
extern int efi_domain_map_debug_windows_locked(efi_domain*domain);
#endif
/* Yields the debug port to a boot debugger in the image and, for a kexec
 * Runtime, records the windows it drives; false when nothing yielded. */
extern bool efi_domain_debug_yield_begin(efi_domain*domain);
/* Unmaps those windows and ends the yield begun above. */
extern void efi_domain_debug_yield_end(efi_domain*domain);
/* Whether a DBG2 table names [base,base+size) inside one memory register
 * block, rounded out to pages; malformed tables describe nothing. */
struct acpi_header;
extern bool efi_dbg2_describes(const struct acpi_header*table,uint64_t base,uint64_t size);
extern int efi_image_hii_prepare(efi_image_record*record,const pe_image*image);
extern bool efi_hii_package_list_valid(const void*data,size_t capacity,size_t*size);
extern efi_status efi_service_configuration(efi_execution*image,const uint64_t*args);
extern efi_status efi_configuration_install(efi_domain*domain,const efi_guid*guid,uintn_t address);
extern efi_status efi_configuration_install_prepared(
	efi_domain*domain,const efi_guid*guid,uintn_t address,
	efi_status(*prepare)(efi_domain*domain,void*data),void*data
);
extern efi_status efi_configuration_replace_many(efi_domain*domain,const efi_guid*guids,
	const uintn_t*expected,const uintn_t*addresses,size_t count);
extern bool efi_execution_syscall(exec_binding*binding,task*owner,cpu_context*context);
extern bool efi_mp_ap_service(efi_execution*image,task*owner,cpu_context*context);
extern void efi_mp_execution_release(efi_execution*image);
extern void efi_execution_resume(exec_binding*binding,task*owner,cpu_context*context);
extern void efi_execution_resume_retry(exec_binding*binding,task*owner,cpu_context*context);
extern void efi_execution_prepare_resume(exec_binding*binding,task*owner,cpu_context*context);
extern bool efi_execution_callback_return(efi_execution*image,task*owner,cpu_context*context);
extern bool efi_execution_emulate_register(efi_execution*image,cpu_context*context);
/* Only the native engine supplies an authenticated system-register ISS. */
extern bool efi_execution_emulate_native_register(efi_execution*image,cpu_context*context);
/* As efi_execution_emulate_register, also returning the instruction word it fetched at ELR. */
extern bool efi_execution_emulate_trapped(efi_execution*image,cpu_context*context,uint32_t*fetched);
/* Emulates a known instruction at ELR; undefined selects the EL0 Undefined
 * class, under which SMC, HVC and emulated atomics are recognised. */
extern bool efi_execution_emulate_word(efi_execution*image,cpu_context*context,uint32_t instruction,bool undefined);
/* How a patched copy of an emulated instruction returns to the guest. */
typedef enum efi_patch_kind{
	EFI_PATCH_NONE,
	/* Rewritten in place to an equivalent unprivileged instruction. */
	EFI_PATCH_CONSTANT,
	/* Emulated and returned to immediately. */
	EFI_PATCH_DIRECT,
	/* Emulated, then the host translation view is reactivated. */
	EFI_PATCH_RESUME,
	/* Emulated, then the full return path delivers pending events. */
	EFI_PATCH_EXIT,
}efi_patch_kind;
extern efi_patch_kind efi_execution_patch_kind(uint32_t instruction);
extern void efi_execution_callbacks_release(efi_execution*image);
extern void efi_execution_callbacks_unwind(efi_execution*image,unsigned depth);
extern void efi_execution_images_release(efi_execution*image);
extern bool efi_service_image(efi_execution*image,task*owner,efi_service_id service,cpu_context*context);
extern bool efi_service_image_load(efi_execution*image,task*owner,cpu_context*context);
extern efi_status efi_image_load_bytes(
	efi_domain*domain,uintn_t parent,const void*path,size_t path_size,const void*bytes,size_t size,
	uintn_t device,size_t matched,uintn_t output
);
extern bool efi_guest_address_valid(mm_struct*mm,uintn_t address);
extern void efi_guest_save(efi_execution*image,task*owner,cpu_context*context,efi_guest_frame*frame);
extern void efi_guest_restore(efi_execution*image,task*owner,cpu_context*context,efi_guest_frame*frame);
extern efi_status efi_guest_upcall_begin(
	efi_execution*image,task*owner,cpu_context*context,efi_image_record*record,
	uintn_t function,const uintn_t*args,const efi_guest_call_ops*ops,void*data
);
extern efi_status efi_guest_upcall_begin_arguments(
	efi_execution*image,task*owner,cpu_context*context,efi_image_record*record,
	uintn_t function,const uintn_t*args,unsigned count,const efi_guest_call_ops*ops,void*data
);
extern bool efi_controller_service(efi_execution*image,task*owner,efi_service_id service,cpu_context*context);
extern bool efi_service_protocol_mutation(efi_execution*image,task*owner,efi_service_id service,cpu_context*context);
extern efi_status efi_service_protocol_pairs(efi_execution*image,cpu_context*context,efi_protocol_binding**pairs,size_t*count);
extern bool efi_image_connections_begin(efi_execution*image,task*owner,cpu_context*context,uint64_t key,efi_status result,bool root);
extern int efi_dispatcher_ensure(efi_domain*domain);
extern void efi_dispatcher_stop(efi_domain*domain);
extern bool efi_dispatcher_service(efi_execution*image,task*owner,cpu_context*context);
extern void efi_execution_tpl(efi_execution*image,efi_tpl tpl);
extern bool efi_service_event_continue(efi_execution*image,efi_status*status);

static inline uintn_t efi_stub_address(const efi_domain*domain,efi_service_id service){
	return domain->stubs+(uintn_t)service*EFI_STUB_SIZE;
}

static inline uint32_t efi_service_trap_instruction(const efi_domain*domain){
	uint32_t instruction=domain->execution==EFI_EXECUTION_EL1?UINT32_C(0xd4000002):UINT32_C(0xd4000001);
	return instruction|(EFI_SVC_IMMEDIATE<<5);
}

#endif
