/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Clock branches \_SB._INI ungates, per controller. */

#ifndef KERNEL_DRIVERS_BASE_ACPI_DT_QCOM_CLOCK_H
#define KERNEL_DRIVERS_BASE_ACPI_DT_QCOM_CLOCK_H

#include<stdint.h>
#include<stddef.h>

/*
 * ACPI cannot name a clock, so the OS cannot ask for one; what it can be
 * given is hardware already running. For every device published, the
 * branches its node names are ungated in \_SB._INI. A branch is one bit in
 * one register: this makes a gated block usable, it sets no rate and does
 * not bring a dark one up. The tree gives the binding's index; the register
 * belongs to the part, so the mapping is per-SoC data.
 */
typedef struct acpi_clock_branch{
	uint32_t index;
	uint32_t enable_offset;
	uint32_t enable_mask;
}acpi_clock_branch;

typedef struct acpi_clock_controller{
	const char*compatible;
	const acpi_clock_branch*branches;
	size_t count;
}acpi_clock_controller;

/* Controllers whose register map is known; any other is left alone. */
extern const acpi_clock_controller*const acpi_clock_controllers[];
extern const size_t acpi_clock_controller_count;

#endif
