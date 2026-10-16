/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * CSRT for Qualcomm SoCs: the APSS watchdog and the SOC description (SOCD)
 * Windows uses to program SMMU streams, VMs and secure-kernel extensions.
 * The data is per SoC; the tree only says which SMMUs exist and where.
 */

#ifndef KERNEL_DRIVERS_BASE_ACPI_DT_QCOM_CSRT_H
#define KERNEL_DRIVERS_BASE_ACPI_DT_QCOM_CSRT_H

#include"../acpi-dt.h"

#define CSRT_REVISION 0
#define CSRT_VENDOR_QCOM 0x4d4f4351U
#define CSRT_DEVICE_WDOG 0x100b
#define CSRT_DEVICE_SOCD 0x100c
#define CSRT_RD_TYPE_TIMER 2
#define CSRT_RD_TYPE_SOCD 4
#define CSRT_RD_SUBTYPE_SOCD 1
#define CSRT_WDOG_UID 1
#define CSRT_SOCD_UID 0xdeadf00dU
#define CSRT_TIMER_QWDOG 2

#define SOCD_SID_BYPASS 0
#define SOCD_SID_SINGLE_STAGE 1
#define SOCD_SID_NESTED 2
#define SOCD_SID_S2CR_BYPASS 3
#define SOCD_SID_SSD_SECURE_S2CR_BYPASS 4

#define SOCD_VM_NONE 0x00
#define SOCD_VM_TZ 0x01
#define SOCD_VM_RPM 0x02
#define SOCD_VM_HLOS 0x03
#define SOCD_VM_HYP 0x04
#define SOCD_VM_SSC_Q6_ELF 0x05
#define SOCD_VM_ADSP_Q6_ELF 0x06
#define SOCD_VM_SSC_HLOS 0x07
#define SOCD_VM_CP_TOUCH 0x08
#define SOCD_VM_CP_BITSTREAM 0x09
#define SOCD_VM_CP_PIXEL 0x0a
#define SOCD_VM_CP_NON_PIXEL 0x0b
#define SOCD_VM_VIDEO_FW 0x0c
#define SOCD_VM_CP_CAMERA 0x0d
#define SOCD_VM_HLOS_UNMAPPED 0x0e
#define SOCD_VM_MSS_MSA 0x0f
#define SOCD_VM_MSS_NONMSA 0x10
#define SOCD_VM_CP_SECDISP 0x11
#define SOCD_VM_CP_APP 0x12
#define SOCD_VM_UNMAPPED 0x13
#define SOCD_VM_TZ_UNMAPPED 0x14
#define SOCD_VM_TZ_STATIC 0x15
#define SOCD_VM_LPASS 0x16
#define SOCD_VM_ALL 0x17
#define SOCD_VM_WLAN 0x18
#define SOCD_VM_WLAN_COPYENG 0x19
#define SOCD_VM_SPSS_SP 0x1a
#define SOCD_VM_SPSS_NONSP 0x1b
#define SOCD_VM_FUSION_MODEM 0x1c
#define SOCD_VM_CP_CAMERA_PREVIEW 0x1d
#define SOCD_VM_CDSP_Q6_ELF 0x1e
#define SOCD_VM_CVP_FW 0x1f
#define SOCD_VM_HLOS_GSI 0x20
#define SOCD_VM_ADSP_SHARED 0x21
#define SOCD_VM_SPSS_SP_SHARED 0x22
#define SOCD_VM_KERNEL_PROTECTION 0x23
#define SOCD_VM_SPSS_HLOS_SHARED 0x24
#define SOCD_VM_ADSP_HEAP 0x25
#define SOCD_VM_SHARED_GPU_PIL 0x26
#define SOCD_VM_NPU_FW 0x28
#define SOCD_VM_CP_NPU 0x29
#define SOCD_VM_CP_CDSP 0x2a
#define SOCD_VM_MSS_NAV 0x2b
#define SOCD_VM_WLAN_DSP 0x2c
#define SOCD_VM_DSP_EXT 0x2e
#define SOCD_VM_AUDIO_MDF 0x2f
#define SOCD_VM_VOICE_PRINT 0x30
#define SOCD_VM_OEM 0x31
#define SOCD_VM_HYP_DEBUG_VM 0x32

