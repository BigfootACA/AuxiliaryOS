/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_ACPI_BOOT_H
#define KERNEL_FIRMWARE_ACPI_BOOT_H

#include<stdint.h>

/* Firmware input adapter; early preservation cannot use the page allocator. */
extern void acpi_preserve_boot_root(uint64_t root);
extern int acpi_capture_boot_root(uint64_t root);

#endif
