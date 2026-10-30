/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_ACPI_INPUT_ARM64_PRIVATE_H
#define KERNEL_FIRMWARE_ACPI_INPUT_ARM64_PRIVATE_H

#include<stdint.h>
#include<stdbool.h>

#define ACPI_MADT_MAX_GICC 256U
#define ACPI_MADT_MAX_GICR 4U
#define ACPI_MADT_MAX_ITS 4U

struct acpi_madt_cpu{
	uint32_t uid;
	uint32_t flags;
	uint64_t mpidr;
	uint64_t gicr;
};

struct acpi_madt_range{
	uint64_t base;
	uint32_t length;
	uint8_t flags;
};

struct acpi_madt_its{
	uint32_t id;
	uint64_t base;
	uint32_t length;
	uint8_t flags;
};

struct acpi_arm64_madt{
	bool has_distributor;
	uint64_t distributor;
	uint32_t distributor_length;
	uint32_t distributor_irq_base;
	uint8_t distributor_version;
	unsigned cpu_count;
	unsigned redistributor_count;
	unsigned its_count;
	struct acpi_madt_cpu cpu[ACPI_MADT_MAX_GICC];
	struct acpi_madt_range redistributor[ACPI_MADT_MAX_GICR];
	struct acpi_madt_its its[ACPI_MADT_MAX_ITS];
};

extern const struct acpi_arm64_madt*acpi_arm64_madt_info(void);

#endif
