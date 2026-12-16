/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TESTS_KEXEC_PHYSICAL_PROBE_H
#define KERNEL_TESTS_KEXEC_PHYSICAL_PROBE_H

#define KEXEC_PROBE_UART_OFFSET 824
#define KEXEC_PROBE_DATA_PAGE 2U
#define KEXEC_PROBE_DATA_OFFSET 832
#define KEXEC_PROBE_CPU_COUNT_OFFSET 840
#define KEXEC_PROBE_CPU_IDS_OFFSET 848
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
#define KEXEC_PROBE_RUNTIME_ATTRIBUTE_OFFSET 32
#define KEXEC_PROBE_RUNTIME_CACHE_TOGGLE 9 /* EFI_MEMORY_WB xor EFI_MEMORY_UC */
#define KEXEC_PROBE_EFI_NOT_FOUND 14
#define KEXEC_PROBE_RUNTIME_MAP_CAPACITY 32
#define KEXEC_PROBE_RUNTIME_MAP_SIZE (KEXEC_PROBE_RUNTIME_MAP_CAPACITY*KEXEC_PROBE_RUNTIME_MAP_STRIDE)
#define KEXEC_PROBE_RUNTIME_COUNT_OFFSET (KEXEC_PROBE_RUNTIME_MAP_OFFSET+KEXEC_PROBE_RUNTIME_MAP_SIZE)
#define KEXEC_PROBE_TRANSLATION_ROOT_OFFSET (KEXEC_PROBE_RUNTIME_COUNT_OFFSET+8)
#define KEXEC_PROBE_TRANSLATION_TCR_OFFSET (KEXEC_PROBE_TRANSLATION_ROOT_OFFSET+8)
#define KEXEC_PROBE_VIRTUAL_RUNTIME_OFFSET (KEXEC_PROBE_TRANSLATION_TCR_OFFSET+8)
#define KEXEC_PROBE_NOTIFICATION_OFFSET (KEXEC_PROBE_VIRTUAL_RUNTIME_OFFSET+8)
#define KEXEC_PROBE_EXPECTED_NOTIFY_HANDLE_OFFSET (KEXEC_PROBE_NOTIFICATION_OFFSET+8)
#define KEXEC_PROBE_IMAGE_FUNCTION_OFFSET (KEXEC_PROBE_EXPECTED_NOTIFY_HANDLE_OFFSET+8)
#define KEXEC_PROBE_IMAGE_RODATA_OFFSET (KEXEC_PROBE_IMAGE_FUNCTION_OFFSET+8)
#define KEXEC_PROBE_IMAGE_DATA_OFFSET (KEXEC_PROBE_IMAGE_RODATA_OFFSET+8)
#define KEXEC_PROBE_EL1_ROOT_OFFSET (KEXEC_PROBE_IMAGE_DATA_OFFSET+8)
#define KEXEC_PROBE_EL2_ROOT_OFFSET (KEXEC_PROBE_EL1_ROOT_OFFSET+8)
#define KEXEC_PROBE_EL1_MAIR_OFFSET (KEXEC_PROBE_EL2_ROOT_OFFSET+8)
#define KEXEC_PROBE_EL2_MAIR_OFFSET (KEXEC_PROBE_EL1_MAIR_OFFSET+8)
#define KEXEC_PROBE_EL1_VBAR_OFFSET (KEXEC_PROBE_EL2_MAIR_OFFSET+8)
#define KEXEC_PROBE_EL2_VBAR_OFFSET (KEXEC_PROBE_EL1_VBAR_OFFSET+8)
#define KEXEC_PROBE_RUNTIME_VECTORS_OFFSET (KEXEC_PROBE_EL2_VBAR_OFFSET+8)
#define KEXEC_PROBE_RUNTIME_STATE_OFFSET (KEXEC_PROBE_RUNTIME_VECTORS_OFFSET+8)
#define KEXEC_PROBE_FAULT_MODE_OFFSET (KEXEC_PROBE_RUNTIME_STATE_OFFSET+8)
#define KEXEC_PROBE_FAULT_START_OFFSET (KEXEC_PROBE_FAULT_MODE_OFFSET+8)
#define KEXEC_PROBE_FAULT_END_OFFSET (KEXEC_PROBE_FAULT_START_OFFSET+8)
#define KEXEC_PROBE_MONOTONIC_BASE_OFFSET (KEXEC_PROBE_FAULT_END_OFFSET+8)
#define KEXEC_PROBE_EXPECTED_CODE_OFFSET (KEXEC_PROBE_MONOTONIC_BASE_OFFSET+8)
#define KEXEC_PROBE_EXPECTED_DISPATCH_OFFSET (KEXEC_PROBE_EXPECTED_CODE_OFFSET+8)
#define KEXEC_PROBE_EXPECTED_CODE_VIRTUAL_OFFSET (KEXEC_PROBE_EXPECTED_DISPATCH_OFFSET+8)
#define KEXEC_PROBE_EXPECTED_DISPATCH_VIRTUAL_OFFSET (KEXEC_PROBE_EXPECTED_CODE_VIRTUAL_OFFSET+8)
#define KEXEC_PROBE_RUNTIME_MAP_SLOT_OFFSET (KEXEC_PROBE_EXPECTED_DISPATCH_VIRTUAL_OFFSET+8)
#define KEXEC_PROBE_VIRTUAL_TRANSLATION_ROOT_OFFSET (KEXEC_PROBE_RUNTIME_MAP_SLOT_OFFSET+8)
#define KEXEC_PROBE_TRAP_VIRTUAL_OFFSET (KEXEC_PROBE_VIRTUAL_TRANSLATION_ROOT_OFFSET+8)
#define KEXEC_PROBE_TRAP_PHYSICAL_OFFSET (KEXEC_PROBE_TRAP_VIRTUAL_OFFSET+8)
#define KEXEC_PROBE_RUNTIME_STUBS_OFFSET (KEXEC_PROBE_TRAP_PHYSICAL_OFFSET+8)
#define KEXEC_PROBE_RUNTIME_STUBS_VIRTUAL_OFFSET (KEXEC_PROBE_RUNTIME_STUBS_OFFSET+8)
#define KEXEC_PROBE_RUNTIME_WRAPPERS_VIRTUAL_OFFSET (KEXEC_PROBE_RUNTIME_STUBS_VIRTUAL_OFFSET+8)
#define KEXEC_PROBE_RUNTIME_STATE_VIRTUAL_OFFSET (KEXEC_PROBE_RUNTIME_WRAPPERS_VIRTUAL_OFFSET+8)
#define KEXEC_PROBE_NOTIFICATION_VIRTUAL_OFFSET (KEXEC_PROBE_RUNTIME_STATE_VIRTUAL_OFFSET+8)
#define KEXEC_PROBE_VIRTUAL_GET_TIME_OFFSET (KEXEC_PROBE_NOTIFICATION_VIRTUAL_OFFSET+8)
#define KEXEC_PROBE_VIRTUAL_GET_VARIABLE_OFFSET (KEXEC_PROBE_VIRTUAL_GET_TIME_OFFSET+8)
#define KEXEC_PROBE_VIRTUAL_HIGH_MONOTONIC_OFFSET (KEXEC_PROBE_VIRTUAL_GET_VARIABLE_OFFSET+8)
#define KEXEC_PROBE_EXPECTED_SYSTEM_VIRTUAL_OFFSET (KEXEC_PROBE_VIRTUAL_HIGH_MONOTONIC_OFFSET+8)
#define KEXEC_PROBE_EXPECTED_VENDOR_VIRTUAL_OFFSET (KEXEC_PROBE_EXPECTED_SYSTEM_VIRTUAL_OFFSET+8)
#define KEXEC_PROBE_EXPECTED_CONFIG_VIRTUAL_OFFSET (KEXEC_PROBE_EXPECTED_VENDOR_VIRTUAL_OFFSET+8)
#define KEXEC_PROBE_SVAM_STATUS_OFFSET (KEXEC_PROBE_EXPECTED_CONFIG_VIRTUAL_OFFSET+8)
#define KEXEC_PROBE_IMAGE_VALUE 0x5a719c04
#define KEXEC_PROBE_RUNTIME_METHOD_COUNT 14
#define KEXEC_PROBE_TRAP_PAGE 3
#define KEXEC_PROBE_SYSTEM_FIRMWARE_VENDOR_OFFSET 24
#define KEXEC_PROBE_SYSTEM_RUNTIME_SERVICES_OFFSET 88
#define KEXEC_PROBE_SYSTEM_CFG_TABLE_OFFSET 112
#define KEXEC_PROBE_RUNTIME_STUB_OFFSET 1024
#define KEXEC_PROBE_RUNTIME_NOTIFY_OFFSET 2048
#define KEXEC_PROBE_NOTIFICATION_CONVERTER_OFFSET 0
#define KEXEC_PROBE_NOTIFICATION_POINTER_OFFSET 8
#define KEXEC_PROBE_NOTIFICATION_CALLS_OFFSET 16
#define KEXEC_PROBE_NOTIFICATION_STATUS_OFFSET 24
#define KEXEC_PROBE_NOTIFICATION_HANDLE_OFFSET 32
#define KEXEC_PROBE_NOTIFICATION_HANDLE 0x7abe
#define KEXEC_PROBE_RS_TABLE_TIME_OFFSET 24
#define KEXEC_PROBE_RS_TABLE_VARIABLE_OFFSET 72
#define KEXEC_PROBE_RS_TABLE_MONOTONIC_OFFSET 96
#define KEXEC_PROBE_RS_TABLE_RESET_OFFSET 104
#define KEXEC_PROBE_RS_TABLE_VIRTUAL_MAP_OFFSET 56
#define KEXEC_PROBE_RUNTIME_PHYSICAL_OFFSET 8
#define KEXEC_PROBE_RUNTIME_VIRTUAL_OFFSET 16
#define KEXEC_PROBE_RUNTIME_PAGES_OFFSET 24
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
	efi_memory_descriptor runtime_map[KEXEC_PROBE_RUNTIME_MAP_CAPACITY];
	uint64_t runtime_count;
	uint64_t translation_root;
	uint64_t translation_tcr;
	uint64_t virtual_runtime;
	uint64_t notification;
	uint64_t expected_notify_handle;
	uint64_t image_function;
	uint64_t image_rodata;
	uint64_t image_data;
	uint64_t el1_root;
	uint64_t el2_root;
	uint64_t el1_mair;
	uint64_t el2_mair;
	uint64_t el1_vbar;
	uint64_t el2_vbar;
	uint64_t runtime_vectors;
	uint64_t runtime_state;
	uint64_t fault_mode;
	uint64_t fault_start;
	uint64_t fault_end;
	uint64_t monotonic_base;
	uint64_t expected_code;
	uint64_t expected_dispatch;
	uint64_t expected_code_virtual;
	uint64_t expected_dispatch_virtual;
	uint64_t runtime_map_slot;
	uint64_t virtual_translation_root;
	uint64_t trap_virtual;
	uint64_t trap_physical;
	uint64_t runtime_stubs;
	uint64_t runtime_stubs_virtual;
	uint64_t runtime_wrappers_virtual;
	uint64_t runtime_state_virtual;
	uint64_t notification_virtual;
	uint64_t virtual_get_time;
	uint64_t virtual_get_variable;
	uint64_t virtual_high_monotonic;
	uint64_t expected_system_virtual;
	uint64_t expected_vendor_virtual;
	uint64_t expected_config_virtual;
	uint64_t svam_status;
}kexec_physical_probe;

