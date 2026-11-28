/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_CORE_BOOT_INFO_H
#define _KERNEL_CORE_BOOT_INFO_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define BOOT_INFO_VERSION 3U
#define BOOT_PCI_MAC_MAX 16U

struct boot_pci_mac{
	uint16_t segment;
	uint8_t bus;
	uint8_t devfn;
	uint8_t address[6];
};

enum boot_firmware_source{
	BOOT_SOURCE_NONE,
	BOOT_SOURCE_DT,
	BOOT_SOURCE_ACPI,
	BOOT_SOURCE_MAX = UINT32_MAX,
};

enum boot_dt_kind{
	BOOT_DT_NONE,
	BOOT_DT_HARDWARE,
	BOOT_DT_TRANSPORT,
	BOOT_DT_MAX = UINT32_MAX,
};

enum boot_dt_origin{
	BOOT_DT_ORIGIN_NONE,
	BOOT_DT_ORIGIN_FIRMWARE,
	BOOT_DT_ORIGIN_FILE,
	BOOT_DT_ORIGIN_LOADER,
	BOOT_DT_ORIGIN_MAX = UINT32_MAX,
};

enum boot_acpi_origin{
	BOOT_ACPI_ORIGIN_NONE,
	BOOT_ACPI_ORIGIN_EFI_20,
	BOOT_ACPI_ORIGIN_EFI_10,
	BOOT_ACPI_ORIGIN_BIOS_TAG,
	BOOT_ACPI_ORIGIN_BIOS_SCAN,
	BOOT_ACPI_ORIGIN_MAX = UINT32_MAX,
};

enum boot_kiosk_policy{
	BOOT_KIOSK_POLICY_NONE,
	BOOT_KIOSK_POLICY_ONLINE_ONLY,
	BOOT_KIOSK_POLICY_KIOSK,
	BOOT_KIOSK_POLICY_MAX = UINT32_MAX,
};

struct boot_framebuffer_info{
	uint64_t address;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint32_t format;
};

/*
 * Physical firmware facts captured before the first allocator exists. Firmware
 * virtual pointers never cross the handoff; the loader fills the EFI fields
 * with physical addresses and boot_info_publish() freezes the record.
 */
struct boot_info{
	uint32_t size;
	uint32_t version;
	uint32_t source;
	uint32_t dt_kind;
	uint32_t dt_origin;
	uint32_t acpi_origin;
	uint32_t acpi_error;
	uint32_t kiosk_policy;
	bool kiosk_policy_verified;
	uint64_t dt_address;
	uint64_t dt_size;
	uint64_t acpi_root;
	uint8_t acpi_revision;
	uint8_t reserved[7];
	uint64_t cmdline_address;
	uint64_t cmdline_length;
	uint64_t initrd_start;
	uint64_t initrd_end;
	uint64_t efi_system_table;
	uint64_t memory_map;
	uint64_t memory_map_size;
	uint64_t memory_map_key;
	uint32_t memory_descriptor_size;
	uint32_t memory_descriptor_version;
	uint64_t boot_cpu_id;
	struct boot_framebuffer_info framebuffer;
	uint32_t pci_mac_count;
	struct boot_pci_mac pci_macs[BOOT_PCI_MAC_MAX];
};

extern struct boot_info boot_info;

extern void boot_info_reset(void);
extern void boot_info_set_dt(uint64_t address,uint64_t size,enum boot_dt_origin origin);
extern void boot_info_set_acpi(uint64_t root,uint8_t revision,enum boot_acpi_origin origin);
extern void boot_info_set_efi(
	uint64_t system_table,uint64_t map,uint64_t map_size,uint64_t map_key,
	uint32_t descriptor_size,uint32_t descriptor_version
);
extern void boot_info_set_initrd(uint64_t start,uint64_t end);
extern void boot_info_set_kiosk_policy(enum boot_kiosk_policy policy,
	bool verified);
extern int boot_info_select(void);
extern bool boot_info_dt_is_hardware(int node);
extern bool boot_info_acpi_forced(void);
extern void boot_info_publish(void);

#endif
