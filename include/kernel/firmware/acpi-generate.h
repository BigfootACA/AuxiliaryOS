/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_ACPI_GENERATE_H
#define KERNEL_FIRMWARE_ACPI_GENERATE_H

#include<kernel/firmware/acpi.h>
#include<kernel/firmware/acpi-description.h>

/* Input must be sealed. No EFI, driver callbacks or hardware access here. */
extern acpi_snapshot*acpi_arm_generate(acpi_description_builder*builder);
/* Physical boot source only; an inherited source takes precedence. */
extern int acpi_generate_boot_source(void);
/* Collect and generate a private physical set; @objects may be NULL. */
extern acpi_snapshot*acpi_generate_physical(size_t*objects);

#endif
