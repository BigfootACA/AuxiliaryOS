/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_ACPI_INPUT_PRIVATE_H
#define KERNEL_FIRMWARE_ACPI_INPUT_PRIVATE_H

#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/firmware/acpi-input.h>
#include"../acpi-private.h"

#define ACPI_FADT_SIGNATURE {'F','A','C','P'}
#define ACPI_MADT_SIGNATURE {'A','P','I','C'}
#define ACPI_FADT_ARM_BOOT_ARCH_OFFSET 129U
#define ACPI_FADT_ARM_BOOT_ARCH_END 131U
#define ACPI_FADT_X_DSDT_END 148U

struct __attribute__((packed)) acpi_fadt{
	acpi_header header;
	uint32_t firmware_ctrl;
	uint32_t dsdt;
	uint8_t reserved0;
	uint8_t preferred_pm_profile;
	uint16_t sci_int;
	uint32_t smi_cmd;
	uint8_t acpi_enable;
	uint8_t acpi_disable;
	uint8_t s4bios_req;
	uint8_t pstate_cnt;
	uint32_t pm1a_evt_blk;
	uint32_t pm1b_evt_blk;
	uint32_t pm1a_cnt_blk;
	uint32_t pm1b_cnt_blk;
	uint32_t pm2_cnt_blk;
	uint32_t pm_tmr_blk;
	uint32_t gpe0_blk;
	uint32_t gpe1_blk;
	uint8_t pm1_evt_len;
	uint8_t pm1_cnt_len;
	uint8_t pm2_cnt_len;
	uint8_t pm_tmr_len;
	uint8_t gpe0_blk_len;
	uint8_t gpe1_blk_len;
	uint8_t gpe1_base;
	uint8_t cst_cnt;
	uint16_t p_lvl2_lat;
	uint16_t p_lvl3_lat;
	uint16_t flush_size;
	uint16_t flush_stride;
	uint8_t duty_offset;
	uint8_t duty_width;
	uint8_t day_alrm;
	uint8_t mon_alrm;
	uint8_t century;
	uint16_t iapc_boot_arch;
	uint8_t reserved1;
	uint32_t flags;
};

struct acpi_fadt_info{
	bool present;
	bool hardware_reduced;
	bool psci_compliant;
	bool psci_use_hvc;
	uint16_t sci_irq;
	uint16_t boot_arch;
	uint16_t arm_boot_arch;
	uint32_t flags;
	uint32_t dsdt;
	uint64_t x_dsdt;
};

extern struct acpi_fadt_info acpi_fadt_info;
extern const struct acpi_serial_info*acpi_dbg2_serial_info(void);
extern bool acpi_spcr_length_valid(const acpi_header*header);

struct acpi_interpreter_region{
	void*data;
	uint64_t physical;
	size_t size;
	void*token;
	unsigned order;
};

extern int acpi_interpreter_region_allocate(
	size_t size,struct acpi_interpreter_region*region
);
extern void acpi_interpreter_region_free(struct acpi_interpreter_region*region);
/* Test-only: DT round trips initialize ACPICA from a generated table set. */
extern int acpi_interpreter_initialize_expected_snapshot(
	acpi_snapshot*snapshot,acpi_table_provenance expected
);
extern int acpi_interpreter_terminate(void);

#endif