#define SOCD_SMC_TZ_POWER_COLLAPSE_ID 0x42000102
#define SOCD_SMC_TZ_CONFIG_HW_FOR_RAM_DUMP_ID 0x42000109
#define SOCD_SMC_TZ_SUBSYS_SET_STATE_ID 0x4200010a
#define SOCD_SMC_TZ_CONFIG_CPU_ERRATA_ID 0x42000112
#define SOCD_SMC_TZ_PIL_INIT_ID 0x42000201
#define SOCD_SMC_TZ_PIL_MEM_ID 0x42000202
#define SOCD_SMC_TZ_PIL_AUTH_RESET_ID 0x42000205
#define SOCD_SMC_TZ_PIL_UNLOCK_XPU_ID 0x42000206
#define SOCD_SMC_TZ_PIL_IS_SUBSYS_SUPPORTED_ID 0x42000207
#define SOCD_SMC_TZ_PIL_IS_SUBSYS_MANDATED_ID 0x42000208
#define SOCD_SMC_TZ_PIL_GET_SUBSYS_LOAD_INFO_ID 0x4200021a
#define SOCD_SMC_TZ_DUMP_REQUEST_CACHE_DUMP_ID 0x42000305
#define SOCD_SMC_TZ_DUMP_SECURITY_ALLOWS_MEM_DUMP_LEGACY_ID 0x4200030b
#define SOCD_SMC_TZ_DUMP_RPM_ONLINE_ID 0x4200030f
#define SOCD_SMC_TZ_IO_ACCESS_READ_ID 0x42000501
#define SOCD_SMC_TZ_IO_ACCESS_WRITE_ID 0x42000502
#define SOCD_SMC_TZ_INFO_IS_SVC_AVAILABLE_ID 0x42000601
#define SOCD_SMC_TZ_POWER_SPMI_DISABLE_BUS_ID 0x42000902
#define SOCD_SMC_SK_HIBERNATE 0x4200090a
#define SOCD_SMC_TZ_SECURE_MOR_REGIONS_ID 0x4200090b
#define SOCD_SMC_HYP_PRNG_GETDATA_ID 0x42000a02
#define SOCD_SMC_TZ_RESTORE_SEC_CFG 0x42000c02
#define SOCD_SMC_TZ_MEM_PROTECT_VIDEO_VAR 0x42000c08
#define SOCD_SMC_TZ_MEM_PROTECT_SD_CTRL 0x42000c0f
#define SOCD_SMC_HYP_MEM_PROTECT_ASSIGN 0x42000c16
#define SOCD_SMC_TZ_MEM_PROTECT_TAGVM 0x42000c17
#define SOCD_SMC_TZ_ASSIGN_IO_RANGE 0x42000c19
#define SOCD_SMC_TZ_SMMU_BOOST_CLOSE_S1GATE 0x42000f02
#define SOCD_SMC_TZ_SMMU_CONFIG_SAFE_ECO 0x42000f03
#define SOCD_SMC_TZ_TREE_SKEXT_INFO_ID 0x7000000a
#define SOCD_SMC_TZ_DUMP_SECURITY_ALLOWS_MEM_DUMP_ID 0xc2000310

typedef struct __attribute__((packed)) csrt_group_header{
	uint32_t length;
	uint32_t vendor;
	uint32_t subvendor;
	uint16_t device;
	uint16_t subdevice;
	uint16_t revision;
	uint16_t reserved;
	uint32_t shared_info_length;
}csrt_group_header;

typedef struct __attribute__((packed)) csrt_descriptor_header{
	uint32_t length;
	uint16_t type;
	uint16_t subtype;
	uint32_t uid;
}csrt_descriptor_header;

typedef struct __attribute__((packed)) csrt_wdog_timer{
	csrt_descriptor_header header;
	uint32_t timer_type;
	uint64_t base;
	uint32_t frequency;
	uint32_t gsi;
}csrt_wdog_timer;

typedef struct __attribute__((packed)) socd_header{
	csrt_descriptor_header header;
	uint16_t revision;
	uint16_t reserved;
	uint32_t smmu_count;
	uint32_t smmu_offset;
	uint32_t vm_config_count;
	uint32_t vm_config_offset;
	uint32_t assign_rules_length;
	uint32_t assign_rules_offset;
	uint32_t smc_count;
	uint32_t smc_offset;
	uint32_t sk_extension_count;
	uint32_t sk_extension_offset;
	uint32_t access_control_length;
	uint32_t access_control_offset;
	uint32_t smmu_v3_count;
	uint32_t smmu_v3_offset;
}socd_header;

typedef struct __attribute__((packed)) socd_sid_mapping{
	uint16_t sid_base;
	uint16_t count;
	uint16_t flags;
	uint8_t vmid;
	uint8_t type;
	uint16_t cb_index;
}socd_sid_mapping;

typedef struct __attribute__((packed)) socd_impl_register{
	uint64_t address;
	uint32_t value;
	uint32_t reserved;
}socd_impl_register;

