/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_ACPI_ARM_TABLE_LAYOUTS_H
#define KERNEL_FIRMWARE_ACPI_ARM_TABLE_LAYOUTS_H

#include<stdint.h>
#include<stddef.h>
#include<kernel/firmware/acpi.h>

/* ACPI 6.6 section 5.2 and EDK II IndustryStandard/Acpi66.h. */
typedef struct __attribute__((packed)) acpi_gas{
	uint8_t space;
	uint8_t width;
	uint8_t offset;
	uint8_t access;
	uint64_t address;
}acpi_gas;

typedef struct __attribute__((packed)) acpi_arm_fadt{
	acpi_header header;
	uint32_t firmware_ctrl;
	uint32_t dsdt;
	/* Legacy fixed-hardware registers remain zero for hardware-reduced ARM. */
	uint8_t legacy_fixed[68];
	uint32_t flags;
	acpi_gas reset;
	uint8_t reset_value;
	uint16_t arm_boot_arch;
	uint8_t minor;
	uint64_t x_firmware_ctrl;
	uint64_t x_dsdt;
	acpi_gas legacy_extended[8];
	acpi_gas sleep_control;
	acpi_gas sleep_status;
	uint64_t hypervisor_identity;
}acpi_arm_fadt;

typedef enum acpi_madt_type{
	ACPI_MADT_GICC=0x0b,
	ACPI_MADT_GICD=0x0c,
	ACPI_MADT_MSI_FRAME=0x0d,
	ACPI_MADT_GICR=0x0e,
}acpi_madt_type;

typedef struct __attribute__((packed)) acpi_arm_gicc{
	uint8_t type;
	uint8_t length;
	uint16_t reserved;
	uint32_t interface_number;
	uint32_t uid;
	uint32_t flags;
	uint32_t parking_version;
	uint32_t performance_gsi;
	uint64_t parked_address;
	uint64_t physical_base;
	uint64_t gicv;
	uint64_t gich;
	uint32_t maintenance_gsi;
	uint64_t gicr;
	uint64_t mpidr;
	uint8_t efficiency;
	uint8_t reserved2;
	uint16_t spe_gsi;
}acpi_arm_gicc;

typedef struct __attribute__((packed)) acpi_arm_gicd{
	uint8_t type;
	uint8_t length;
	uint16_t reserved;
	uint32_t id;
	uint64_t base;
	uint32_t vector_base;
	uint8_t version;
	uint8_t reserved2[3];
}acpi_arm_gicd;

typedef struct __attribute__((packed)) acpi_arm_gicr{
	uint8_t type;
	uint8_t length;
	uint16_t reserved;
	uint64_t base;
	uint32_t size;
}acpi_arm_gicr;

typedef struct __attribute__((packed)) acpi_arm_msi_frame{
	uint8_t type;
	uint8_t length;
	uint16_t reserved;
	uint32_t id;
	uint64_t base;
	uint32_t flags;
	uint16_t count;
	uint16_t first;
}acpi_arm_msi_frame;

typedef struct __attribute__((packed)) acpi_arm_gtdt{
	acpi_header header;
	uint64_t control_base;
	uint32_t reserved;
	struct{uint32_t gsi;uint32_t flags;}timers[4];
	uint64_t read_base;
	uint32_t platform_count;
	uint32_t platform_offset;
	uint32_t virtual_el2_gsi;
	uint32_t virtual_el2_flags;
}acpi_arm_gtdt;

typedef struct __attribute__((packed)) acpi_arm_spcr{
	acpi_header header;
	uint8_t interface;
	uint8_t reserved[3];
	acpi_gas base;
	uint8_t interrupt_type;
	uint8_t irq;
	uint32_t gsi;
	uint8_t baud;
	uint8_t parity;
	uint8_t stop_bits;
	uint8_t flow;
	uint8_t terminal;
	uint8_t reserved2;
	uint16_t pci_device;
	uint16_t pci_vendor;
	uint8_t pci_bus;
	uint8_t pci_device_number;
	uint8_t pci_function;
	uint32_t pci_flags;
	uint8_t pci_segment;
	uint32_t reserved3;
}acpi_arm_spcr;

typedef struct __attribute__((packed)) acpi_mcfg_entry{
	uint64_t base;
	uint16_t segment;
	uint8_t first_bus;
	uint8_t last_bus;
	uint32_t reserved;
}acpi_mcfg_entry;

_Static_assert(sizeof(acpi_gas)==12,"ACPI GAS");
_Static_assert(sizeof(acpi_arm_fadt)==276,"FADT 6.6");
_Static_assert(offsetof(acpi_arm_fadt,flags)==112,"FADT flags");
_Static_assert(offsetof(acpi_arm_fadt,arm_boot_arch)==129,"FADT ARM boot architecture");
_Static_assert(offsetof(acpi_arm_fadt,x_dsdt)==140,"FADT X_DSDT");
_Static_assert(sizeof(acpi_arm_gicc)==80,"ACPI 6.3 GICC");
_Static_assert(sizeof(acpi_arm_gicd)==24,"GICD record");
_Static_assert(sizeof(acpi_arm_gicr)==16,"GICR record");
_Static_assert(sizeof(acpi_arm_msi_frame)==24,"GIC MSI frame");
_Static_assert(sizeof(acpi_arm_gtdt)==104,"GTDT revision 3");
_Static_assert(sizeof(acpi_arm_spcr)==80,"SPCR revision 2");
_Static_assert(sizeof(acpi_mcfg_entry)==16,"MCFG allocation");

#endif
