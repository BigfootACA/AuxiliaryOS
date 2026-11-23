/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_MACHINE_H
#define KERNEL_FIRMWARE_MACHINE_H

/*
 * The embedded machine description selected by board= or the running FDT,
 * or NULL. It is read-only and lives for the whole run; see
 * include/dt-bindings/firmware/machine.md.
 */
extern const void*machine_description(void);
/* A node of the selected description by absolute path, or a negative libfdt error. */
extern int machine_description_node(const char*path);

#endif