typedef struct __attribute__((packed)) socd_smmu_node{
	uint32_t length;
	uint16_t revision;
	uint16_t reserved;
	uint32_t flags;
	uint64_t base;
	uint64_t power_address;
	uint32_t power_mask;
	uint32_t power_poll_mask;
	uint64_t clock_address;
	uint32_t clock_mask;
	uint32_t clock_poll_mask;
	uint64_t halt_address;
	uint32_t halt_mask;
	uint32_t halt_poll_mask;
	uint32_t impl_register_count;
	uint32_t impl_register_size;
	uint32_t impl_register_offset;
	uint32_t sid_capacity;
	uint32_t sid_size;
	uint32_t sid_count;
	uint32_t sid_offset;
}socd_smmu_node;

typedef struct __attribute__((packed)) socd_smmuv3_mapping{
	uint32_t sid_base;
	uint32_t count;
	uint16_t flags;
	uint16_t impl_defined[3];
	uint8_t vmid;
	uint8_t type;
	uint16_t reserved;
}socd_smmuv3_mapping;

typedef struct __attribute__((packed)) socd_smmuv3_node{
	uint32_t length;
	uint16_t revision;
	uint16_t reserved;
	uint64_t base;
	uint64_t power_address;
	uint32_t power_mask;
	uint32_t power_poll_mask;
	uint64_t clock_address;
	uint32_t clock_mask;
	uint32_t clock_poll_mask;
	uint32_t sid_size;
	uint32_t sid_count;
	uint32_t sid_offset;
}socd_smmuv3_node;

typedef struct __attribute__((packed)) socd_vm_config{
	uint32_t length;
	uint16_t revision;
	uint16_t reserved1;
	uint8_t vmid;
	uint8_t type;
	uint8_t reserved2;
	uint8_t input_width;
	uint8_t output_width;
	uint8_t vm_type;
}socd_vm_config;

typedef struct __attribute__((packed)) socd_smc_handler{
	uint32_t length;
	uint16_t revision;
	uint16_t reserved0;
	uint32_t smc_id;
	uint8_t category;
	uint8_t serialized;
	uint16_t reserved1;
}socd_smc_handler;

typedef struct __attribute__((packed)) socd_address_range{
	uint64_t address;
	uint64_t size;
}socd_address_range;

typedef struct __attribute__((packed)) socd_sk_extension{
	uint32_t length;
	uint16_t revision;
	uint16_t reserved1;
	uint64_t id;
	uint32_t handled_count;
	uint32_t handled_size;
	uint32_t handled_offset;
	uint32_t originated_count;
	uint32_t originated_size;
	uint32_t originated_offset;
	uint32_t range_count;
	uint32_t range_size;
	uint32_t range_offset;
	uint32_t reserved2[5];
	uint32_t domain_count;
	uint32_t domain_size;
	uint32_t domain_offset;
	uint32_t reserved7[2];
	uint32_t q6_debug_offset;
	uint32_t q6_debug_size;
	uint32_t qhee_sk_data_offset;
	uint32_t qhee_sk_data_size;
}socd_sk_extension;

/* A zero-filled run whose first byte is set. */
typedef struct socd_buffer{
	uint32_t size;
	uint8_t first;
}socd_buffer;

typedef struct socd_smmu{
	const char*compatible;
	const char*exclude;
	socd_smmu_node node;
	const socd_impl_register*impl_registers;
	size_t impl_register_count;
	const socd_sid_mapping*sids;
	size_t sid_count;
}socd_smmu;

typedef struct socd_smmuv3{
	socd_smmuv3_node node;
	const socd_smmuv3_mapping*sids;
	size_t sid_count;
}socd_smmuv3;

typedef struct socd_sk{
	uint16_t revision;
	uint64_t id;
	const uint32_t*handled;
	size_t handled_count;
	const uint32_t*originated;
	size_t originated_count;
	const socd_address_range*ranges;
	size_t range_count;
	const uint32_t*domains;
	size_t domain_count;
	socd_buffer q6_debug;
	socd_buffer qhee_sk_data;
}socd_sk;

typedef struct csrt_wdog{
	const char*compatible;
	uint64_t base;
	uint32_t frequency;
	uint32_t gsi;
}csrt_wdog;

typedef struct csrt_platform{
	const char*soc;
	csrt_wdog watchdog;
	uint16_t socd_revision;
	const socd_smmu*smmus;
	size_t smmu_count;
	const socd_smmuv3*smmu_v3s;
	size_t smmu_v3_count;
	const socd_vm_config*vm_configs;
	size_t vm_config_count;
	socd_buffer assign_rules;
	const socd_smc_handler*smc_handlers;
	size_t smc_handler_count;
	const socd_sk*sk_extensions;
	size_t sk_extension_count;
	socd_buffer access_control;
}csrt_platform;

extern const csrt_platform acpi_csrt_sm8750;

#endif
