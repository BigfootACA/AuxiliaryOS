/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_ACPI_BOOT_H
#define KERNEL_FIRMWARE_ACPI_BOOT_H

#include<stdint.h>
#include<stddef.h>

/* Firmware input adapter; early preservation cannot use the page allocator. */
extern void acpi_preserve_boot_root(uint64_t root);
extern int acpi_capture_boot_root(uint64_t root);
extern uint64_t acpi_boot_find_table(const char signature[4],size_t*size);

#endif