typedef struct kexec_runtime_notification{
	uint64_t converter;
	uint64_t pointer;
	uint64_t calls;
	efi_status status;
	uint64_t handle;
}kexec_runtime_notification;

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
static_assert(offsetof(kexec_physical_probe,monotonic_base)==KEXEC_PROBE_MONOTONIC_BASE_OFFSET,"physical monotonic base ABI");
static_assert(offsetof(kexec_physical_probe,expected_code)==KEXEC_PROBE_EXPECTED_CODE_OFFSET,"physical expected code ABI");
static_assert(offsetof(kexec_physical_probe,expected_dispatch)==KEXEC_PROBE_EXPECTED_DISPATCH_OFFSET,"physical expected dispatch ABI");
static_assert(offsetof(kexec_physical_probe,expected_code_virtual)==KEXEC_PROBE_EXPECTED_CODE_VIRTUAL_OFFSET,"physical expected code virtual ABI");
static_assert(offsetof(kexec_physical_probe,expected_dispatch_virtual)==KEXEC_PROBE_EXPECTED_DISPATCH_VIRTUAL_OFFSET,"physical expected dispatch virtual ABI");
static_assert(offsetof(kexec_physical_probe,runtime_map_slot)==KEXEC_PROBE_RUNTIME_MAP_SLOT_OFFSET,"physical runtime map slot ABI");
static_assert(offsetof(kexec_physical_probe,virtual_translation_root)==KEXEC_PROBE_VIRTUAL_TRANSLATION_ROOT_OFFSET,"post-SVAM translation root ABI");
static_assert(offsetof(kexec_physical_probe,trap_virtual)==KEXEC_PROBE_TRAP_VIRTUAL_OFFSET,"trap virtual ABI");
static_assert(offsetof(kexec_physical_probe,trap_physical)==KEXEC_PROBE_TRAP_PHYSICAL_OFFSET,"trap physical ABI");
static_assert(offsetof(kexec_physical_probe,runtime_stubs)==KEXEC_PROBE_RUNTIME_STUBS_OFFSET,"runtime stubs ABI");
static_assert(offsetof(kexec_physical_probe,runtime_stubs_virtual)==KEXEC_PROBE_RUNTIME_STUBS_VIRTUAL_OFFSET,"runtime stubs virtual ABI");
static_assert(offsetof(kexec_physical_probe,runtime_wrappers_virtual)==KEXEC_PROBE_RUNTIME_WRAPPERS_VIRTUAL_OFFSET,"runtime wrappers virtual ABI");
static_assert(offsetof(kexec_physical_probe,runtime_state_virtual)==KEXEC_PROBE_RUNTIME_STATE_VIRTUAL_OFFSET,"runtime state virtual ABI");
static_assert(offsetof(kexec_physical_probe,notification_virtual)==KEXEC_PROBE_NOTIFICATION_VIRTUAL_OFFSET,"notification virtual ABI");
static_assert(offsetof(kexec_physical_probe,virtual_get_time)==KEXEC_PROBE_VIRTUAL_GET_TIME_OFFSET,"captured GetTime virtual ABI");
static_assert(offsetof(kexec_physical_probe,virtual_get_variable)==KEXEC_PROBE_VIRTUAL_GET_VARIABLE_OFFSET,"captured GetVariable virtual ABI");
static_assert(offsetof(kexec_physical_probe,virtual_high_monotonic)==KEXEC_PROBE_VIRTUAL_HIGH_MONOTONIC_OFFSET,"captured monotonic virtual ABI");
static_assert(offsetof(kexec_physical_probe,expected_system_virtual)==KEXEC_PROBE_EXPECTED_SYSTEM_VIRTUAL_OFFSET,"system table virtual ABI");
static_assert(offsetof(kexec_physical_probe,expected_vendor_virtual)==KEXEC_PROBE_EXPECTED_VENDOR_VIRTUAL_OFFSET,"vendor pointer virtual ABI");
static_assert(offsetof(kexec_physical_probe,expected_config_virtual)==KEXEC_PROBE_EXPECTED_CONFIG_VIRTUAL_OFFSET,"config table virtual ABI");
static_assert(offsetof(kexec_physical_probe,svam_status)==KEXEC_PROBE_SVAM_STATUS_OFFSET,"SVAM status ABI");
static_assert(sizeof(efi_memory_descriptor)==KEXEC_PROBE_RUNTIME_MAP_STRIDE,"physical map stride ABI");
static_assert(offsetof(kexec_physical_probe,runtime_count)==KEXEC_PROBE_RUNTIME_COUNT_OFFSET,"runtime descriptor count ABI");
static_assert(offsetof(kexec_physical_probe,translation_root)==KEXEC_PROBE_TRANSLATION_ROOT_OFFSET,"physical translation root ABI");
static_assert(offsetof(kexec_physical_probe,translation_tcr)==KEXEC_PROBE_TRANSLATION_TCR_OFFSET,"physical translation control ABI");
static_assert(offsetof(kexec_physical_probe,virtual_runtime)==KEXEC_PROBE_VIRTUAL_RUNTIME_OFFSET,"virtual Runtime table ABI");
static_assert(offsetof(kexec_physical_probe,notification)==KEXEC_PROBE_NOTIFICATION_OFFSET,"virtual notification ABI");
static_assert(offsetof(kexec_physical_probe,expected_notify_handle)==KEXEC_PROBE_EXPECTED_NOTIFY_HANDLE_OFFSET,"actual event handle ABI");
static_assert(offsetof(kexec_physical_probe,image_function)==KEXEC_PROBE_IMAGE_FUNCTION_OFFSET,"retained kernel code ABI");
static_assert(offsetof(kexec_physical_probe,image_rodata)==KEXEC_PROBE_IMAGE_RODATA_OFFSET,"retained kernel read-only data ABI");
static_assert(offsetof(kexec_physical_probe,image_data)==KEXEC_PROBE_IMAGE_DATA_OFFSET,"retained kernel writable data ABI");
static_assert(offsetof(kexec_physical_probe,el1_root)==KEXEC_PROBE_EL1_ROOT_OFFSET,"independent EL1 root ABI");
static_assert(offsetof(kexec_physical_probe,el2_root)==KEXEC_PROBE_EL2_ROOT_OFFSET,"independent EL2 root ABI");
static_assert(offsetof(kexec_physical_probe,el1_mair)==KEXEC_PROBE_EL1_MAIR_OFFSET,"independent EL1 MAIR ABI");
static_assert(offsetof(kexec_physical_probe,el2_mair)==KEXEC_PROBE_EL2_MAIR_OFFSET,"independent EL2 MAIR ABI");
static_assert(offsetof(kexec_physical_probe,el1_vbar)==KEXEC_PROBE_EL1_VBAR_OFFSET,"independent EL1 VBAR ABI");
static_assert(offsetof(kexec_physical_probe,el2_vbar)==KEXEC_PROBE_EL2_VBAR_OFFSET,"independent EL2 VBAR ABI");
static_assert(offsetof(kexec_physical_probe,runtime_vectors)==KEXEC_PROBE_RUNTIME_VECTORS_OFFSET,"retained Runtime vectors ABI");
static_assert(offsetof(kexec_physical_probe,runtime_state)==KEXEC_PROBE_RUNTIME_STATE_OFFSET,"retained Runtime state ABI");
static_assert(offsetof(kexec_physical_probe,fault_mode)==KEXEC_PROBE_FAULT_MODE_OFFSET,"Runtime fault mode ABI");
static_assert(offsetof(kexec_physical_probe,fault_start)==KEXEC_PROBE_FAULT_START_OFFSET,"Runtime fault start ABI");
static_assert(offsetof(kexec_physical_probe,fault_end)==KEXEC_PROBE_FAULT_END_OFFSET,"Runtime fault end ABI");
static_assert(offsetof(kexec_runtime_notification,converter)==KEXEC_PROBE_NOTIFICATION_CONVERTER_OFFSET,"ConvertPointer entry ABI");
static_assert(offsetof(kexec_runtime_notification,pointer)==KEXEC_PROBE_NOTIFICATION_POINTER_OFFSET,"ConvertPointer argument ABI");
static_assert(offsetof(kexec_runtime_notification,calls)==KEXEC_PROBE_NOTIFICATION_CALLS_OFFSET,"virtual notification count ABI");
static_assert(offsetof(kexec_runtime_notification,status)==KEXEC_PROBE_NOTIFICATION_STATUS_OFFSET,"virtual notification result ABI");
static_assert(offsetof(kexec_runtime_notification,handle)==KEXEC_PROBE_NOTIFICATION_HANDLE_OFFSET,"virtual notification handle ABI");
static_assert(offsetof(efi_runtime_services,get_time)==KEXEC_PROBE_RS_TABLE_TIME_OFFSET,"virtual GetTime ABI");
static_assert(offsetof(efi_runtime_services,get_var)==KEXEC_PROBE_RS_TABLE_VARIABLE_OFFSET,"virtual GetVariable ABI");
static_assert(offsetof(efi_runtime_services,get_next_high_mono_count)==KEXEC_PROBE_RS_TABLE_MONOTONIC_OFFSET,"virtual monotonic ABI");
static_assert(offsetof(efi_runtime_services,reset_system)==KEXEC_PROBE_RS_TABLE_RESET_OFFSET,"virtual ResetSystem ABI");
static_assert(offsetof(efi_runtime_services,set_va_map)==KEXEC_PROBE_RS_TABLE_VIRTUAL_MAP_OFFSET,"virtual SetVirtualAddressMap ABI");
static_assert(offsetof(efi_system_table,firmware_vendor)==KEXEC_PROBE_SYSTEM_FIRMWARE_VENDOR_OFFSET,"system vendor ABI");
static_assert(offsetof(efi_system_table,runtime_services)==KEXEC_PROBE_SYSTEM_RUNTIME_SERVICES_OFFSET,"system runtime table ABI");
static_assert(offsetof(efi_system_table,cfg_table)==KEXEC_PROBE_SYSTEM_CFG_TABLE_OFFSET,"system config table ABI");
static_assert(offsetof(efi_memory_descriptor,physical_start)==KEXEC_PROBE_RUNTIME_PHYSICAL_OFFSET,"runtime map physical ABI");
static_assert(offsetof(efi_memory_descriptor,virtual_start)==KEXEC_PROBE_RUNTIME_VIRTUAL_OFFSET,"runtime map virtual ABI");
static_assert(offsetof(efi_memory_descriptor,pages)==KEXEC_PROBE_RUNTIME_PAGES_OFFSET,"runtime map pages ABI");
static_assert(RESET_SHUTDOWN==KEXEC_PROBE_EFI_RESET_SHUTDOWN,"physical ResetSystem ABI");

extern const uint8_t kexec_physical_probe_start[],kexec_physical_probe_end[];
extern const uint8_t kexec_physical_el2_probe_start[],kexec_physical_el2_probe_end[];
extern const uint8_t kexec_physical_smc_probe_start[],kexec_physical_smc_probe_end[];
extern const uint8_t kexec_physical_probe_fault_start[],kexec_physical_probe_fault_end[];
extern const uint8_t kexec_physical_el2_probe_fault_start[],kexec_physical_el2_probe_fault_end[];
extern const uint8_t kexec_physical_smc_probe_fault_start[],kexec_physical_smc_probe_fault_end[];
extern const uint8_t kexec_runtime_notify_start[],kexec_runtime_notify_end[];
#endif
#endif
